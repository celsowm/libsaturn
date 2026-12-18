// probe_main.cpp — GPL-3.0 (see harness/LICENSE / harness/README.md).
//
// Headless probe: boots a libsaturn-built .iso inside Ymir's emulator core,
// runs it for a fixed number of frames, and dumps VDP1/VDP2 register and
// VRAM state to JSON for assertion by harness/tests/*.py.
//
// Captures the real composited video frame (VDP1 sprites over VDP2 layers)
// via VDP::SetSoftwareRenderCallback, which hands the software renderer's
// output buffer straight to us -- the same picture Ymir's own GUI displays.
// An earlier pass believed only a "frame finished" notification was exposed
// and worked from register/VRAM state alone; that is still dumped, because
// register assertions are precise in a way pixels are not, but screenshots
// no longer require the caller to reconstruct a picture from VDP1 VRAM.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "png_writer.hpp"
#include "cpu_profile.hpp"
#include "video_observation.hpp"
#include <limits>

#include <ymir/hw/cart/cart_impl_bup.hpp>
#include <ymir/hw/cart/cart_impl_dram.hpp>
#include <span>
#include <ymir/hw/smpc/peripheral/peripheral_state_common.hpp>
#include <ymir/media/loader/loader.hpp>
#include <ymir/sys/saturn.hpp>

namespace {

struct VramRange {
    uint32_t base_word;
    uint32_t word_count;
};

struct ScspSlotSnapshot {
    uint8_t index;
    bool active;
    bool key_on;
    bool pcm8;
    uint32_t start_address;
    uint16_t loop_start;
    uint16_t loop_end;
    uint32_t curr_sample;
    uint8_t loop_control;
    uint8_t octave;
    uint16_t fns;
    uint8_t total_level;
    uint8_t direct_send_level;
    uint8_t direct_pan;
    bool ram_half_hash_valid;
    std::array<uint64_t, 2> ram_half_hashes;
};

struct ScspFrameSnapshot {
    uint32_t frame;
    std::array<ScspSlotSnapshot, 4> stream_slots;
};

struct InstructionCounter final : ymir::debug::ISH2Tracer {
    harness::CpuProfile profile;
    uint32_t current_pc=0;
    std::vector<uint32_t> snapshot_pcs;
    struct Snapshot { uint32_t frame; std::array<uint32_t,24> regs; std::array<uint16_t,8> opcodes; };
    std::vector<Snapshot> snapshots;
    uint64_t dropped_snapshots=0;
    std::function<std::array<uint32_t,24>()> registers;
    std::function<std::array<uint16_t,8>(uint32_t)> peek_instructions;
    uint64_t count = 0;
    bool observe_boot = false;
    bool entered_app = false;
    bool entered_aip = false;
    uint32_t aip_pc = 0;
    uint32_t app_pc = 0;
    std::function<void(uint32_t)> checkpoint;
    std::function<void(uint32_t)> instruction_hook;
    std::vector<uint32_t> entry_instructions;
    void ExecuteInstruction(uint32_t pc, uint16_t, bool) override {
        ++count;
        current_pc=pc;
        if (instruction_hook) instruction_hook(pc);
        if(profile.active && std::find(snapshot_pcs.begin(),snapshot_pcs.end(),pc)!=snapshot_pcs.end()) {
            if(snapshots.size()<profile.capacity) snapshots.push_back({profile.frame,registers(),peek_instructions(pc)});
            else ++dropped_snapshots;
        }
        if (!observe_boot) return;
        const uint32_t physical = pc & 0x0fffffffu;
        if (!entered_aip && physical == aip_pc) {
            entered_aip = true;
            if (checkpoint) checkpoint(pc);
        }
        if (!entered_app && app_pc && physical == app_pc) {
            entered_app = true;
            if (checkpoint) checkpoint(pc);
        }
        if (entered_app && entry_instructions.size() < 16u) entry_instructions.push_back(pc);
    }
    void ExecutionStepCompleted(uint32_t pc,uint64_t cycles,bool instruction) override {
        profile.complete(pc,cycles,instruction);
    }
    void BusAccess(uint32_t pc,uint32_t address,uint32_t kind) override {
        profile.access(pc,address,kind);
    }
    void Call(uint32_t target) override {
        if(profile.active)++profile.calls;
        profile.event("call",current_pc,target);
    }
    void Return(uint32_t target) override {
        if(profile.active)++profile.returns;
        profile.event("return",current_pc,target);
    }
    void Interrupt(uint8_t vector,uint8_t,ymir::sh2::InterruptSource,uint32_t pc) override {
        if(profile.active)++profile.interrupts;
        profile.event("interrupt",pc,vector);
    }
    void Begin32x32Division(int32_t,int32_t,bool) override {
        if(profile.active)++profile.divisions;
        profile.event("div32",current_pc,0);
    }
    void Begin64x32Division(int64_t,int32_t,bool) override {
        if(profile.active)++profile.divisions;
        profile.event("div64",current_pc,0);
    }
    void DMAXferBegin(uint32_t channel,uint32_t src,uint32_t dst,uint32_t,uint32_t,int32_t,int32_t) override {
        if(profile.active)++profile.dma_transfers;
        profile.event(channel?"dma1":"dma0",src,dst);
    }
};

uint64_t fnv1a64(const uint8_t* data, size_t size) {
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) {
        hash ^= data[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

ScspFrameSnapshot capture_scsp_stream_snapshot(ymir::Saturn& saturn, uint32_t frame) {
    constexpr uint8_t kFirstStreamSlot = 28u;
    constexpr uint32_t kStreamHalfSamples = 4096u;
    constexpr uint32_t kStreamLoopSamples = 2u * kStreamHalfSamples;

    ScspFrameSnapshot snapshot{};
    snapshot.frame = frame;

    std::ostringstream sound_ram_out;
    saturn.SCSP.DumpWRAM(sound_ram_out);
    const std::string sound_ram = sound_ram_out.str();
    const auto& slots = saturn.SCSP.GetProbe().GetSlots();

    for (uint8_t i = 0; i < snapshot.stream_slots.size(); ++i) {
        const uint8_t slot_index = static_cast<uint8_t>(kFirstStreamSlot + i);
        const auto& slot = slots[slot_index];
        ScspSlotSnapshot& out = snapshot.stream_slots[i];

        out.index = slot_index;
        out.active = slot.active;
        out.key_on = slot.keyOnBit;
        out.pcm8 = slot.pcm8Bit;
        out.start_address = slot.startAddress;
        out.loop_start = slot.loopStartAddress;
        out.loop_end = slot.loopEndAddress;
        out.curr_sample = slot.currSample;
        out.loop_control = static_cast<uint8_t>(slot.loopControl);
        out.octave = slot.octave;
        // Ymir stores FNS internally with bit 10 toggled; expose the
        // register-visible value so harness assertions match the SCSP manual.
        out.fns = static_cast<uint16_t>(slot.freqNumSwitch ^ 0x400u);
        out.total_level = slot.totalLevel;
        out.direct_send_level = slot.directSendLevel;
        out.direct_pan = slot.directPan;

        if (!slot.pcm8Bit &&
            static_cast<uint32_t>(slot.loopEndAddress) + 1u == kStreamLoopSamples) {
            constexpr uint32_t kBytesPerSample = 2u;
            constexpr uint32_t kHalfBytes = kStreamHalfSamples * kBytesPerSample;
            const uint32_t first = slot.startAddress;
            const uint32_t second = first + kHalfBytes;
            if (second + kHalfBytes <= sound_ram.size()) {
                const auto* bytes = reinterpret_cast<const uint8_t*>(sound_ram.data());
                out.ram_half_hash_valid = true;
                out.ram_half_hashes[0] = fnv1a64(bytes + first, kHalfBytes);
                out.ram_half_hashes[1] = fnv1a64(bytes + second, kHalfBytes);
            }
        }
    }
    return snapshot;
}

// Scheduled single-button press for --pad-button: held (bit set, matching
// Ymir's PeripheralReport.buttons convention — see the pre-existing
// PROBE_HOLD_START callback below) for frame indices in
// [pad_press_at, pad_release_at) of phase 3 (the injected program's run),
// released every other frame. File-scope state because Ymir's report
// callback is a plain C function pointer, not a capturing std::function.
uint32_t g_pad_frame_counter = 0;
uint32_t g_pad_held_observed = 0; // times the report callback actually reported the button held
ymir::peripheral::Button g_pad_button = ymir::peripheral::Button::None;
uint32_t g_pad_press_at = 0;
uint32_t g_pad_release_at = 0;
// The BIOS polls peripherals on its own during the --boot-frames warm-up
// (phase 1, before our program has even been injected), which would
// otherwise burn through the press/release frame window before phase 3
// starts. Counting only starts once this is set, right before phase 3.
bool g_pad_active = false;

// Frame-indexed input timeline for --pad-script. Each entry says "from this
// program frame onward, hold exactly these buttons", so a whole play session
// is a short text file rather than a single press window. File scope because
// Ymir's report callback is a plain function pointer.
struct PadEvent {
    uint32_t frame;
    ymir::peripheral::Button buttons;
};
std::vector<PadEvent> g_pad_script;
// The emulated frame index within phase 3, set by the run loop rather than
// counted inside the report callback: the SMPC polls at a rate the program
// controls, so counting reports would make the timeline depend on how often
// the game happens to read the pad.
uint32_t g_pad_frame_index = 0;
bool g_pad_use_script = false;
bool g_pad_script_game_frame = false;

// --port-device / --device-script: what is plugged into each port and its
// value timeline. A script line is "FRAME PORT key=value ..." (PORT 1 or 2);
// the keys given replace those fields of that port's state from that
// emulated frame onward, the others persist:
//   buttons=UP+A   held buttons          analog=0|1   3D pad analog mode
//   x= y= l= r=    3D pad axes (0..255)  dx= dy=      mouse counts per report
//   left= middle= right= start=          mouse buttons (0|1)
struct DeviceKeys {
    ymir::peripheral::Button buttons = ymir::peripheral::Button::None;  // "down" mask
    bool analog = true;
    uint8_t x = 0x80, y = 0x80, l = 0, r = 0;
    int16_t dx = 0, dy = 0;
    bool left = false, middle = false, right = false, start = false;
};
struct DevicePoint {
    uint32_t frame;
    uint8_t port;  // 0 or 1
    DeviceKeys keys;
};
std::vector<DevicePoint> g_device_script;

DeviceKeys device_keys_at(uint32_t frame, uint8_t port) {
    DeviceKeys keys;
    for (const DevicePoint& p : g_device_script) {
        if (p.frame > frame) break;
        if (p.port == port) keys = p.keys;
    }
    return keys;
}

ymir::peripheral::Button button_from_name(const std::string& name) {
    using ymir::peripheral::Button;
    if (name == "UP") return Button::Up;
    if (name == "DOWN") return Button::Down;
    if (name == "LEFT") return Button::Left;
    if (name == "RIGHT") return Button::Right;
    if (name == "START") return Button::Start;
    if (name == "A") return Button::A;
    if (name == "B") return Button::B;
    if (name == "C") return Button::C;
    if (name == "X") return Button::X;
    if (name == "Y") return Button::Y;
    if (name == "Z") return Button::Z;
    if (name == "L") return Button::L;
    if (name == "R") return Button::R;
    return Button::None;
}

// "UP+A", "START", "NONE" -> a button mask.
ymir::peripheral::Button buttons_from_spec(const std::string& spec) {
    using ymir::peripheral::Button;
    if (spec.empty() || spec == "NONE" || spec == "-") {
        return Button::None;
    }
    Button mask = Button::None;
    size_t start = 0;
    while (start <= spec.size()) {
        const size_t plus = spec.find('+', start);
        const std::string name = spec.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        if (!name.empty()) {
            const Button b = button_from_name(name);
            if (b == Button::None) {
                std::fprintf(stderr, "unknown button in spec: %s\n", name.c_str());
                return Button::None;
            }
            mask = static_cast<Button>(static_cast<uint16_t>(mask) | static_cast<uint16_t>(b));
        }
        if (plus == std::string::npos) {
            break;
        }
        start = plus + 1;
    }
    return mask;
}

// Converts a "these buttons are down" mask into what the SMPC actually
// reports.
//
// Ymir's peripheral_report.hpp is explicit about this: "Button states
// (1=released, 0=pressed)", and the enum's Default is All. So Button::None --
// which reads like "nothing pressed" -- is every button held at once, and a
// single-button mask is every button EXCEPT that one. Getting it backwards
// still moves the game, which is why it survived: a script that meant LEFT
// was really sending everything-but-LEFT, and the guest dutifully did
// something different for each script.
ymir::peripheral::Button pad_report(ymir::peripheral::Button down) {
    using ymir::peripheral::Button;
    return static_cast<Button>(
        static_cast<uint16_t>(Button::All) & ~static_cast<uint16_t>(down));
}

// Fills one port's report from its device-script state. Ymir hands the
// peripheral type in `report.type`; the port number is the callback context.
void device_report(ymir::peripheral::PeripheralReport& report, void* context) {
    using namespace ymir::peripheral;
    const uint8_t port = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(context));
    const DeviceKeys keys = g_pad_active ? device_keys_at(g_pad_frame_index, port) : DeviceKeys{};
    switch (report.type) {
    case PeripheralType::ControlPad:
        report.report.controlPad.buttons = pad_report(keys.buttons);
        break;
    case PeripheralType::AnalogPad:
        report.report.analogPad.buttons = pad_report(keys.buttons);
        report.report.analogPad.analog = keys.analog;
        report.report.analogPad.x = keys.x;
        report.report.analogPad.y = keys.y;
        report.report.analogPad.l = keys.l;
        report.report.analogPad.r = keys.r;
        break;
    case PeripheralType::ShuttleMouse:
        report.report.shuttleMouse.start = keys.start;
        report.report.shuttleMouse.left = keys.left;
        report.report.shuttleMouse.middle = keys.middle;
        report.report.shuttleMouse.right = keys.right;
        report.report.shuttleMouse.x = keys.dx;
        report.report.shuttleMouse.y = keys.dy;
        break;
    default:
        break;
    }
}

// Applies "key=value" to `keys`. False on an unknown key or bad value.
bool apply_device_field(DeviceKeys& keys, const std::string& field) {
    const size_t eq = field.find('=');
    if (eq == std::string::npos) return false;
    const std::string key = field.substr(0, eq);
    const std::string value = field.substr(eq + 1);
    const long number = std::strtol(value.c_str(), nullptr, 0);
    if (key == "buttons") keys.buttons = buttons_from_spec(value);
    else if (key == "analog") keys.analog = number != 0;
    else if (key == "x") keys.x = static_cast<uint8_t>(number);
    else if (key == "y") keys.y = static_cast<uint8_t>(number);
    else if (key == "l") keys.l = static_cast<uint8_t>(number);
    else if (key == "r") keys.r = static_cast<uint8_t>(number);
    else if (key == "dx") keys.dx = static_cast<int16_t>(number);
    else if (key == "dy") keys.dy = static_cast<int16_t>(number);
    else if (key == "left") keys.left = number != 0;
    else if (key == "middle") keys.middle = number != 0;
    else if (key == "right") keys.right = number != 0;
    else if (key == "start") keys.start = number != 0;
    else return false;
    return true;
}

// Buttons held at a given program frame: the most recent script entry at or
// before it.
ymir::peripheral::Button buttons_at_frame(uint32_t frame) {
    ymir::peripheral::Button held = ymir::peripheral::Button::None;
    for (const PadEvent& e : g_pad_script) {
        if (e.frame > frame) {
            break;
        }
        held = e.buttons;
    }
    return held;
}

struct Args {
    bool sh2_cache=false;
    uint32_t layer_mask=0x3Fu; // --layers: bit 0 sprite (VDP1), 1 RBG0, 2 NBG0, 3 NBG1, 4 NBG2, 5 NBG3
    std::string debug_profile;
    uint32_t trace_from=0,trace_frames=std::numeric_limits<uint32_t>::max(),trace_capacity=65536;
    std::vector<uint32_t> snapshot_pcs;
    std::string iso_path;
    std::string bios_path;
    bool bios_boot = false;
    std::string cdb_rom_path;
    uint32_t boot_marker = 0;
    std::string bin_path;
    std::string out_path = "probe.json";
    uint32_t frames = 60;
    uint32_t inject_dma_illegal_frame = std::numeric_limits<uint32_t>::max();
    uint32_t inject_dma_illegal_pc = 0u;
    uint32_t inject_dma_invalid_source_pc = 0u;
    uint32_t boot_frames = 90; // BIOS-only frames run before injecting --bin
    bool fill_wram_low = false;
    uint8_t wram_low_fill = 0;
    std::vector<VramRange> vdp2_vram_ranges;
    uint32_t fb_sample_count = 16; // first N bytes of the VDP1 display framebuffer
    std::string dump_wram_high_path; // diagnostic: raw 1MiB High Work RAM dump
    std::string misaligned_report_path; // SH-2 misaligned data accesses, one line per distinct PC
    uint32_t watch_address = 0;         // --watch-write ADDR:LEN:FROM: log the first writes into the range
    uint32_t watch_length = 0;          //   from emulated frame FROM on (either SH-2: pc, address, value)
    uint32_t watch_from = 0;
    struct MemDump { uint32_t address; uint32_t bytes; std::string path; };
    std::vector<MemDump> mem_dumps;  // --dump-mem: any bus range (Low WRAM, cartridge, ...)
    std::string dump_sound_ram_path; // diagnostic: raw 512KiB SCSP Sound RAM dump
    std::string dump_audio_path;     // SCSP output from the program start, stereo int16 little-endian
    bool pal = false;                // run the console in the PAL video standard (50 Hz)
    std::string dump_fb_path;        // raw VDP1 display framebuffer, for visual checks
    std::string profile_pc_path;     // one master-SH2 PC sample per frame, for profiling
    std::string profile_slave_pc_path;   // one slave-SH2 "PC PR" sample per frame: PR names a leaf's caller
    std::string profile_cycles_path; // master-SH2 cycles consumed by each program frame
    std::string profile_instructions_path; // master/slave SH-2 instructions per frame
    std::string profile_transfers_path; // VDP1 VRAM, VDP2 VRAM and CRAM words per frame
    std::string pad_script_path;     // frame-indexed input timeline
    std::string device_script_path;  // per-port device values, see g_device_script
    std::string port_device[2];      // "pad", "analog", "mouse", "none"; empty = unchanged
    bool pad_script_game_frame = false;
    std::string backup_ram_path;     // persistent 32 KiB internal Backup RAM image
    bool smpc_configured = false;    // BIOS boot without the language and date screens
    std::string backup_cart_path;    // existing external image; mapped copy-on-write
    std::string backup_cart_fixture; // throwaway external image; created formatted, guest writes persist
    std::string ram_cart = "none";  // none, 1m, 4m: volatile expansion
    std::vector<std::pair<uint32_t, std::string>> screenshots;  // frame -> PNG path
    std::string video_observations_path;
    std::string vdp2_trace_path;     // every VDP2 register change, field by field
    harness::video::Crop video_crop;
    // --screenshot-when: shoot `delay` frames after the big-endian word at `address` first
    // reaches `value` (a guest frame counter, so the shot lands on a game frame, not a VBlank).
    struct ShotWhen { uint32_t address; uint32_t value; uint32_t delay; std::string path; int64_t reached = -1; };
    std::vector<ShotWhen> screenshots_when;
    bool print_sh2_state = false;    // diagnostic: master SH2 PC/registers to stderr
    std::string pad_button;          // e.g. "A", "UP" — scheduled single-button press
    uint32_t pad_press_at = 0;       // frame index (within --frames) buttons becomes held
    uint32_t pad_release_at = 0;     // frame index buttons becomes released again
    bool scsp_trace = false;          // sample SCSP stream slots/Sound RAM every program frame
    uint32_t slave_reset_entry = 0;  // Ymir direct-injection compatibility handoff
    uint32_t skybridge_telemetry_address = 0;
    std::string skybridge_telemetry_csv_path;
    uint32_t parallel_runtime_telemetry_address = 0;
    std::string parallel_runtime_telemetry_csv_path;
};

constexpr uint32_t kSkybridgeTelemetryMagic = 0x5342544Du;
constexpr uint32_t kSkybridgeTelemetryVersion = 5u;
constexpr uint32_t kSkybridgeTelemetryWords = 66u;
constexpr uint32_t kSkybridgeTelemetryHeaderBytes = 20u;

struct SkybridgeTelemetrySample {
    uint32_t emulated_frame = 0u;
    std::array<uint32_t, kSkybridgeTelemetryWords> words{};
};

constexpr std::array<const char*, kSkybridgeTelemetryWords> kSkybridgeTelemetryNames = {
    "serial", "frame", "game_ticks", "game_hash", "animation_hash", "merge_order_hash",
    "frame_cpu_ms", "frame_ms", "wait_ms", "visible_gems", "master_items",
    "slave_items", "master_faces", "slave_faces", "merge_batches", "merged_faces",
    "animation_submitted", "animation_completed", "animation_failed",
    "animation_master", "animation_slave", "geometry_submitted", "geometry_completed",
    "geometry_failed", "geometry_master", "geometry_slave", "timeouts", "failures",
    "recovery_blocked", "gem_pending", "gem_task_state", "fault_mask",
    "sync_fallback_items", "game_course", "game_pickups", "game_paused",
    "game_finished", "game_support", "game_x", "game_y", "game_z",
    "game_vx", "game_vy", "game_vz", "animation_clip", "animation_frame",
    "animation_time", "pad_held", "pad_pressed",
    "frame_cpu_frt_ticks", "frame_frt_ticks", "geometry_prepare_frt_ticks",
    "geometry_merge_frt_ticks", "task_input_publish_frt_ticks",
    "task_submit_frt_ticks", "task_wait_frt_ticks", "task_completion_frt_ticks",
    "task_release_frt_ticks", "task_master_frt_ticks", "task_slave_frt_ticks",
    "scene_painter_frt_ticks", "scene_emit_frt_ticks", "scene_command_hash",
    "scene_command_count", "scene_command_capacity",
    "timer_read_overhead_frt_ticks"
};

constexpr uint32_t kParallelRuntimeTelemetryMagic = 0x5052544Du;
constexpr uint32_t kParallelRuntimeTelemetryVersion = 2u;
constexpr uint32_t kParallelRuntimeTelemetryWords = 93u;
constexpr uint32_t kParallelRuntimeTelemetryHeaderBytes = 20u;
struct ParallelRuntimeTelemetrySample {
    uint32_t emulated_frame = 0u;
    std::array<uint32_t, kParallelRuntimeTelemetryWords> words{};
};
constexpr std::array<const char*, kParallelRuntimeTelemetryWords>
kParallelRuntimeTelemetryNames = {
    "serial", "frame", "mode", "geometry_objects", "faces_per_object",
    "source_faces", "prepared_faces", "geometry_match",
    "geometry_validation_stage", "geometry_validation_index",
    "master_frt_read_overhead_ticks", "worker_task_ticks", "completion_ticks",
    "direct_prepare_ticks", "direct_merge_ticks", "direct_total_ticks",
    "async_submit_ticks", "executor_submit_ticks", "publish_ticks",
    "master_overlap_ticks", "async_wait_ticks", "async_completion_ticks",
    "async_merge_ticks", "async_release_ticks", "async_total_ticks",
    "micro0_payload_bytes", "micro0_iterations", "micro0_direct_ticks",
    "micro0_submit_ticks", "micro0_executor_submit_ticks", "micro0_master_overlap_ticks",
    "micro0_wait_ticks", "micro0_completion_ticks", "micro0_release_ticks",
    "micro0_pipeline_ticks", "micro0_worker_ticks", "micro0_master_tasks",
    "micro0_slave_tasks", "micro0_output_match", "micro0_worker_frt_start",
    "micro0_worker_frt_end", "micro0_worker_frt_delta",
    "micro1_payload_bytes", "micro1_iterations", "micro1_direct_ticks",
    "micro1_submit_ticks", "micro1_executor_submit_ticks", "micro1_master_overlap_ticks",
    "micro1_wait_ticks", "micro1_completion_ticks", "micro1_release_ticks",
    "micro1_pipeline_ticks", "micro1_worker_ticks", "micro1_master_tasks",
    "micro1_slave_tasks", "micro1_output_match", "micro1_worker_frt_start",
    "micro1_worker_frt_end", "micro1_worker_frt_delta",
    "micro2_payload_bytes", "micro2_iterations", "micro2_direct_ticks",
    "micro2_submit_ticks", "micro2_executor_submit_ticks", "micro2_master_overlap_ticks",
    "micro2_wait_ticks", "micro2_completion_ticks", "micro2_release_ticks",
    "micro2_pipeline_ticks", "micro2_worker_ticks", "micro2_master_tasks",
    "micro2_slave_tasks", "micro2_output_match", "micro2_worker_frt_start",
    "micro2_worker_frt_end", "micro2_worker_frt_delta",
    "micro3_payload_bytes", "micro3_iterations", "micro3_direct_ticks",
    "micro3_submit_ticks", "micro3_executor_submit_ticks", "micro3_master_overlap_ticks",
    "micro3_wait_ticks", "micro3_completion_ticks", "micro3_release_ticks",
    "micro3_pipeline_ticks", "micro3_worker_ticks", "micro3_master_tasks",
    "micro3_slave_tasks", "micro3_output_match", "micro3_worker_frt_start",
    "micro3_worker_frt_end", "micro3_worker_frt_delta"
};

void print_usage() {
    std::fprintf(stderr,
        "usage: probe --iso <path> --bios <path> [--bin <path>] [--out <path>] [--frames N]\n"
        "             [--boot-frames N] [--dump-vram BASE_WORD:WORD_COUNT ...] [--fb-sample N]\n"
        "             [--sh2-cache on|off] [--debug-profile PREFIX] [--trace-from FRAME] [--trace-frames N]\n"
        "             [--trace-capacity N] [--snapshot-pc ADDRESS ...] (requires --debug-profile)\n"
        "             [--wram-low-fill BYTE] (injection only; prefill Low WRAM before program entry)\n"
        "             [--dump-wram-high <path>] [--misaligned-report <path>] [--watch-write ADDR:LEN[:FROM_FRAME]] [--dump-mem ADDR:BYTES:PATH ...] [--dump-sound-ram <path>] [--dump-audio <path>] [--pal] [--dump-fb <path>]\n"
        "             [--profile-pc <path>] [--profile-slave-pc <path>] [--profile-cycles <path>] [--profile-instructions <path>] [--profile-transfers <path>] [--print-sh2-state]\n"
        "             [--pad-script <path>] [--screenshot FRAME:PATH ...] [--screenshot-when ADDR:VALUE[+DELAY]:PATH ...]\n"
        "             [--video-observations CSV] [--video-crop X:Y:WIDTH:HEIGHT] (composited RGB changes per field)\n"
        "             [--vdp2-trace CSV] (every VDP2 register change, sampled at the end of each field)\n"
        "             [--port-device 1|2:pad|analog|mouse|none|test-tap ...] [--device-script <path>]\n"
        "             [--pad-button NAME] [--pad-press-at N] [--pad-release-at N]\n"
        "             [--boot-mode injection|bios] [--smpc-configured] [--cdb-rom <local-path>] [--boot-marker ADDR]\n"
        "             [--inject-dma-illegal FRAME] [--inject-dma-illegal-pc ADDRESS | --inject-dma-invalid-source-pc ADDRESS]\n"
        "             [--backup-ram <path>] [--backup-cart <existing-path>] [--backup-cart-fixture <path>] [--ram-cart none|1m|4m] [--scsp-trace]\n"
        "             [--slave-reset-entry <address>]\n");
}

bool parse_vram_range(const std::string& spec, VramRange* out) {
    size_t colon = spec.find(':');
    if (colon == std::string::npos) {
        return false;
    }
    out->base_word = static_cast<uint32_t>(std::strtoul(spec.substr(0, colon).c_str(), nullptr, 0));
    out->word_count = static_cast<uint32_t>(std::strtoul(spec.substr(colon + 1).c_str(), nullptr, 0));
    return out->word_count > 0;
}

bool parse_args(int argc, char** argv, Args* out) {
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        auto next = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", flag);
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--layers") {
            const char* v=next("--layers");
            if(!v)return false;
            out->layer_mask=static_cast<uint32_t>(std::strtoul(v,nullptr,0));
        } else if (arg == "--sh2-cache") {
            const char* v=next("--sh2-cache");
            if(!v || (std::string(v)!="on" && std::string(v)!="off")) {
                std::fprintf(stderr,"invalid --sh2-cache: use on or off\n");return false;
            }
            out->sh2_cache=std::string(v)=="on";
        } else if(arg=="--debug-profile") {
            const char* v=next("--debug-profile");if(!v || !*v)return false;
            out->debug_profile=v;
        } else if(arg=="--trace-from" || arg=="--trace-frames" || arg=="--trace-capacity" || arg=="--snapshot-pc") {
            const char* v=next(arg.c_str());char* end=nullptr;
            const unsigned long long n=v?std::strtoull(v,&end,0):0;
            if(!v || *v=='-' || !*v || *end || n>UINT32_MAX ||
               (arg=="--trace-frames" && n==0) ||
               (arg=="--trace-capacity" && (n==0 || n>1048576))) {
                std::fprintf(stderr,"invalid %s value\n",arg.c_str());return false;
            }
            if(arg=="--trace-from")out->trace_from=static_cast<uint32_t>(n);
            else if(arg=="--trace-frames")out->trace_frames=static_cast<uint32_t>(n);
            else if(arg=="--trace-capacity")out->trace_capacity=static_cast<uint32_t>(n);
            else out->snapshot_pcs.push_back(static_cast<uint32_t>(n));
        } else if (arg == "--iso") {
            const char* v = next("--iso");
            if (!v) return false;
            out->iso_path = v;
        } else if (arg == "--bios") {
            const char* v = next("--bios");
            if (!v) return false;
            out->bios_path = v;
        } else if (arg == "--boot-mode") {
            const char* v = next("--boot-mode");
            if (!v || (std::string(v) != "bios" && std::string(v) != "injection")) return false;
            out->bios_boot = std::string(v) == "bios";
        } else if (arg == "--cdb-rom") {
            const char* v = next("--cdb-rom"); if (!v) return false;
            out->cdb_rom_path = v;
        } else if (arg == "--boot-marker") {
            const char* v = next("--boot-marker"); if (!v) return false;
            out->boot_marker = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--bin") {
            const char* v = next("--bin");
            if (!v) return false;
            out->bin_path = v;
        } else if (arg == "--out") {
            const char* v = next("--out");
            if (!v) return false;
            out->out_path = v;
        } else if (arg == "--frames") {
            const char* v = next("--frames");
            if (!v) return false;
            out->frames = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--boot-frames") {
            const char* v = next("--boot-frames");
            if (!v) return false;
            out->boot_frames = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--fb-sample") {
            const char* v = next("--fb-sample");
            if (!v) return false;
            out->fb_sample_count = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--dump-sound-ram") {
            const char* v = next("--dump-sound-ram");
            if (!v) return false;
            out->dump_sound_ram_path = v;
        } else if (arg == "--pal") {
            out->pal = true;
        } else if (arg == "--dump-audio") {
            const char* v = next("--dump-audio");
            if (!v) return false;
            out->dump_audio_path = v;
        } else if (arg == "--dump-wram-high") {
            const char* v = next("--dump-wram-high");
            if (!v) return false;
            out->dump_wram_high_path = v;
        } else if (arg == "--watch-write") {
            const char* v = next("--watch-write");
            if (!v) return false;
            char* end = nullptr;
            out->watch_address = static_cast<uint32_t>(std::strtoul(v, &end, 0)) & 0x07FF'FFFFu;
            if (*end == ':') out->watch_length = static_cast<uint32_t>(std::strtoul(end + 1, &end, 0));
            if (*end == ':') out->watch_from = static_cast<uint32_t>(std::strtoul(end + 1, &end, 0));
            if (out->watch_length == 0) {
                std::fprintf(stderr, "--watch-write needs ADDR:LEN[:FROM_FRAME]\n");
                return false;
            }
        } else if (arg == "--misaligned-report") {
            const char* v = next("--misaligned-report");
            if (!v) return false;
            out->misaligned_report_path = v;
        } else if(arg=="--vdp2-trace") {
            const char* v=next("--vdp2-trace");
            if(!v || !*v)return false;
            out->vdp2_trace_path=v;
        } else if(arg=="--video-observations") {
            const char* v=next("--video-observations");
            if(!v || !*v)return false;
            out->video_observations_path=v;
        } else if(arg=="--video-crop") {
            const char* v=next("--video-crop");
            if(!v || !harness::video::parse_crop(v,out->video_crop)) {
                std::fprintf(stderr,"invalid --video-crop: use X:Y:WIDTH:HEIGHT with positive dimensions\n");
                return false;
            }
        } else if (arg == "--screenshot") {
            const char* v = next("--screenshot");
            if (!v) return false;
            const std::string spec(v);
            // The FIRST colon separates the frame number from the path: a
            // frame number never contains one, but a Windows path does
            // ("C:/..."), so searching from the right splits in the wrong
            // place and silently drops the drive letter.
            const size_t colon = spec.find(':');
            if (colon == std::string::npos || colon == 0) {
                std::fprintf(stderr, "invalid --screenshot spec: %s (want FRAME:PATH)\n", v);
                return false;
            }
            out->screenshots.emplace_back(
                static_cast<uint32_t>(std::strtoul(spec.substr(0, colon).c_str(), nullptr, 0)),
                spec.substr(colon + 1));
        } else if (arg == "--pad-script") {
            const char* v = next("--pad-script");
            if (!v) return false;
            out->pad_script_path = v;
        } else if (arg == "--inject-dma-illegal") {
            const char* v = next("--inject-dma-illegal");
            if (!v) return false;
            out->inject_dma_illegal_frame = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--inject-dma-illegal-pc") {
            const char* v = next("--inject-dma-illegal-pc");
            if (!v) return false;
            out->inject_dma_illegal_pc = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--inject-dma-invalid-source-pc") {
            const char* v = next("--inject-dma-invalid-source-pc");
            if (!v) return false;
            out->inject_dma_invalid_source_pc = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--device-script") {
            const char* v = next("--device-script");
            if (!v) return false;
            out->device_script_path = v;
        } else if (arg == "--port-device") {
            const char* v = next("--port-device");
            if (!v) return false;
            const std::string spec = v;
            if (spec.size() < 3 || spec[1] != ':' || (spec[0] != '1' && spec[0] != '2')) {
                std::fprintf(stderr, "invalid --port-device spec: %s (want 1|2:pad|analog|mouse|none|test-tap)\n", v);
                return false;
            }
            out->port_device[spec[0] - '1'] = spec.substr(2);
        } else if (arg == "--pad-script-game-frame") {
            out->pad_script_game_frame = true;
        } else if (arg == "--profile-pc") {
            const char* v = next("--profile-pc");
            if (!v) return false;
            out->profile_pc_path = v;
        } else if (arg == "--profile-slave-pc") {
            const char* v = next("--profile-slave-pc");
            if (!v) return false;
            out->profile_slave_pc_path = v;
        } else if (arg == "--profile-cycles") {
            const char* v = next("--profile-cycles");
            if (!v) return false;
            out->profile_cycles_path = v;
        } else if (arg == "--profile-instructions") {
            const char* v = next("--profile-instructions");
            if (!v) return false;
            out->profile_instructions_path = v;
        } else if (arg == "--profile-transfers") {
            const char* v = next("--profile-transfers");
            if (!v) return false;
            out->profile_transfers_path = v;
        } else if (arg == "--dump-fb") {
            const char* v = next("--dump-fb");
            if (!v) return false;
            out->dump_fb_path = v;
        } else if (arg == "--print-sh2-state") {
            out->print_sh2_state = true;
        } else if (arg == "--pad-button") {
            const char* v = next("--pad-button");
            if (!v) return false;
            out->pad_button = v;
        } else if (arg == "--pad-press-at") {
            const char* v = next("--pad-press-at");
            if (!v) return false;
            out->pad_press_at = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--pad-release-at") {
            const char* v = next("--pad-release-at");
            if (!v) return false;
            out->pad_release_at = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--smpc-configured") {
            out->smpc_configured = true;
        } else if (arg == "--backup-ram") {
            const char* v = next("--backup-ram");
            if (!v) return false;
            out->backup_ram_path = v;
        } else if (arg == "--backup-cart") {
            const char* v = next("--backup-cart");
            if (!v) return false;
            out->backup_cart_path = v;
        } else if (arg == "--backup-cart-fixture") {
            const char* v = next("--backup-cart-fixture");
            if (!v) return false;
            out->backup_cart_fixture = v;
        } else if (arg == "--ram-cart") {
            const char* v = next("--ram-cart");
            if (!v) return false;
            out->ram_cart = v;
            if (out->ram_cart != "none" && out->ram_cart != "1m" && out->ram_cart != "4m") {
                std::fprintf(stderr, "invalid --ram-cart: %s (use none, 1m, or 4m)\n", v);
                return false;
            }
        } else if (arg == "--scsp-trace") {
            out->scsp_trace = true;
        } else if (arg == "--slave-reset-entry") {
            const char* v = next("--slave-reset-entry");
            if (!v) return false;
            out->slave_reset_entry = static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--skybridge-telemetry-address") {
            const char* v = next("--skybridge-telemetry-address");
            if (!v) return false;
            out->skybridge_telemetry_address =
                static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--skybridge-telemetry-csv") {
            const char* v = next("--skybridge-telemetry-csv");
            if (!v) return false;
            out->skybridge_telemetry_csv_path = v;
        } else if (arg == "--parallel-runtime-telemetry-address") {
            const char* v = next("--parallel-runtime-telemetry-address");
            if (!v) return false;
            out->parallel_runtime_telemetry_address =
                static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
        } else if (arg == "--parallel-runtime-telemetry-csv") {
            const char* v = next("--parallel-runtime-telemetry-csv");
            if (!v) return false;
            out->parallel_runtime_telemetry_csv_path = v;
        } else if (arg == "--wram-low-fill") {
            const char* v = next("--wram-low-fill");
            if (!v) return false;
            char* end = nullptr;
            const unsigned long value = std::strtoul(v,&end,0);
            if (end==v || *end || value>255u) {
                std::fprintf(stderr,"invalid --wram-low-fill byte: %s\n",v);
                return false;
            }
            out->fill_wram_low=true;
            out->wram_low_fill=static_cast<uint8_t>(value);
        } else if (arg == "--dump-mem") {
            const char* v = next("--dump-mem");
            if (!v) return false;
            const std::string spec = v;
            const size_t a = spec.find(':');
            const size_t b = a == std::string::npos ? a : spec.find(':', a + 1);
            if (b == std::string::npos || b + 1 >= spec.size()) {
                std::fprintf(stderr, "invalid --dump-mem spec: %s (want ADDR:BYTES:PATH)\n", v);
                return false;
            }
            out->mem_dumps.push_back({static_cast<uint32_t>(std::strtoul(spec.substr(0, a).c_str(), nullptr, 0)),
                                      static_cast<uint32_t>(std::strtoul(spec.substr(a + 1, b - a - 1).c_str(), nullptr, 0)),
                                      spec.substr(b + 1)});
        } else if (arg == "--screenshot-when") {
            const char* v = next("--screenshot-when");
            if (!v) return false;
            const std::string spec = v;
            const size_t a = spec.find(':');
            const size_t b = a == std::string::npos ? a : spec.find(':', a + 1);
            if (a == 0 || b == std::string::npos || b + 1 >= spec.size()) {
                std::fprintf(stderr, "invalid --screenshot-when spec: %s (want ADDR:VALUE[+DELAY]:PATH)\n", v);
                return false;
            }
            const std::string when = spec.substr(a + 1, b - a - 1);
            const size_t plus = when.find('+');
            Args::ShotWhen shot;
            shot.address = static_cast<uint32_t>(std::strtoul(spec.substr(0, a).c_str(), nullptr, 0));
            shot.value = static_cast<uint32_t>(std::strtoul(when.substr(0, plus).c_str(), nullptr, 0));
            shot.delay = plus == std::string::npos
                             ? 0u
                             : static_cast<uint32_t>(std::strtoul(when.substr(plus + 1).c_str(), nullptr, 0));
            shot.path = spec.substr(b + 1);
            out->screenshots_when.push_back(shot);
        } else if (arg == "--dump-vram") {
            const char* v = next("--dump-vram");
            if (!v) return false;
            VramRange range;
            if (!parse_vram_range(v, &range)) {
                std::fprintf(stderr, "invalid --dump-vram spec: %s (want BASE_WORD:WORD_COUNT)\n", v);
                return false;
            }
            out->vdp2_vram_ranges.push_back(range);
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            return false;
        }
    }
    if (out->iso_path.empty() || out->bios_path.empty() || (!out->bios_boot && out->bin_path.empty())) {
        std::fprintf(stderr, "--iso, --bios and --bin are required\n");
        return false;
    }
    if((out->trace_from || out->trace_frames!=UINT32_MAX || out->trace_capacity!=65536 ||
        !out->snapshot_pcs.empty()) && out->debug_profile.empty()) {
        std::fprintf(stderr,"trace options require --debug-profile\n");return false;
    }
    if(!out->debug_profile.empty() && (out->trace_from>=out->frames || out->snapshot_pcs.size()>64)) {
        std::fprintf(stderr,"debug profile needs a nonempty frame window and at most 64 snapshot PCs\n");return false;
    }
    if (out->bios_boot && out->slave_reset_entry != 0u) {
        std::fprintf(stderr, "BIOS boot forbids the synthetic Slave handoff\n"); return false;
    }
    if (out->bios_boot && out->fill_wram_low) {
        std::fprintf(stderr,"--wram-low-fill requires injection mode\n"); return false;
    }
    if (!out->bios_boot && !out->cdb_rom_path.empty()) {
        std::fprintf(stderr, "--cdb-rom requires --boot-mode bios\n"); return false;
    }
    if (!out->pad_button.empty() && button_from_name(out->pad_button) == ymir::peripheral::Button::None) {
        std::fprintf(stderr, "unknown --pad-button: %s\n", out->pad_button.c_str());
        return false;
    }
    if ((out->skybridge_telemetry_address == 0u) !=
        out->skybridge_telemetry_csv_path.empty()) {
        std::fprintf(stderr,
            "Skybridge telemetry requires both address and CSV output path\n");
        return false;
    }
    if ((out->parallel_runtime_telemetry_address == 0u) !=
        out->parallel_runtime_telemetry_csv_path.empty()) {
        std::fprintf(stderr,
            "Parallel runtime telemetry requires both address and CSV output path\n");
        return false;
    }
    if(out->video_crop.width && out->video_observations_path.empty()) {
        std::fprintf(stderr,"--video-crop requires --video-observations\n");return false;
    }
    return true;
}

// Minimal JSON writer — the data here is entirely numeric/string, so no
// general-purpose JSON library dependency is needed.
//
// Object members always go through key() (which emits its own comma+key);
// array elements go through array_prefix(), called from value() and from
// begin_object()/begin_array() when used as bare array elements. Which one
// applies is determined by the CURRENT (parent) frame at the time of the
// call, so begin_object()/begin_array() must call array_prefix() BEFORE
// pushing their own frame.
class JsonWriter {
public:
    explicit JsonWriter(std::ostream& out) : m_out(out) {}

    void begin_object() { array_prefix(); m_out << "{"; m_stack.push_back({false, true}); }
    void end_object() { m_stack.pop_back(); m_out << "}"; }

    void begin_array() { array_prefix(); m_out << "["; m_stack.push_back({true, true}); }
    void end_array() { m_stack.pop_back(); m_out << "]"; }

    void key(const char* name) {
        Frame& f = m_stack.back();
        if (!f.first) m_out << ",";
        f.first = false;
        m_out << "\"" << name << "\":";
    }

    void value(uint64_t v) { array_prefix(); m_out << v; }
    void value(int64_t v) { array_prefix(); m_out << v; }
    void value(bool v) { array_prefix(); m_out << (v ? "true" : "false"); }
    void value(const std::string& s) {
        array_prefix();
        write_escaped_string(s);
    }

private:
    struct Frame { bool is_array; bool first; };

    void write_escaped_string(const std::string& s) {
        m_out << "\"";
        for (char c : s) {
            switch (c) {
            case '"': m_out << "\\\""; break;
            case '\\': m_out << "\\\\"; break;
            case '\n': m_out << "\\n"; break;
            case '\r': m_out << "\\r"; break;
            case '\t': m_out << "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    m_out << buf;
                } else {
                    m_out << c;
                }
            }
        }
        m_out << "\"";
    }

    void array_prefix() {
        if (m_stack.empty()) return;
        Frame& f = m_stack.back();
        if (f.is_array) {
            if (!f.first) m_out << ",";
            f.first = false;
        }
    }

    std::ostream& m_out;
    std::vector<Frame> m_stack;
};

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return {};
    }
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// VDP2 VRAM word W at word address `w` occupies bytes [2w, 2w+1] in the raw
// dump, big-endian (matches Saturn/SH2 big-endian memory convention, and how
// libsaturn itself packs VRAM words — see examples/*/main.c bitmap upload).
uint16_t read_be_word(const std::vector<char>& bytes, uint32_t word_addr) {
    size_t byte_addr = static_cast<size_t>(word_addr) * 2u;
    if (byte_addr + 1 >= bytes.size()) {
        return 0;
    }
    uint8_t hi = static_cast<uint8_t>(bytes[byte_addr]);
    uint8_t lo = static_cast<uint8_t>(bytes[byte_addr + 1]);
    return static_cast<uint16_t>((hi << 8) | lo);
}

// IP.BIN (the Saturn boot header BIOS reads from sector 0) stores the
// program's load address at byte offset 0xF0 and its size at 0xF4, both
// big-endian 32-bit words — see tools/gen_ip_bin.py. Reading it back out of
// the built .iso (rather than hardcoding 0x06004000) keeps the harness in
// sync with the Makefile's APP_LOAD_ADDR_HEX if that ever changes.
uint32_t read_be32(const std::vector<uint8_t>& bytes, size_t byte_addr) {
    if (byte_addr + 4 > bytes.size()) {
        return 0;
    }
    return (static_cast<uint32_t>(bytes[byte_addr]) << 24) | (static_cast<uint32_t>(bytes[byte_addr + 1]) << 16) |
           (static_cast<uint32_t>(bytes[byte_addr + 2]) << 8) | static_cast<uint32_t>(bytes[byte_addr + 3]);
}

} // namespace

int main(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, &args)) {
        print_usage();
        return 2;
    }

    std::vector<uint8_t> bios = read_file(args.bios_path);
    if (bios.size() != ymir::sys::kIPLSize) {
        std::fprintf(stderr, "BIOS file %s is %zu bytes, expected exactly %zu (kIPLSize)\n",
                      args.bios_path.c_str(), bios.size(), ymir::sys::kIPLSize);
        return 1;
    }

    // Saturn embeds VDP1/VDP2 VRAM, work RAM and sound RAM as value members
    // (several MB total) — heap-allocate it rather than risk a stack overflow
    // constructing it as a local.
    auto saturn = std::make_unique<ymir::Saturn>();
    // Headless readback must finish on this thread before inspecting pixels or
    // VRAM. Otherwise host renderer lag can make tracing appear to change the
    // guest picture, and FrameSink races the renderer's callback thread.
    saturn->configuration.swRenderer.threadedVDP1=false;
    saturn->configuration.swRenderer.threadedVDP2=false;
    saturn->configuration.swRenderer.threadedDeinterlacer=false;
    saturn->EnableSH2CacheEmulation(args.sh2_cache);
    saturn->LoadIPL(std::span<uint8_t, ymir::sys::kIPLSize>(bios.data(), ymir::sys::kIPLSize));
    if (args.smpc_configured) {
        // A set STE tells the BIOS the console was configured before.
        ymir::smpc::PersistentSMPCData smpc_data;
        saturn->SMPC.SavePersistentData(smpc_data);
        smpc_data.STE = true;
        saturn->SMPC.LoadPersistentData(smpc_data);
    }

    if (!args.cdb_rom_path.empty()) {
        auto rom = read_file(args.cdb_rom_path);
        if (rom.size() != ymir::sh1::kROMSize) {
            std::fprintf(stderr, "Invalid user-provided CD Block ROM size\n"); return 1;
        }
        saturn->LoadCDBlockROM(std::span<uint8_t, ymir::sh1::kROMSize>(rom.data(), rom.size()));
        saturn->configuration.cdblock.useLLE = true;
    }

    if (!args.backup_ram_path.empty()) {
        // Ymir memory-maps the image in write-through mode when copyOnWrite is
        // false, so a second probe process can observe saves made by the first.
        // CreateFrom semantics inside Ymir also create/format a missing 32 KiB
        // internal image, which gives persistence tests a deterministic first
        // boot without committing any emulator-owned save image to the repo.
        std::error_code backup_error;
        saturn->mem.LoadInternalBackupMemoryImage(
            args.backup_ram_path, /*copyOnWrite=*/false, backup_error);
        if (backup_error) {
            std::fprintf(stderr, "failed to load internal Backup RAM image %s: %s\n",
                         args.backup_ram_path.c_str(), backup_error.message().c_str());
            return 1;
        }
    }

    if (!args.backup_cart_fixture.empty() && !args.backup_cart_path.empty()) {
        std::fprintf(stderr, "--backup-cart and --backup-cart-fixture are mutually exclusive\n");
        return 1;
    }
    if (args.ram_cart != "none" && (!args.backup_cart_path.empty() || !args.backup_cart_fixture.empty())) {
        std::fprintf(stderr, "a Backup Memory cart and DRAM expansion cannot occupy the same slot\n");
        return 1;
    }
    ymir::cart::DRAM8MbitCartridge* ram_cart_1m = nullptr;
    ymir::cart::DRAM32MbitCartridge* ram_cart_4m = nullptr;
    if (args.ram_cart == "1m") {
        ram_cart_1m = saturn->InsertCartridge<ymir::cart::DRAM8MbitCartridge>();
        if (ram_cart_1m == nullptr) return 1;
    } else if (args.ram_cart == "4m") {
        ram_cart_4m = saturn->InsertCartridge<ymir::cart::DRAM32MbitCartridge>();
        if (ram_cart_4m == nullptr) return 1;
    }

    ymir::cart::BackupMemoryCartridge* backup_cart = nullptr;
    uint64_t backup_cart_before_hash = 0u;
    if (!args.backup_cart_fixture.empty()) {
        // Throwaway fixture: created and formatted when missing (4 Mbit), guest
        // writes persist so a second process sees them. Never point this at a
        // user's real cartridge image.
        ymir::bup::BackupMemory cart_image;
        std::error_code cart_error;
        cart_image.CreateFrom(args.backup_cart_fixture, /*copyOnWrite=*/false, cart_error,
                              ymir::bup::BackupMemorySize::_4Mbit);
        if (cart_error) {
            std::fprintf(stderr, "failed to create backup cartridge fixture %s: %s\n",
                         args.backup_cart_fixture.c_str(), cart_error.message().c_str());
            return 1;
        }
        const auto bytes_before = cart_image.ReadAll();
        backup_cart_before_hash = fnv1a64(bytes_before.data(), bytes_before.size());
        backup_cart = saturn->InsertCartridge<ymir::cart::BackupMemoryCartridge>(
            std::move(cart_image));
        if (backup_cart == nullptr) {
            std::fprintf(stderr, "failed to insert backup cartridge fixture\n");
            return 1;
        }
    } else if (!args.backup_cart_path.empty()) {
        // Read-only diagnostic path: never create, resize or format images;
        // never persist guest writes to a user-supplied cartridge image.
        ymir::bup::BackupMemory cart_image;
        std::error_code cart_error;
        const auto result = cart_image.LoadFrom(
            args.backup_cart_path, /*copyOnWrite=*/true, cart_error);
        if (result != ymir::bup::BackupMemoryImageLoadResult::Success) {
            std::fprintf(stderr,
                         "failed to load existing backup cartridge image %s (result %u): %s\n",
                         args.backup_cart_path.c_str(),
                         static_cast<unsigned>(result), cart_error.message().c_str());
            return 1;
        }
        const auto bytes_before = cart_image.ReadAll();
        backup_cart_before_hash = fnv1a64(bytes_before.data(), bytes_before.size());
        backup_cart = saturn->InsertCartridge<ymir::cart::BackupMemoryCartridge>(
            std::move(cart_image));
        if (backup_cart == nullptr) {
            std::fprintf(stderr, "failed to insert backup cartridge\n");
            return 1;
        }
    }

    ymir::media::Disc disc;
    // LoadDisc tries several loaders in sequence (CHD, BIN/CUE, MDF/MDS, CCD,
    // ISO) and unconditionally invokes cbMsg on each rejected attempt (e.g.
    // "not a valid CHD") before the matching one succeeds — an empty
    // std::function here throws std::bad_function_call, so a real (if inert)
    // callback is required, not nullptr.
    auto loader_msg_cb = [](ymir::media::MessageType, std::string) {};
    if (!ymir::media::LoadDisc(args.iso_path, disc, /*preloadToRAM=*/true, loader_msg_cb)) {
        std::fprintf(stderr, "failed to load disc image: %s\n", args.iso_path.c_str());
        return 1;
    }
    // Read media user data, not the CUE text or the raw-sector sync header.
    std::array<uint8_t,2048> disc_ip{};
    if(disc.sessions.empty())return 1;
    const auto& first_session=disc.sessions.front();
    const auto& first_track=first_session.tracks[first_session.firstTrackIndex];
    if(!first_track.ReadSectorUserData(first_track.index01FrameAddress,disc_ip)) {
        std::fprintf(stderr,"cannot read disc IP header\n");return 1;
    }
    saturn->LoadDisc(std::move(disc));
    saturn->UsePreferredRegion();
    if (args.pal) saturn->SetVideoStandard(ymir::core::config::sys::VideoStandard::PAL);
    if (!args.pad_script_path.empty()) {
        // A whole play session as a text file: "FRAME BUTTONS" per line, the
        // buttons held from that program frame until the next line. Comments
        // start with '#'.
        std::ifstream script(args.pad_script_path);
        if (!script) {
            std::fprintf(stderr, "failed to open --pad-script: %s\n", args.pad_script_path.c_str());
            return 1;
        }
        std::string line;
        uint32_t lineno = 0;
        while (std::getline(script, line)) {
            ++lineno;
            const size_t hash = line.find('#');
            if (hash != std::string::npos) {
                line = line.substr(0, hash);
            }
            std::istringstream ls(line);
            uint32_t frame = 0;
            std::string spec;
            if (!(ls >> frame >> spec)) {
                continue;  // blank or comment-only
            }
            g_pad_script.push_back({frame, buttons_from_spec(spec)});
        }
        if (g_pad_script.empty()) {
            std::fprintf(stderr, "--pad-script %s has no usable lines\n", args.pad_script_path.c_str());
            return 1;
        }
        std::stable_sort(g_pad_script.begin(), g_pad_script.end(),
                         [](const PadEvent& a, const PadEvent& b) { return a.frame < b.frame; });
        g_pad_use_script = true;
        g_pad_script_game_frame = args.pad_script_game_frame;

        auto& port = saturn->SMPC.GetPeripheralPort1();
        using ReportCb = void (*)(ymir::peripheral::PeripheralReport&, void*);
        port.SetPeripheralReportCallback(ReportCb([](ymir::peripheral::PeripheralReport& report, void*) {
            if (!g_pad_active) {
                report.report.controlPad.buttons = pad_report(ymir::peripheral::Button::None);
                return;
            }
            const ymir::peripheral::Button held = buttons_at_frame(g_pad_frame_index);
            if (g_pad_script_game_frame) ++g_pad_frame_index;
            report.report.controlPad.buttons = pad_report(held);
            if (held != ymir::peripheral::Button::None) {
                g_pad_held_observed++;
            }
        }));
        port.ConnectControlPad();
        std::fprintf(stderr, "[probe] loaded %zu pad script entries from %s\n",
                     g_pad_script.size(), args.pad_script_path.c_str());
    } else if (!args.pad_button.empty()) {
        // --pad-button: hold exactly one button for a scheduled frame window,
        // released before and after — lets a test observe a single clean
        // press+release edge rather than every-button-held-forever.
        g_pad_button = button_from_name(args.pad_button);
        g_pad_press_at = args.pad_press_at;
        g_pad_release_at = args.pad_release_at;
        auto& port = saturn->SMPC.GetPeripheralPort1();
        using ReportCb = void (*)(ymir::peripheral::PeripheralReport&, void*);
        port.SetPeripheralReportCallback(ReportCb([](ymir::peripheral::PeripheralReport& report, void*) {
            if (!g_pad_active) {
                report.report.controlPad.buttons = pad_report(ymir::peripheral::Button::None);
                return;
            }
            uint32_t frame = g_pad_frame_counter++;
            bool held = frame >= g_pad_press_at && frame < g_pad_release_at;
            report.report.controlPad.buttons =
                pad_report(held ? g_pad_button : ymir::peripheral::Button::None);
            if (held) {
                g_pad_held_observed++;
            }
            if (std::getenv("PROBE_PAD_DEBUG") != nullptr) {
                std::fprintf(stderr, "pad callback: frame=%u held=%d buttons=%04X\n", frame, held,
                              static_cast<unsigned>(report.report.controlPad.buttons));
            }
        }));
        port.ConnectControlPad();
    } else if (std::getenv("PROBE_CONNECT_PAD") != nullptr) {
        auto& port = saturn->SMPC.GetPeripheralPort1();
        if (std::getenv("PROBE_HOLD_START") != nullptr) {
            using ReportCb = void (*)(ymir::peripheral::PeripheralReport&, void*);
            port.SetPeripheralReportCallback(ReportCb([](ymir::peripheral::PeripheralReport& report, void*) {
                report.report.controlPad.buttons = pad_report(ymir::peripheral::Button::Start);
            }));
        }
        port.ConnectControlPad();
    }

    if (!args.device_script_path.empty() || !args.port_device[0].empty() || !args.port_device[1].empty()) {
        if (!args.device_script_path.empty()) {
            std::ifstream script(args.device_script_path);
            if (!script) {
                std::fprintf(stderr, "failed to open --device-script: %s\n", args.device_script_path.c_str());
                return 1;
            }
            DeviceKeys state[2];
            std::string line;
            while (std::getline(script, line)) {
                const size_t hash = line.find('#');
                if (hash != std::string::npos) line = line.substr(0, hash);
                std::istringstream ls(line);
                uint32_t frame = 0;
                int port = 0;
                if (!(ls >> frame >> port) || (port != 1 && port != 2)) continue;
                std::string field;
                while (ls >> field) {
                    if (!apply_device_field(state[port - 1], field)) {
                        std::fprintf(stderr, "bad --device-script field: %s\n", field.c_str());
                        return 1;
                    }
                }
                g_device_script.push_back({frame, static_cast<uint8_t>(port - 1), state[port - 1]});
            }
            std::stable_sort(g_device_script.begin(), g_device_script.end(),
                             [](const DevicePoint& a, const DevicePoint& b) { return a.frame < b.frame; });
        }
        for (int idx = 0; idx < 2; ++idx) {
            if (args.port_device[idx].empty()) continue;
            auto& port = idx == 0 ? saturn->SMPC.GetPeripheralPort1() : saturn->SMPC.GetPeripheralPort2();
            port.SetPeripheralReportCallback(ymir::peripheral::CBPeripheralReport{
                reinterpret_cast<void*>(static_cast<uintptr_t>(idx)), device_report});
            const std::string& type = args.port_device[idx];
            if (type == "pad") port.ConnectControlPad();
            else if (type == "analog") port.ConnectAnalogPad();
            else if (type == "mouse") port.ConnectShuttleMouse();
            else if (type == "none") port.DisconnectPeripherals();
            else if (type == "test-tap") {
                /* Synthetic INTBACK bytes, not an electrical multitap model. */
                std::array<uint8_t, 43> report{};
                report[0] = 0x16u;
                for (size_t tap = 0; tap < 6; ++tap) {
                    const size_t at = 1u + tap * 7u;
                    report[at] = 0x16u;
                    report[at + 1u] = report[at + 2u] = 0xFFu;
                    report[at + 3u] = static_cast<uint8_t>(0x40u + idx * 6u + tap);
                    report[at + 4u] = 0x80u;
                    report[at + 5u] = report[at + 6u] = 0u;
                }
                port.SetSyntheticReport(report);
            }
            else {
                std::fprintf(stderr, "unknown --port-device type: %s\n", type.c_str());
                return 1;
            }
            std::fprintf(stderr, "[probe] port %d: %s\n", idx + 1, type.c_str());
        }
    }

    // Latest composited video frame (VDP1 sprites over VDP2 layers), copied
    // out of Ymir's software renderer. Copied rather than referenced because
    // the renderer reuses its buffer for the next frame as soon as the
    // callback returns.
    //
    // Ymir's callback is C-style: a function pointer plus a context pointer
    // passed as the LAST argument, so a captureless lambda works.
    struct FrameSink {
        std::vector<uint32_t> pixels;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t generation = 0;
    };
    FrameSink frame;
    saturn->VDP.SetSoftwareRenderCallback(
        {&frame, [](uint32_t* fb, uint32_t width, uint32_t height, void* ctx) {
             FrameSink* sink = static_cast<FrameSink*>(ctx);
             sink->width = width;
             sink->height = height;
             sink->pixels.assign(fb, fb + static_cast<size_t>(width) * height);
             ++sink->generation;
         }});
    std::ofstream video_output;
    std::ofstream vdp2_trace;
    std::array<uint16_t,0x90> vdp2_last{};
    if(!args.vdp2_trace_path.empty()) {
        vdp2_trace.open(args.vdp2_trace_path);
        if(!vdp2_trace) {
            std::fprintf(stderr,"cannot create VDP2 trace: %s\n",args.vdp2_trace_path.c_str());
            return 2;
        }
        vdp2_trace<<"field,offset,old,new\n";
    }
    harness::video::Observer video_observer(args.video_crop);
    uint64_t last_video_generation=0;
    if(!args.video_observations_path.empty()) {
        video_output.open(args.video_observations_path);
        if(!video_output) {
            std::fprintf(stderr,"cannot create video observations: %s\n",args.video_observations_path.c_str());return 1;
        }
        video_output<<"frame,system_cycles,width,height,callback_delta,crop_x,crop_y,crop_width,crop_height,comparable,compared_pixels,changed_pixels,rgb_fingerprint\n";
    }

    // The SCSP output from the moment the program is injected (the BIOS logo chime is not kept).
    struct AudioSink {
        bool recording = false;
        std::vector<int16_t> samples;
    };
    AudioSink audio;
    if (!args.dump_audio_path.empty()) {
        saturn->SCSP.SetSampleCallback({&audio, [](sint16 left, sint16 right, void* ctx) {
                                            AudioSink* sink = static_cast<AudioSink*>(ctx);
                                            if (!sink->recording) return;
                                            sink->samples.push_back(left);
                                            sink->samples.push_back(right);
                                        }});
    }

    bool trace_frames = std::getenv("PROBE_TRACE_FRAMES") != nullptr;
    auto& sh2p = saturn->masterSH2.GetProbe();
    // One PC sample per emulated frame. Coarse, but a program that needs many
    // emulated frames per program frame is exactly the case worth profiling,
    // and there the samples land squarely in whatever is eating the time.
    std::vector<uint32_t> pc_samples;
    std::vector<std::array<uint32_t, 2>> slave_pc_samples;
    std::vector<uint64_t> cycle_samples;
    std::vector<std::array<uint64_t, 2>> instruction_samples;
    std::vector<std::array<uint64_t, 3>> transfer_samples;
    std::vector<SkybridgeTelemetrySample> skybridge_telemetry_samples;
    uint32_t last_skybridge_telemetry_count = 0u;
    std::vector<ParallelRuntimeTelemetrySample> parallel_runtime_telemetry_samples;
    uint32_t last_parallel_runtime_telemetry_count = 0u;
    std::vector<std::array<uint32_t, 9>> boot_checkpoints;
    InstructionCounter master_instructions;
    InstructionCounter slave_instructions;
    const auto read_registers=[](ymir::sh2::SH2& cpu) {
        auto& p=cpu.GetProbe();
        std::array<uint32_t,24> r={p.PC(),p.PR(),p.SR().u32,p.GBR(),p.VBR(),
            p.MAC().H,p.MAC().L,p.GetCache().ReadCCR()};
        for(unsigned i=0;i<16;++i)r[8+i]=p.R(i);
        return r;
    };
    master_instructions.registers=[&]{return read_registers(saturn->masterSH2);};
    slave_instructions.registers=[&]{return read_registers(saturn->slaveSH2);};
    const auto peek_instructions=[](ymir::sh2::SH2& cpu,uint32_t pc) {
        std::array<uint16_t,8> words{};
        for(unsigned i=0;i<words.size();++i)words[i]=cpu.GetProbe().PeekInstruction(pc+2*i,false);
        return words;
    };
    master_instructions.peek_instructions=[&](uint32_t pc){return peek_instructions(saturn->masterSH2,pc);};
    slave_instructions.peek_instructions=[&](uint32_t pc){return peek_instructions(saturn->slaveSH2,pc);};
    for(auto* cpu:{&master_instructions,&slave_instructions}) {
        cpu->profile.enabled=!args.debug_profile.empty();
        cpu->profile.capacity=args.trace_capacity;
        cpu->snapshot_pcs=args.snapshot_pcs;
    }
    bool dma_illegal_injected = false;
    bool dma_active_at_injection = false;
    if (args.inject_dma_illegal_pc != 0u || args.inject_dma_invalid_source_pc != 0u) {
        master_instructions.instruction_hook = [&](uint32_t pc) {
            const bool invalid_source = args.inject_dma_invalid_source_pc != 0u &&
                                        pc == args.inject_dma_invalid_source_pc;
            const bool trigger_irq = args.inject_dma_illegal_pc != 0u && pc == args.inject_dma_illegal_pc;
            if (g_pad_active && !dma_illegal_injected && (invalid_source || trigger_irq) &&
                master_instructions.profile.frame >= args.inject_dma_illegal_frame) {
                dma_illegal_injected = true;
                dma_active_at_injection = saturn->SCU.GetProbe().IsDMATransferActive(0);
                if (invalid_source) saturn->SCU.GetProbe().SetDMASourceAddress(0, 0x05C70000u);
                else saturn->SCU.TriggerDMAIllegal();
            }
        };
    }
    if (!args.profile_instructions_path.empty() || args.bios_boot || !args.debug_profile.empty() ||
        args.inject_dma_illegal_pc != 0u || args.inject_dma_invalid_source_pc != 0u) {
        master_instructions.observe_boot = args.bios_boot;
        if (args.bios_boot) {
            master_instructions.app_pc=(static_cast<uint32_t>(disc_ip[0xf0])<<24u) |
                (static_cast<uint32_t>(disc_ip[0xf1])<<16u) |
                (static_cast<uint32_t>(disc_ip[0xf2])<<8u) | disc_ip[0xf3];
            uint32_t region_count = 0;
            for (size_t i=0x40; i<0x4a && disc_ip[i]!=' '; ++i) ++region_count;
            master_instructions.aip_pc = 0x06002000u + 0xe00u + region_count*32u;
            master_instructions.checkpoint = [&](uint32_t pc) {
                boot_checkpoints.push_back({pc, sh2p.SR().u32, sh2p.VBR(), sh2p.R(15),
                    saturn->mainBus.Peek<uint16_t>(0x25890008u),
                    saturn->mainBus.Peek<uint16_t>(0x25890018u),
                    saturn->mainBus.Peek<uint16_t>(0x2589001cu),
                    saturn->mainBus.Peek<uint16_t>(0x25890020u),
                    saturn->mainBus.Peek<uint16_t>(0x25890024u)});
            };
        }
        saturn->EnableDebugTracing(true);
        saturn->masterSH2.UseTracer(&master_instructions);
        saturn->slaveSH2.UseTracer(&slave_instructions);
    }
    saturn->VDP.ResetWriteCounters();
    if(args.layer_mask!=0x3Fu) {
        static const ymir::vdp::Layer layers[6]={ymir::vdp::Layer::Sprite,ymir::vdp::Layer::RBG0,ymir::vdp::Layer::NBG0_RBG1,
            ymir::vdp::Layer::NBG1_EXBG,ymir::vdp::Layer::NBG2,ymir::vdp::Layer::NBG3};
        for(unsigned n=0;n<6u;++n)saturn->VDP.SetLayerEnabled(layers[n],(args.layer_mask>>n&1u)!=0);
    }
    std::vector<ScspFrameSnapshot> scsp_trace;
    bool sampling_pc = false;
    bool measuring_program=false;
    std::vector<std::array<uint64_t,24>> debug_frames;
    uint64_t dropped_debug_frames=0;
    bool taking_screenshots = false;
    std::vector<std::array<uint32_t, 11>> boot_trace;
    auto run_frames = [&](uint32_t count, uint32_t frame_offset) {
        for (uint32_t i = 0; i < count; i++) {
            if (measuring_program && args.inject_dma_illegal_pc == 0u &&
                args.inject_dma_invalid_source_pc == 0u && i == args.inject_dma_illegal_frame) {
                dma_illegal_injected = true;
                dma_active_at_injection = saturn->SCU.GetProbe().IsDMATransferActive(0);
                saturn->SCU.TriggerDMAIllegal();
            }
            // Set before running, so the pad reports the buttons this script
            // line asks for during the frame it names rather than after it.
            if (!args.pad_script_game_frame) g_pad_frame_index = i;
            const uint64_t cycles_before = saturn->GetCurrentCycleCount();
            for(auto* cpu:{&master_instructions,&slave_instructions}) {
                cpu->profile.frame=i;
                cpu->profile.active=cpu->profile.enabled && measuring_program && i>=args.trace_from &&
                    static_cast<uint64_t>(i)-args.trace_from<args.trace_frames;
            }
            if (args.watch_length != 0u) {
                const uint32_t emulated = frame_offset + i;
                if (emulated == args.watch_from) {
                    saturn->masterSH2.SetWriteWatch(args.watch_address, args.watch_length);
                    saturn->slaveSH2.SetWriteWatch(args.watch_address, args.watch_length);
                }
                saturn->masterSH2.SetWatchFrame(emulated);
                saturn->slaveSH2.SetWatchFrame(emulated);
            }
            saturn->RunFrame();
            if(vdp2_trace.is_open()) {
                /* 0x004, 0x008 and 0x00A (TVSTAT, HCNT, VCNT) move by themselves. */
                for(uint32_t offset=0u;offset<vdp2_last.size()*2u;offset+=2u) {
                    if(offset==0x004u||offset==0x008u||offset==0x00Au)continue;
                    const uint16_t value=saturn->VDP.GetProbe().GetVDP2Regs().Read<true>(offset);
                    uint16_t& last=vdp2_last[offset/2u];
                    if(value==last)continue;
                    char line[64];
                    std::snprintf(line,sizeof line,"%u,%03X,%04X,%04X\n",(unsigned)(frame_offset+i),(unsigned)offset,(unsigned)last,(unsigned)value);
                    vdp2_trace<<line;
                    last=value;
                }
            }
            if(measuring_program && video_output.is_open()) {
                harness::video::Observation observation;
                if(!frame.pixels.empty()) {
                    try { observation=video_observer.observe(frame.pixels,frame.width,frame.height); }
                    catch(const std::invalid_argument& error) {
                        std::fprintf(stderr,"video observation: %s\n",error.what());std::exit(EXIT_FAILURE);
                    }
                }
                video_output<<i<<','<<saturn->GetCurrentCycleCount()<<','<<frame.width<<','<<frame.height<<','
                    <<frame.generation-last_video_generation<<','<<observation.crop.x<<','<<observation.crop.y<<','
                    <<observation.crop.width<<','<<observation.crop.height<<','<<observation.comparable<<','
                    <<observation.compared_pixels<<','<<observation.changed_pixels<<','
                    <<std::hex<<observation.rgb_fingerprint<<std::dec<<'\n';
                last_video_generation=frame.generation;
            }
            if(master_instructions.profile.active) {
                if(debug_frames.size()<args.trace_capacity) {
                    const auto& v=saturn->VDP.GetProbe();
                    const auto& r1=v.GetVDP1Regs();const auto& r2=v.GetVDP2Regs();
                    const auto& counts=saturn->VDP.GetFrameCounters();
                    debug_frames.push_back({i,saturn->GetCurrentCycleCount(),
                        master_instructions.profile.instructions,master_instructions.profile.cycles,
                        slave_instructions.profile.instructions,slave_instructions.profile.cycles,
                        sh2p.PC(),saturn->slaveSH2.GetProbe().PC(),
                        sh2p.GetCache().ReadCCR(),saturn->slaveSH2.GetProbe().GetCache().ReadCCR(),
                        r1.ReadPTMR(),r1.ReadFBCR(),r1.ReadEDSR(),r2.ReadTVMD(),r2.ReadBGON(),
                        v.GetResolution().width,v.GetResolution().height,
                        counts.begins,counts.ends,counts.swaps,counts.visibleCompletedDraws,
                        counts.lastBeginCycle,counts.lastEndCycle,counts.lastSwapCycle});
                } else ++dropped_debug_frames;
            }
            if (args.skybridge_telemetry_address != 0u) {
                const uint32_t address = args.skybridge_telemetry_address & 0x0FFF'FFFFu;
                if (address < 0x0600'0000u || address >= 0x0610'0000u) {
                    std::fprintf(stderr,
                        "Skybridge telemetry address is outside High WRAM: %08X\n",
                        args.skybridge_telemetry_address);
                    std::exit(EXIT_FAILURE);
                }
                const size_t base = static_cast<size_t>(address - 0x0600'0000u);
                const auto& wram = saturn->mem.WRAMHigh;
                auto read_wram_be32 = [&](size_t offset) -> uint32_t {
                    const uint8_t* p = wram.data() + offset;
                    return (static_cast<uint32_t>(p[0]) << 24u) |
                           (static_cast<uint32_t>(p[1]) << 16u) |
                           (static_cast<uint32_t>(p[2]) << 8u) |
                           static_cast<uint32_t>(p[3]);
                };
                if (base + kSkybridgeTelemetryHeaderBytes <= wram.size() &&
                    read_wram_be32(base) == kSkybridgeTelemetryMagic) {
                    const uint32_t version = read_wram_be32(base + 4u);
                    const uint32_t words = read_wram_be32(base + 8u);
                    const uint32_t capacity = read_wram_be32(base + 12u);
                    const uint32_t count_now = read_wram_be32(base + 16u);
                    if (version != kSkybridgeTelemetryVersion ||
                        words != kSkybridgeTelemetryWords || capacity == 0u ||
                        base + kSkybridgeTelemetryHeaderBytes +
                            static_cast<size_t>(capacity) * words * 4u > wram.size()) {
                        std::fprintf(stderr,
                            "Unsupported Skybridge telemetry header (v%u, %u words, cap %u)\n",
                            version, words, capacity);
                        std::exit(EXIT_FAILURE);
                    }
                    const uint32_t first = count_now > capacity &&
                        count_now - last_skybridge_telemetry_count > capacity
                            ? count_now - capacity
                            : last_skybridge_telemetry_count;
                    for (uint32_t serial = first; serial < count_now; ++serial) {
                        const uint32_t slot = serial % capacity;
                        const size_t record_base = base + kSkybridgeTelemetryHeaderBytes +
                            static_cast<size_t>(slot) * words * 4u;
                        SkybridgeTelemetrySample sample{};
                        sample.emulated_frame = frame_offset + i;
                        for (uint32_t word = 0u; word < words; ++word)
                            sample.words[word] = read_wram_be32(record_base + word * 4u);
                        skybridge_telemetry_samples.push_back(sample);
                    }
                    last_skybridge_telemetry_count = count_now;
                }
            }
            if (args.parallel_runtime_telemetry_address != 0u) {
                const uint32_t address = args.parallel_runtime_telemetry_address & 0x0FFF'FFFFu;
                if (address < 0x0600'0000u || address >= 0x0610'0000u) {
                    std::fprintf(stderr,
                        "Parallel runtime telemetry address is outside High WRAM: %08X\n",
                        args.parallel_runtime_telemetry_address);
                    std::exit(EXIT_FAILURE);
                }
                const size_t base = static_cast<size_t>(address - 0x0600'0000u);
                const auto& wram = saturn->mem.WRAMHigh;
                auto read_wram_be32 = [&](size_t offset) -> uint32_t {
                    const uint8_t* p = wram.data() + offset;
                    return (static_cast<uint32_t>(p[0]) << 24u) |
                           (static_cast<uint32_t>(p[1]) << 16u) |
                           (static_cast<uint32_t>(p[2]) << 8u) |
                           static_cast<uint32_t>(p[3]);
                };
                if (base + kParallelRuntimeTelemetryHeaderBytes <= wram.size() &&
                    read_wram_be32(base) == kParallelRuntimeTelemetryMagic) {
                    const uint32_t version = read_wram_be32(base + 4u);
                    const uint32_t words = read_wram_be32(base + 8u);
                    const uint32_t capacity = read_wram_be32(base + 12u);
                    const uint32_t count_now = read_wram_be32(base + 16u);
                    if (version != kParallelRuntimeTelemetryVersion ||
                        words != kParallelRuntimeTelemetryWords || capacity == 0u ||
                        base + kParallelRuntimeTelemetryHeaderBytes +
                            static_cast<size_t>(capacity) * words * 4u > wram.size()) {
                        std::fprintf(stderr,
                            "Unsupported parallel runtime telemetry header (v%u, %u words, cap %u, base 0x%zX, WRAM %zu bytes)\n",
                            version, words, capacity, base, wram.size());
                        std::exit(EXIT_FAILURE);
                    }
                    const uint32_t first = count_now > capacity &&
                        count_now - last_parallel_runtime_telemetry_count > capacity
                            ? count_now - capacity
                            : last_parallel_runtime_telemetry_count;
                    for (uint32_t serial = first; serial < count_now; ++serial) {
                        const uint32_t slot = serial % capacity;
                        const size_t record_base = base + kParallelRuntimeTelemetryHeaderBytes +
                            static_cast<size_t>(slot) * words * 4u;
                        ParallelRuntimeTelemetrySample sample{};
                        sample.emulated_frame = frame_offset + i;
                        for (uint32_t word = 0u; word < words; ++word)
                            sample.words[word] = read_wram_be32(record_base + word * 4u);
                        parallel_runtime_telemetry_samples.push_back(sample);
                    }
                    last_parallel_runtime_telemetry_count = count_now;
                }
            }
            if (!args.profile_cycles_path.empty()) {
                cycle_samples.push_back(saturn->GetCurrentCycleCount() - cycles_before);
            }
            if (!args.profile_instructions_path.empty()) {
                instruction_samples.push_back({master_instructions.count, slave_instructions.count});
            }
            if (!args.profile_transfers_path.empty()) {
                const auto& writes = saturn->VDP.GetWriteCounters();
                transfer_samples.push_back({writes.vdp1VRAMWords, writes.vdp2VRAMWords, writes.vdp2CRAMWords});
                saturn->VDP.ResetWriteCounters();
            }
            if (args.scsp_trace && g_pad_active) {
                scsp_trace.push_back(capture_scsp_stream_snapshot(*saturn, i));
            }
            if (args.bios_boot) {
                boot_trace.push_back({frame_offset+i, sh2p.PC(), sh2p.SR().u32,
                    sh2p.VBR(), sh2p.R(15), saturn->mainBus.Peek<uint16_t>(0x25890008u),
                    saturn->mainBus.Peek<uint16_t>(0x25890018u),
                    saturn->mainBus.Peek<uint16_t>(0x2589001cu),
                    saturn->mainBus.Peek<uint16_t>(0x25890020u),
                    saturn->mainBus.Peek<uint16_t>(0x25890024u),
                    args.boot_marker && saturn->mainBus.Peek<uint32_t>(args.boot_marker) == 0x4c534254u
                        ? saturn->mainBus.Peek<uint32_t>(args.boot_marker+12u) : 0u});
            }
            if (sampling_pc) {
                pc_samples.push_back(sh2p.PC());
            }
            if (!args.profile_slave_pc_path.empty()) {
                auto& slave = saturn->slaveSH2.GetProbe();
                slave_pc_samples.push_back({slave.PC(), slave.PR()});
            }
            if (taking_screenshots) {
                const auto write_shot = [&](const std::string& path) {
                    if (frame.pixels.empty()) {
                        std::fprintf(stderr,
                                     "[probe] frame %u: no composited frame yet, skipping %s\n",
                                     i, path.c_str());
                    } else if (harness::png::write_rgb(path, frame.pixels.data(), frame.width, frame.height)) {
                        // audio: stereo samples of --dump-audio so far, to place the shot on the sound's timeline.
                        std::fprintf(stderr, "[probe] frame %u -> %s (%ux%u) audio %zu\n", i,
                                     path.c_str(), frame.width, frame.height, audio.samples.size() / 2u);
                    } else {
                        std::fprintf(stderr, "[probe] frame %u: failed to write %s\n", i, path.c_str());
                    }
                };
                for (const auto& shot : args.screenshots) {
                    if (shot.first == i) {
                        write_shot(shot.second);
                    }
                }
                for (auto& shot : args.screenshots_when) {
                    if (shot.reached < 0) {
                        uint32_t word = 0;
                        for (uint32_t k = 0; k < 4u; k++) {
                            word = (word << 8) | saturn->mainBus.Peek<uint8_t>(shot.address + k);
                        }
                        if (word >= shot.value) {
                            shot.reached = i;
                        }
                    }
                    if (shot.reached >= 0 && static_cast<uint64_t>(shot.reached) + shot.delay == i) {
                        write_shot(shot.path);
                    }
                }
            }
            if (!trace_frames) continue;
            uint32_t gbr = sh2p.GBR();
            uint32_t masked = (gbr + 576u) & 0x0FFF'FFFFu;
            uint32_t val = 0xDEADBEEFu;
            if (masked >= 0x0600'0000u && masked < 0x0610'0000u) {
                uint32_t off = masked - 0x0600'0000u;
                const uint8_t* p = saturn->mem.WRAMHigh.data() + off;
                val = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                      (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
            } else if (masked >= 0x0020'0000u && masked < 0x0030'0000u) {
                uint32_t off = masked - 0x0020'0000u;
                const uint8_t* p = saturn->mem.WRAMLow.data() + off;
                val = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                      (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
            }
            uint8_t flag = saturn->mem.WRAMHigh[0x004da68u];
            uint8_t evcode = saturn->mem.WRAMHigh[0x00b3064u];
            uint8_t substate = saturn->mem.WRAMHigh[0x00b3065u];
            int16_t timeout_ctr = static_cast<int16_t>((saturn->mem.WRAMHigh[0x004da8cu] << 8) |
                                                         saturn->mem.WRAMHigh[0x004da8du]);
            std::fprintf(stderr,
                         "frame %4u: PC=%08X GBR=%08X [GBR+576]=%08X flag@604da68=%02X ev@60b3064=%02X sub@60b3065=%02X "
                         "ctr@604da8c=%d\n",
                         frame_offset + i, sh2p.PC(), gbr, val, flag, evcode, substate, timeout_ctr);
        }
    };

    // -- Phase 1: let the BIOS run alone for --boot-frames frames, so SMPC/
    // SCU/VDP2 hardware init completes. See harness/README.md: Ymir's CD
    // block does not currently complete a real BIOS disc boot for these
    // images (it stalls in the BIOS's CD driver after disc authentication),
    // so this harness does not depend on the BIOS ever finishing that.
    if (!args.bios_boot) run_frames(args.boot_frames, 0);

    // The real Saturn BIOS transfers the Slave entry point through its
    // slave-start protocol. Ymir's SSHON model resets the Slave from the
    // generic SH-2 reset vector instead, so the dual-SH2 run supplies that
    // vector in the emulated IPL after BIOS-only execution. This is a
    // harness-only compatibility handoff; it does not change the guest ROM
    // or the hardware path exercised by the application.
    if (args.slave_reset_entry != 0) {
        auto write_ipl_be32 = [&](size_t offset, uint32_t value) {
            saturn->mem.IPL[offset + 0] = static_cast<uint8_t>(value >> 24);
            saturn->mem.IPL[offset + 1] = static_cast<uint8_t>(value >> 16);
            saturn->mem.IPL[offset + 2] = static_cast<uint8_t>(value >> 8);
            saturn->mem.IPL[offset + 3] = static_cast<uint8_t>(value);
        };
        write_ipl_be32(0x00, args.slave_reset_entry);
        write_ipl_be32(0x04, 0x06001000u);
        std::fprintf(stderr, "[probe] Ymir Slave reset-vector handoff: PC=%08X SP=06001000\n",
                     args.slave_reset_entry);
    }

    // -- Phase 2: inject the built program directly into work RAM and jump
    // to it -- what the BIOS would have done had its CD read completed.
    // src/core/startup/crt0.s's _start is self-sufficient (masks IRQs, sets its own
    // stack, zeroes BSS, calls _main) and never touches VBR, so nothing more
    // than "resident at the load address with PC pointing there" is needed.
    std::vector<uint8_t> bin = read_file(args.bin_path);
    if (bin.empty() && !args.bios_boot) {
        std::fprintf(stderr, "failed to read --bin file (or it's empty): %s\n", args.bin_path.c_str());
        return 1;
    }

    // Read the load address out of the built .iso's IP.BIN header (the boot
    // sector mkisofs -G embeds at LBA 0 -- see tools/gen_ip_bin.py) rather
    // than hardcoding 0x06004000, so this stays in sync with the Makefile's
    // APP_LOAD_ADDR_HEX if that ever changes.
    std::vector<uint8_t> iso_header(disc_ip.begin(),disc_ip.begin()+0x100);
    uint32_t load_addr = read_be32(iso_header, 0xF0);
    uint32_t header_size = read_be32(iso_header, 0xF4);
    if (!args.bios_boot && (load_addr == 0 || header_size != bin.size())) {
        std::fprintf(stderr,
                     "warning: IP.BIN header size (0x%X) does not match --bin file size (0x%zX) -- "
                     "--iso and --bin may not be from the same build\n",
                     header_size, bin.size());
    }

    // The BIOS would normally have copied 0.BIN here off the CD and jumped
    // to it; do exactly that ourselves. Goes through MemWriteByte (not a raw
    // memcpy into mem.WRAMHigh) so the SH2 instruction cache stays coherent
    // with what we just wrote.
    if (!args.bios_boot) {
    if (args.fill_wram_low) {
        // NOLOAD storage is not guaranteed to start at zero on hardware.
        // Change it after BIOS setup and before any application instruction;
        // never edit a running game's authoritative state.
        for (uint32_t i=0;i<0x100000u;++i)
            sh2p.MemWriteByte(0x00200000u+i,args.wram_low_fill,/*bypassCache=*/false);
    }
    for (size_t i = 0; i < bin.size(); i++) {
        sh2p.MemWriteByte(static_cast<uint32_t>(load_addr + i), bin[i], /*bypassCache=*/false);
    }
    sh2p.R(15) = 0x060FFFFCu; // stack top -- matches .Lstack_top in src/core/startup/crt0.s
    sh2p.PR() = load_addr;    // if _main ever returns, land in crt0's hang loop
    sh2p.PC() = load_addr;    // _start
    sh2p.RefillPipeline();    // PC was changed behind the interpreter's back
    }

    // -- Phase 3: run the injected program for --frames frames.
    g_pad_active = true;
    sampling_pc = !args.profile_pc_path.empty();
    taking_screenshots = !args.screenshots.empty() || !args.screenshots_when.empty();
    audio.recording = true;
    measuring_program=true;
    last_video_generation=frame.generation;
    run_frames(args.frames, args.bios_boot ? 0u : args.boot_frames);
    if(video_output.is_open()) {
        video_output.close();
        if(video_output.fail()) {
            std::fprintf(stderr,"failed to finish video observations\n");return 1;
        }
    }
    audio.recording = false;
    master_instructions.profile.active=slave_instructions.profile.active=false;

    const uint32_t pc_after_run = sh2p.PC();
    const ScspFrameSnapshot scsp_final =
        capture_scsp_stream_snapshot(*saturn, args.frames == 0u ? 0u : args.frames - 1u);

    if (args.print_sh2_state) {
        std::fprintf(stderr, "master SH2: PC=%08X PR=%08X SR=%08X GBR=%08X VBR=%08X\n", sh2p.PC(), sh2p.PR(),
                     static_cast<uint32_t>(sh2p.SR().u32), sh2p.GBR(), sh2p.VBR());
        for (int r = 0; r < 16; r++) {
            std::fprintf(stderr, "  R%-2d = %08X\n", r, sh2p.R(static_cast<uint8_t>(r)));
        }
        auto& slave = saturn->slaveSH2.GetProbe();
        std::fprintf(stderr, "slave SH2: PC=%08X PR=%08X SR=%08X GBR=%08X VBR=%08X\n", slave.PC(), slave.PR(),
                     static_cast<uint32_t>(slave.SR().u32), slave.GBR(), slave.VBR());
        for (int r = 0; r < 16; r++) {
            std::fprintf(stderr, "  R%-2d = %08X\n", r, slave.R(static_cast<uint8_t>(r)));
        }

        // Dump the 32-bit word at [GBR+576] directly from whichever WRAM
        // region GBR points into -- this is the value 0x60402e4's busy-loop
        // is spinning on, waiting for it to change (presumably incremented
        // by an interrupt handler).
        uint32_t gbr_target = sh2p.GBR() + 576u;
        const uint8_t* base = nullptr;
        uint32_t base_addr = 0;
        size_t region_size = 0;
        uint32_t masked = gbr_target & 0x0FFF'FFFFu;
        if (masked >= 0x0020'0000u && masked < 0x0030'0000u) {
            base = saturn->mem.WRAMLow.data();
            base_addr = 0x0020'0000u;
            region_size = saturn->mem.WRAMLow.size();
        } else if (masked >= 0x0600'0000u && masked < 0x0610'0000u) {
            base = saturn->mem.WRAMHigh.data();
            base_addr = 0x0600'0000u;
            region_size = saturn->mem.WRAMHigh.size();
        }
        if (base != nullptr) {
            uint32_t off = masked - base_addr;
            if (off + 4 <= region_size) {
                uint32_t value = (static_cast<uint32_t>(base[off]) << 24) | (static_cast<uint32_t>(base[off + 1]) << 16) |
                                  (static_cast<uint32_t>(base[off + 2]) << 8) | static_cast<uint32_t>(base[off + 3]);
                std::fprintf(stderr, "[GBR+576] = %08X (addr %08X)\n", value, gbr_target);
            }
        } else {
            std::fprintf(stderr, "[GBR+576] addr %08X not in WRAMLow/WRAMHigh\n", gbr_target);
        }

        auto& scup = saturn->SCU.GetProbe();
        auto& imask = scup.GetInterruptMask();
        auto& istat = scup.GetInterruptStatus();
        std::fprintf(stderr, "SCU IMASK=%08X (VBlankIN masked=%d) ISTAT=%08X (VBlankIN pending=%d)\n",
                     static_cast<uint32_t>(imask.u32), imask.VDP2_VBlankIN, static_cast<uint32_t>(istat.u32),
                     istat.VDP2_VBlankIN);
    }

    if (!args.profile_pc_path.empty()) {
        std::ofstream pc_out(args.profile_pc_path);
        if (!pc_out) {
            std::fprintf(stderr, "failed to open --profile-pc output: %s\n", args.profile_pc_path.c_str());
        } else {
            for (uint32_t pc : pc_samples) {
                pc_out << std::hex << pc << "\n";
            }
            std::fprintf(stderr, "[probe] wrote %zu PC samples to %s\n",
                         pc_samples.size(), args.profile_pc_path.c_str());
        }
    }

    if (!args.profile_slave_pc_path.empty()) {
        std::ofstream out(args.profile_slave_pc_path);
        if (!out) {
            std::fprintf(stderr, "failed to open --profile-slave-pc output: %s\n", args.profile_slave_pc_path.c_str());
        } else {
            for (const auto& s : slave_pc_samples) out << std::hex << s[0] << ' ' << s[1] << "\n";
            std::fprintf(stderr, "[probe] wrote %zu slave PC/PR samples to %s\n", slave_pc_samples.size(),
                         args.profile_slave_pc_path.c_str());
        }
    }

    if (!args.profile_cycles_path.empty()) {
        std::ofstream cycles_out(args.profile_cycles_path);
        if (!cycles_out) {
            std::fprintf(stderr, "failed to open --profile-cycles output: %s\n", args.profile_cycles_path.c_str());
        } else {
            cycles_out << "frame,master_sh2_cycles\n";
            for (size_t i = 0; i < cycle_samples.size(); ++i) {
                cycles_out << i << ',' << cycle_samples[i] << "\n";
            }
            std::fprintf(stderr, "[probe] wrote %zu cycle samples to %s\n",
                         cycle_samples.size(), args.profile_cycles_path.c_str());
        }
    }

    if (!args.profile_instructions_path.empty()) {
        std::ofstream instructions_out(args.profile_instructions_path);
        if (!instructions_out) {
            std::fprintf(stderr, "failed to open --profile-instructions output: %s\n",
                         args.profile_instructions_path.c_str());
        } else {
            instructions_out << "frame,master_sh2_instructions,slave_sh2_instructions\n";
            uint64_t prev_master = 0;
            uint64_t prev_slave = 0;
            for (size_t i = 0; i < instruction_samples.size(); ++i) {
                const uint64_t master = instruction_samples[i][0];
                const uint64_t slave = instruction_samples[i][1];
                instructions_out << i << ',' << (master - prev_master) << ',' << (slave - prev_slave) << "\n";
                prev_master = master;
                prev_slave = slave;
            }
            std::fprintf(stderr, "[probe] wrote %zu instruction samples to %s\n",
                         instruction_samples.size(), args.profile_instructions_path.c_str());
        }
    }

    if (!args.profile_transfers_path.empty()) {
        std::ofstream transfers_out(args.profile_transfers_path);
        if (!transfers_out) {
            std::fprintf(stderr, "failed to open --profile-transfers output: %s\n",
                         args.profile_transfers_path.c_str());
        } else {
            transfers_out << "frame,vdp1_vram_words,vdp2_vram_words,vdp2_cram_words\n";
            for (size_t i = 0; i < transfer_samples.size(); ++i) {
                transfers_out << i << ',' << transfer_samples[i][0] << ','
                              << transfer_samples[i][1] << ',' << transfer_samples[i][2] << "\n";
            }
            std::fprintf(stderr, "[probe] wrote %zu transfer samples to %s\n",
                         transfer_samples.size(), args.profile_transfers_path.c_str());
        }
    }

    if (!args.skybridge_telemetry_csv_path.empty()) {
        std::ofstream telemetry_out(args.skybridge_telemetry_csv_path);
        if (!telemetry_out) {
            std::fprintf(stderr, "failed to open Skybridge telemetry CSV: %s\n",
                         args.skybridge_telemetry_csv_path.c_str());
            return 1;
        }
        telemetry_out << "emulated_frame";
        for (const char* name : kSkybridgeTelemetryNames)
            telemetry_out << ',' << name;
        telemetry_out << '\n';
        for (const auto& sample : skybridge_telemetry_samples) {
            telemetry_out << sample.emulated_frame;
            for (uint32_t word : sample.words) telemetry_out << ',' << word;
            telemetry_out << '\n';
        }
        std::fprintf(stderr, "[probe] wrote %zu Skybridge telemetry rows to %s\n",
                     skybridge_telemetry_samples.size(),
                     args.skybridge_telemetry_csv_path.c_str());
    }

    if (!args.parallel_runtime_telemetry_csv_path.empty()) {
        if (parallel_runtime_telemetry_samples.empty()) {
            std::fprintf(stderr,
                "parallel_runtime telemetry header/records were not observed at 0x%08X; "
                "check that the validation build reached its frame loop\n",
                args.parallel_runtime_telemetry_address);
            return 1;
        }
        std::ofstream telemetry_out(args.parallel_runtime_telemetry_csv_path);
        if (!telemetry_out) {
            std::fprintf(stderr, "failed to open parallel runtime telemetry CSV: %s\n",
                         args.parallel_runtime_telemetry_csv_path.c_str());
            return 1;
        }
        telemetry_out << "emulated_frame";
        for (const char* name : kParallelRuntimeTelemetryNames)
            telemetry_out << ',' << name;
        telemetry_out << '\n';
        for (const auto& sample : parallel_runtime_telemetry_samples) {
            telemetry_out << sample.emulated_frame;
            for (uint32_t word : sample.words) telemetry_out << ',' << word;
            telemetry_out << '\n';
        }
        std::fprintf(stderr, "[probe] wrote %zu parallel runtime telemetry rows to %s\n",
                     parallel_runtime_telemetry_samples.size(),
                     args.parallel_runtime_telemetry_csv_path.c_str());
    }

    // Whole VDP1 display framebuffer, so a run can be checked by looking at
    // the picture rather than only at registers: the --fb-sample window of
    // first-N-bytes cannot tell "drew the maze" from "drew nothing".
    if (!args.dump_fb_path.empty()) {
        auto fb = saturn->VDP.VDP1GetDisplayFramebuffer();
        std::ofstream fb_out(args.dump_fb_path, std::ios::binary);
        if (!fb_out) {
            std::fprintf(stderr, "failed to open --dump-fb output: %s\n", args.dump_fb_path.c_str());
        } else {
            fb_out.write(reinterpret_cast<const char*>(fb.data()),
                         static_cast<std::streamsize>(fb.size()));
            std::fprintf(stderr, "[probe] wrote %zu framebuffer bytes to %s\n",
                         fb.size(), args.dump_fb_path.c_str());
        }
    }

    if (!args.dump_wram_high_path.empty()) {
        std::ofstream wram_out(args.dump_wram_high_path, std::ios::binary);
        if (!wram_out) {
            std::fprintf(stderr, "failed to open --dump-wram-high output: %s\n", args.dump_wram_high_path.c_str());
        } else {
            wram_out.write(reinterpret_cast<const char*>(saturn->mem.WRAMHigh.data()),
                            static_cast<std::streamsize>(saturn->mem.WRAMHigh.size()));
            std::fprintf(stderr, "wrote %zu bytes of High WRAM to %s\n", saturn->mem.WRAMHigh.size(),
                         args.dump_wram_high_path.c_str());
        }
    }

    {
        // A misaligned word/long access is a CPU address error on the SH-2; Ymir aligns it down and
        // goes on, so code that would crash on hardware runs here with shifted data.
        const auto& master_mis = saturn->masterSH2.GetMisalignedLog();
        const auto& slave_mis = saturn->slaveSH2.GetMisalignedLog();
        std::fprintf(stderr, "misaligned data accesses: master %llu, slave %llu\n",
                     static_cast<unsigned long long>(master_mis.count),
                     static_cast<unsigned long long>(slave_mis.count));
        if (!args.misaligned_report_path.empty()) {
            std::ofstream mis_out(args.misaligned_report_path);
            if (!mis_out) {
                std::fprintf(stderr, "failed to open --misaligned-report output: %s\n",
                             args.misaligned_report_path.c_str());
            } else {
                char line[96];
                mis_out << "# cpu pc address bits access (first access per PC; totals: master "
                        << master_mis.count << ", slave " << slave_mis.count << ")\n";
                using Log = std::remove_reference_t<decltype(master_mis)>;
                const std::pair<const char*, Log*> cpus[] = {{"master", &master_mis}, {"slave", &slave_mis}};
                for (const auto& [name, log] : cpus) {
                    for (uint32_t i = 0; i < log->stored; ++i) {
                        const auto& a = log->first[i];
                        std::snprintf(line, sizeof(line), "%s 0x%08X 0x%08X %u %s\n", name, a.pc, a.address,
                                      a.size * 8u, a.write ? "write" : "read");
                        mis_out << line;
                    }
                }
            }
        }
    }

    if (args.watch_length != 0u) {
        const std::pair<const char*, const ymir::sh2::SH2::WriteWatchLog*> cpus[] = {
            {"master", &saturn->masterSH2.GetWriteWatchLog()}, {"slave", &saturn->slaveSH2.GetWriteWatchLog()}};
        for (const auto& [name, log] : cpus) {
            std::fprintf(stderr, "watch-write %s: %llu writes into %08X+%X from frame %u\n", name,
                         static_cast<unsigned long long>(log->count), args.watch_address, args.watch_length,
                         args.watch_from);
            for (uint32_t k = 0; k < log->stored; ++k) {
                const auto& h = log->first[k];
                std::fprintf(stderr, "  frame %u pc %08X addr %08X %u-bit value %0*X\n", h.frame, h.pc, h.address,
                             h.size * 8u, h.size * 2, h.value);
            }
        }
    }

    for (const auto& dump : args.mem_dumps) {
        // Side-effect-free bus reads (the debugger path), so any mapped range works.
        std::vector<char> bytes(dump.bytes);
        for (uint32_t i = 0; i < dump.bytes; ++i) {
            bytes[i] = static_cast<char>(saturn->mainBus.Peek<uint8_t>(dump.address + i));
        }
        std::ofstream mem_out(dump.path, std::ios::binary);
        if (!mem_out) {
            std::fprintf(stderr, "failed to open --dump-mem output: %s\n", dump.path.c_str());
        } else {
            mem_out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            std::fprintf(stderr, "wrote %u bytes from 0x%08X to %s\n", dump.bytes, dump.address, dump.path.c_str());
        }
    }

    if (!args.dump_audio_path.empty()) {
        std::ofstream audio_out(args.dump_audio_path, std::ios::binary);
        if (!audio_out) {
            std::fprintf(stderr, "failed to open --dump-audio output: %s\n", args.dump_audio_path.c_str());
        } else {
            audio_out.write(reinterpret_cast<const char*>(audio.samples.data()),
                            static_cast<std::streamsize>(audio.samples.size() * sizeof(int16_t)));
            std::fprintf(stderr, "wrote %zu stereo samples to %s\n", audio.samples.size() / 2,
                         args.dump_audio_path.c_str());
        }
    }

    if (!args.dump_sound_ram_path.empty()) {
        std::ostringstream sound_ram_stream;
        saturn->SCSP.DumpWRAM(sound_ram_stream);
        const std::string sound_ram_bytes = sound_ram_stream.str();
        std::ofstream sound_out(args.dump_sound_ram_path, std::ios::binary);
        if (!sound_out) {
            std::fprintf(stderr, "failed to open --dump-sound-ram output: %s\n", args.dump_sound_ram_path.c_str());
        } else {
            sound_out.write(sound_ram_bytes.data(), static_cast<std::streamsize>(sound_ram_bytes.size()));
            std::fprintf(stderr, "wrote %zu bytes of Sound RAM to %s\n", sound_ram_bytes.size(),
                         args.dump_sound_ram_path.c_str());
        }
    }

    auto& probe = saturn->VDP.GetProbe();
    const auto& vdp1_regs = probe.GetVDP1Regs();
    const auto& vdp2_regs = probe.GetVDP2Regs();

    std::ostringstream vram2_dump_stream;
    saturn->VDP.DumpVDP2VRAM(vram2_dump_stream);
    std::string vram2_dump = vram2_dump_stream.str();
    std::vector<char> vram2_bytes(vram2_dump.begin(), vram2_dump.end());

    std::ofstream out(args.out_path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "failed to open output file: %s\n", args.out_path.c_str());
        return 1;
    }

    JsonWriter j(out);
    j.begin_object();

    j.key("division_timing_model"); j.value(std::string("immediate-result-no-busy-wait"));
    j.key("frames_run"); j.value(static_cast<uint64_t>(args.frames));
    if(!args.video_observations_path.empty()) {
        j.key("video_observations");j.begin_object();
        j.key("version");j.value(uint64_t{1});
        j.key("path");j.value(args.video_observations_path);
        j.key("equality");j.value(std::string("exact-rgb-pixels-alpha-excluded"));
        j.key("fingerprint");j.value(std::string("fnv1a64-rgb-low-byte-red"));
        j.end_object();
    }
    j.key("iso_path"); j.value(args.iso_path);

    j.key("ram_cartridge");
    j.begin_object();
    j.key("type"); j.value(args.ram_cart);
    j.key("capacity_bytes"); j.value(static_cast<uint64_t>(
        ram_cart_4m != nullptr ? 4u * 1024u * 1024u :
        ram_cart_1m != nullptr ? 1024u * 1024u : 0u));
    bool edge_verified = false;
    if (ram_cart_4m != nullptr || ram_cart_1m != nullptr) {
        const size_t bank_size = ram_cart_4m != nullptr ? 2u * 1024u * 1024u : 512u * 1024u;
        std::vector<uint8_t> bytes(bank_size * 2u);
        if (ram_cart_4m != nullptr) {
            ram_cart_4m->DumpRAM(std::span<uint8_t, 4u * 1024u * 1024u>(bytes.data(), bytes.size()));
        } else {
            ram_cart_1m->DumpRAM(std::span<uint8_t, 1024u * 1024u>(bytes.data(), bytes.size()));
        }
        constexpr uint8_t expected[8] = {0x19, 0x28, 0x37, 0x46, 0x55, 0x64, 0x73, 0x82};
        edge_verified = true;
        for (size_t i = 0u; i < 8u; ++i) {
            if (bytes[bank_size - 4u + i] != expected[i]) edge_verified = false;
        }
    }
    j.key("bank_edge_verified"); j.value(edge_verified);
    j.end_object();

    j.key("backup_memory");
    j.begin_object();
    j.key("enabled"); j.value(!args.backup_ram_path.empty());
    if (!args.backup_ram_path.empty()) {
        // Whole-image hash so a test can show cartridge-only work left the
        // internal memory byte-identical.
        auto& internal_image = saturn->mem.GetInternalBackupRAM();
        const auto internal_bytes = internal_image.ReadAll();
        j.key("raw_hash"); j.value(fnv1a64(internal_bytes.data(), internal_bytes.size()));
    }
    j.key("path"); j.value(args.backup_ram_path);
    if (!args.backup_ram_path.empty()) {
        auto& backup = saturn->mem.GetInternalBackupRAM();
        j.key("header_valid"); j.value(backup.IsHeaderValid());
        j.key("size"); j.value(static_cast<uint64_t>(backup.Size()));
        j.key("block_size"); j.value(static_cast<uint64_t>(backup.GetBlockSize()));
        j.key("total_blocks"); j.value(static_cast<uint64_t>(backup.GetTotalBlocks()));
        j.key("used_blocks"); j.value(static_cast<uint64_t>(backup.GetUsedBlocks()));
        j.key("files");
        j.begin_array();
        for (const auto& info : backup.List()) {
            j.begin_object();
            j.key("filename"); j.value(info.header.filename);
            j.key("comment"); j.value(info.header.comment);
            j.key("language"); j.value(static_cast<uint64_t>(info.header.language));
            j.key("date"); j.value(static_cast<uint64_t>(info.header.date));
            j.key("size"); j.value(static_cast<uint64_t>(info.size));
            j.key("raw_blocks"); j.value(static_cast<uint64_t>(info.numRawBlocks));
            j.key("blocks"); j.value(static_cast<uint64_t>(info.numBlocks));

            const auto exported = backup.Export(info.header.filename);
            j.key("data_size");
            j.value(static_cast<uint64_t>(exported ? exported->data.size() : 0u));
            j.key("data_hash");
            j.value(exported
                ? fnv1a64(exported->data.data(), exported->data.size())
                : static_cast<uint64_t>(0u));
            j.key("data_prefix");
            j.begin_array();
            if (exported) {
                const size_t prefix = std::min<size_t>(64u, exported->data.size());
                for (size_t i = 0; i < prefix; ++i) {
                    j.value(static_cast<uint64_t>(exported->data[i]));
                }
            }
            j.end_array();
            j.end_object();
        }
        j.end_array();
    } else {
        j.key("files");
        j.begin_array();
        j.end_array();
    }
    j.end_object();

    // External cartridge image is a separate, copy-on-write medium. Never
    // mistake internal backup_memory state for a cartridge operation.
    j.key("backup_cartridge");
    j.begin_object();
    j.key("enabled"); j.value(backup_cart != nullptr);
    j.key("path"); j.value(args.backup_cart_fixture.empty() ? args.backup_cart_path : args.backup_cart_fixture);
    if (backup_cart != nullptr) {
        auto& image = backup_cart->GetBackupMemory();
        const auto bytes_after = image.ReadAll();
        const uint64_t after_hash = fnv1a64(bytes_after.data(), bytes_after.size());
        j.key("copy_on_write"); j.value(args.backup_cart_fixture.empty());
        j.key("header_valid"); j.value(image.IsHeaderValid());
        j.key("size"); j.value(static_cast<uint64_t>(image.Size()));
        j.key("block_size"); j.value(static_cast<uint64_t>(image.GetBlockSize()));
        j.key("total_blocks"); j.value(static_cast<uint64_t>(image.GetTotalBlocks()));
        j.key("used_blocks"); j.value(static_cast<uint64_t>(image.GetUsedBlocks()));
        j.key("raw_hash_before"); j.value(backup_cart_before_hash);
        j.key("raw_hash_after"); j.value(after_hash);
        j.key("guest_changed_cart_memory"); j.value(backup_cart_before_hash != after_hash);
        j.key("files");
        j.begin_array();
        for (const auto& info : image.List()) {
            j.begin_object();
            j.key("filename"); j.value(info.header.filename);
            j.key("comment"); j.value(info.header.comment);
            j.key("data_size"); j.value(static_cast<uint64_t>(info.size));
            const auto exported = image.Export(info.header.filename);
            j.key("data_hash");
            j.value(exported
                ? fnv1a64(exported->data.data(), exported->data.size())
                : static_cast<uint64_t>(0u));
            j.key("data_prefix");
            j.begin_array();
            if (exported) {
                const size_t prefix = std::min<size_t>(64u, exported->data.size());
                for (size_t i = 0; i < prefix; ++i) {
                    j.value(static_cast<uint64_t>(exported->data[i]));
                }
            }
            j.end_array();
            j.end_object();
        }
        j.end_array();
    } else {
        j.key("files"); j.begin_array(); j.end_array();
    }
    j.end_object();

    // "boot" records what direct-injection did (harness/README.md): the BIOS
    // never finishes loading our disc under Ymir's CD block, so instead of
    // reading BIOS defaults and calling it a pass, every other assertion in
    // harness/tests/*.py should be gated on pc_after_run actually landing
    // inside [load_addr, load_addr + bin_bytes) -- proof our code ran at all.
    j.key("dma_fault_injection");
    j.begin_object();
    j.key("injected"); j.value(dma_illegal_injected);
    j.key("level0_active"); j.value(dma_active_at_injection);
    j.end_object();
    j.key("boot");
    j.begin_object();
    j.key("sh2_cache_emulation"); j.value(saturn->IsSH2CacheEmulationEnabled());
    j.key("synchronous_video_readback");j.value(true);
    j.key("nominal_refresh_hz");j.value(static_cast<uint64_t>(
        saturn->GetVideoStandard()==ymir::core::config::sys::VideoStandard::PAL?50:60));
    const auto clock_factor=saturn->configuration.system.sh2ClockFactor.Get();
    j.key("sh2_clock_factor_num");j.value(static_cast<uint64_t>(clock_factor.Numerator()));
    j.key("sh2_clock_factor_den");j.value(static_cast<uint64_t>(clock_factor.Denominator()));
    j.key("header_application_address");j.value(static_cast<uint64_t>(master_instructions.app_pc));
    j.key("master_ccr");j.value(static_cast<uint64_t>(sh2p.GetCache().ReadCCR()));
    j.key("slave_ccr");j.value(static_cast<uint64_t>(saturn->slaveSH2.GetProbe().GetCache().ReadCCR()));
    j.key("injected"); j.value(!args.bios_boot);
    j.key("low_wram_fill_applied"); j.value(args.fill_wram_low);
    j.key("low_wram_fill_byte"); j.value(static_cast<uint64_t>(args.wram_low_fill));
    j.key("mode"); j.value(std::string(args.bios_boot ? "bios" : "injection"));
    j.key("cdb_lle"); j.value(!args.cdb_rom_path.empty());
    j.key("instructions_observed"); j.value(master_instructions.count);
    j.key("aip_observed"); j.value(master_instructions.entered_aip);
    j.key("checkpoint_columns"); j.value(std::string("pc,sr,vbr,r15,hirq,cr1,cr2,cr3,cr4"));
    j.key("checkpoints"); j.begin_array();
    for (const auto& row : boot_checkpoints) {
        j.begin_array(); for (auto value : row) j.value(static_cast<uint64_t>(value)); j.end_array();
    }
    j.end_array();
    j.key("entry_observed"); j.value(master_instructions.entered_app);
    j.key("entry_instructions"); j.begin_array();
    for (auto pc : master_instructions.entry_instructions) j.value(static_cast<uint64_t>(pc));
    j.end_array();
    j.key("trace_columns"); j.value(std::string("frame,pc,sr,vbr,r15,hirq,cr1,cr2,cr3,cr4,stage"));
    j.key("trace"); j.begin_array();
    for (const auto& row : boot_trace) {
        j.begin_array(); for (auto word : row) j.value(static_cast<uint64_t>(word)); j.end_array();
    }
    j.end_array();
    j.key("load_addr"); j.value(static_cast<uint64_t>(load_addr));
    j.key("bin_bytes"); j.value(static_cast<uint64_t>(bin.size()));
    j.key("boot_frames"); j.value(static_cast<uint64_t>(args.bios_boot ? 0u : args.boot_frames));
    j.key("pc_after_run"); j.value(static_cast<uint64_t>(pc_after_run));
    j.end_object();

    if (args.skybridge_telemetry_address != 0u) {
        j.key("skybridge_telemetry");
        j.begin_object();
        j.key("version"); j.value(static_cast<uint64_t>(kSkybridgeTelemetryVersion));
        j.key("address"); j.value(static_cast<uint64_t>(args.skybridge_telemetry_address));
        j.key("samples"); j.begin_array();
        for (const auto& sample : skybridge_telemetry_samples) {
            j.begin_object();
            j.key("emulated_frame"); j.value(static_cast<uint64_t>(sample.emulated_frame));
            for (uint32_t word = 0u; word < kSkybridgeTelemetryWords; ++word) {
                j.key(kSkybridgeTelemetryNames[word]);
                j.value(static_cast<uint64_t>(sample.words[word]));
            }
            j.end_object();
        }
        j.end_array();
        j.end_object();
    }

    auto write_scsp_slot = [&](const ScspSlotSnapshot& slot) {
        j.begin_object();
        j.key("index"); j.value(static_cast<uint64_t>(slot.index));
        j.key("active"); j.value(slot.active);
        j.key("key_on"); j.value(slot.key_on);
        j.key("pcm8"); j.value(slot.pcm8);
        j.key("start_address"); j.value(static_cast<uint64_t>(slot.start_address));
        j.key("loop_start"); j.value(static_cast<uint64_t>(slot.loop_start));
        j.key("loop_end"); j.value(static_cast<uint64_t>(slot.loop_end));
        j.key("curr_sample"); j.value(static_cast<uint64_t>(slot.curr_sample));
        j.key("loop_control"); j.value(static_cast<uint64_t>(slot.loop_control));
        j.key("octave"); j.value(static_cast<uint64_t>(slot.octave));
        j.key("fns"); j.value(static_cast<uint64_t>(slot.fns));
        j.key("total_level"); j.value(static_cast<uint64_t>(slot.total_level));
        j.key("direct_send_level"); j.value(static_cast<uint64_t>(slot.direct_send_level));
        j.key("direct_pan"); j.value(static_cast<uint64_t>(slot.direct_pan));
        j.key("ram_half_hash_valid"); j.value(slot.ram_half_hash_valid);
        j.key("ram_half_hashes");
        j.begin_array();
        j.value(slot.ram_half_hashes[0]);
        j.value(slot.ram_half_hashes[1]);
        j.end_array();
        j.end_object();
    };

    j.key("scsp");
    j.begin_object();
    j.key("stream_half_samples"); j.value(static_cast<uint64_t>(4096u));
    // Every slot as the SCSP holds it at the end of the run.
    j.key("slots");
    j.begin_array();
    {
        const auto& all_slots = saturn->SCSP.GetProbe().GetSlots();
        for (uint32_t i = 0; i < all_slots.size(); ++i) {
            const auto& slot = all_slots[i];
            j.begin_object();
            j.key("index"); j.value(static_cast<uint64_t>(i));
            j.key("active"); j.value(slot.active);
            j.key("key_on"); j.value(slot.keyOnBit);
            j.key("start_address"); j.value(static_cast<uint64_t>(slot.startAddress));
            j.key("total_level"); j.value(static_cast<uint64_t>(slot.totalLevel));
            j.key("octave"); j.value(static_cast<uint64_t>(slot.octave));
            j.key("fns"); j.value(static_cast<uint64_t>(slot.freqNumSwitch ^ 0x400u));
            j.end_object();
        }
    }
    j.end_array();
    j.key("stream_slots");
    j.begin_array();
    for (const auto& slot : scsp_final.stream_slots) {
        write_scsp_slot(slot);
    }
    j.end_array();
    j.key("trace");
    j.begin_array();
    for (const auto& frame_snapshot : scsp_trace) {
        j.begin_object();
        j.key("frame"); j.value(static_cast<uint64_t>(frame_snapshot.frame));
        j.key("stream_slots");
        j.begin_array();
        for (const auto& slot : frame_snapshot.stream_slots) {
            write_scsp_slot(slot);
        }
        j.end_array();
        j.end_object();
    }
    j.end_array();
    j.end_object();

    j.key("input");
    j.begin_object();
    j.key("connected"); j.value(!args.pad_button.empty());
    j.key("button"); j.value(args.pad_button);
    j.key("press_at"); j.value(static_cast<uint64_t>(args.pad_press_at));
    j.key("release_at"); j.value(static_cast<uint64_t>(args.pad_release_at));
    // How many times the SMPC peripheral report callback actually reported
    // the button held — proof the --pad-button schedule reached Ymir's SMPC
    // layer, independent of whether the injected program ever polled it.
    j.key("observed_held_reports"); j.value(static_cast<uint64_t>(g_pad_held_observed));
    j.end_object();

    j.key("vdp1");
    j.begin_object();
    // EWDR: the erase write data register. 0x0000 = transparent erase
    // (VDP2 backdrop shows through); (rgb555 | 0x8000) = opaque erase.
    // See src/hal/vdp1/vdp1.cpp and docs/sega_saturn_hardware/hard/vdp1/hon/p04_14.md.
    j.key("ewdr"); j.value(static_cast<uint64_t>(vdp1_regs.eraseWriteValue));
    j.key("ew_x1"); j.value(static_cast<uint64_t>(vdp1_regs.eraseX1));
    j.key("ew_y1"); j.value(static_cast<uint64_t>(vdp1_regs.eraseY1));
    j.key("ew_x3"); j.value(static_cast<uint64_t>(vdp1_regs.eraseX3));
    j.key("ew_y3"); j.value(static_cast<uint64_t>(vdp1_regs.eraseY3));

    j.key("display_framebuffer_sample");
    j.begin_array();
    {
        auto fb = saturn->VDP.VDP1GetDisplayFramebuffer();
        uint32_t n = std::min<uint32_t>(args.fb_sample_count, static_cast<uint32_t>(fb.size()));
        for (uint32_t i = 0; i < n; i++) {
            j.value(static_cast<uint64_t>(fb[i]));
        }
    }
    j.end_array();
    j.end_object();

    j.key("vdp2");
    j.begin_object();
    j.key("ramctl"); j.value(static_cast<uint64_t>(vdp2_regs.ReadRAMCTL()));
    j.key("bgon"); j.value(static_cast<uint64_t>(vdp2_regs.ReadBGON()));
    j.key("chctlb"); j.value(static_cast<uint64_t>(vdp2_regs.ReadCHCTLB()));
    j.key("rpmd"); j.value(static_cast<uint64_t>(vdp2_regs.ReadRPMD()));
    j.key("ktctl"); j.value(static_cast<uint64_t>(vdp2_regs.ReadKTCTL()));
    j.key("ktaof"); j.value(static_cast<uint64_t>(vdp2_regs.ReadKTAOF()));
    j.key("rptau"); j.value(static_cast<uint64_t>(vdp2_regs.ReadRPTAU()));
    j.key("rptal"); j.value(static_cast<uint64_t>(vdp2_regs.ReadRPTAL()));
    j.key("prir"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRIR()));
    j.key("plsz"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPLSZ()));
    j.key("mpofr"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPOFR()));
    // Chapter 12 colour calculation and chapter 14 shadow registers. These are
    // write-only on hardware; Ymir keeps the written values readable, which is
    // what lets the harness assert the register side of an effect independently
    // of the renderer's pixels.
    j.key("ccctl"); j.value(static_cast<uint64_t>(vdp2_regs.ReadCCCTL()));
    j.key("ccrna"); j.value(static_cast<uint64_t>(vdp2_regs.ReadCCRNA()));
    j.key("ccrnb"); j.value(static_cast<uint64_t>(vdp2_regs.ReadCCRNB()));
    j.key("lnclen"); j.value(static_cast<uint64_t>(vdp2_regs.ReadLNCLEN()));
    j.key("sfprmd"); j.value(static_cast<uint64_t>(vdp2_regs.ReadSFPRMD()));
    j.key("sfccmd"); j.value(static_cast<uint64_t>(vdp2_regs.ReadSFCCMD()));
    j.key("sfcode"); j.value(static_cast<uint64_t>(vdp2_regs.ReadSFCODE()));
    j.key("sfsel"); j.value(static_cast<uint64_t>(vdp2_regs.ReadSFSEL()));
    j.key("sdctl"); j.value(static_cast<uint64_t>(vdp2_regs.ReadSDCTL()));
    j.key("spctl"); j.value(static_cast<uint64_t>(vdp2_regs.ReadSPCTL()));
    j.key("prisa"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRISA()));
    j.key("prisb"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRISB()));
    j.key("prisc"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRISC()));
    j.key("prisd"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRISD()));
    j.key("mpofn"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPOFN()));
    j.key("mpabn0"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPABN0()));
    j.key("mpcdn0"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPCDN0()));
    j.key("mpabn1"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPABN1()));
    j.key("mpcdn1"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPCDN1()));
    j.key("mpabn2"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPABN2()));
    j.key("mpcdn2"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPCDN2()));
    j.key("mpabn3"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPABN3()));
    j.key("mpcdn3"); j.value(static_cast<uint64_t>(vdp2_regs.ReadMPCDN3()));
    j.key("prina"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRINA()));
    j.key("prinb"); j.value(static_cast<uint64_t>(vdp2_regs.ReadPRINB()));

    j.key("vram_ranges");
    j.begin_array();
    for (const auto& range : args.vdp2_vram_ranges) {
        j.begin_object();
        j.key("base_word"); j.value(static_cast<uint64_t>(range.base_word));
        j.key("words");
        j.begin_array();
        for (uint32_t i = 0; i < range.word_count; i++) {
            j.value(static_cast<uint64_t>(read_be_word(vram2_bytes, range.base_word + i)));
        }
        j.end_array();
        j.end_object();
    }
    j.end_array();
    j.end_object();

    // --watch-write: the first writes into the watched range on each SH-2,
    // with the emulated frame, PC and value. Tests use this to prove that a
    // register is written by the intended code path (for example, a VBlank
    // commit) rather than only observing its final value.
    if (args.watch_length != 0u) {
        const std::pair<const char*, const ymir::sh2::SH2::WriteWatchLog*> cpus[] = {
            {"master", &saturn->masterSH2.GetWriteWatchLog()}, {"slave", &saturn->slaveSH2.GetWriteWatchLog()}};
        j.key("watch_writes");
        j.begin_object();
        j.key("address"); j.value(static_cast<uint64_t>(args.watch_address));
        j.key("length"); j.value(static_cast<uint64_t>(args.watch_length));
        j.key("from_frame"); j.value(static_cast<uint64_t>(args.watch_from));
        for (const auto& [name, log] : cpus) {
            j.key(name);
            j.begin_object();
            j.key("count"); j.value(static_cast<uint64_t>(log->count));
            j.key("hits");
            j.begin_array();
            for (uint32_t k = 0; k < log->stored; k++) {
                const auto& hit = log->first[k];
                j.begin_object();
                j.key("frame"); j.value(static_cast<uint64_t>(hit.frame));
                j.key("pc"); j.value(static_cast<uint64_t>(hit.pc));
                j.key("address"); j.value(static_cast<uint64_t>(hit.address));
                j.key("value"); j.value(static_cast<uint64_t>(hit.value));
                j.key("size"); j.value(static_cast<uint64_t>(hit.size));
                j.end_object();
            }
            j.end_array();
            j.end_object();
        }
        j.end_object();
    }

    j.end_object();
    out << "\n";

    if(!args.debug_profile.empty()) {
        const std::string& prefix=args.debug_profile;
        std::ofstream pcs(prefix+".pc.csv"),events(prefix+".events.csv"),
            snapshots(prefix+".snapshots.csv"),frames(prefix+".frames.csv"),meta(prefix+".json"),
            bus(prefix+".bus.csv"),lines(prefix+".lines.csv");
        bus<<"cpu,pc,region,kind,count\n";
        lines<<"cpu,line,kind,count\n";
        if(!pcs || !events || !snapshots || !frames || !meta || !bus || !lines) {
            std::fprintf(stderr,"cannot create debug profile files at %s\n",prefix.c_str());return 1;
        }
        pcs<<"cpu,pc,instructions,execution_cycles\n";
        events<<"cpu,frame,event,pc,target,instructions_before_step,execution_cycles_before_step\n";
        snapshots<<"cpu,frame,pc,pr,sr,gbr,vbr,mach,macl,ccr";
        for(unsigned i=0;i<16;++i)snapshots<<",r"<<i;
        for(unsigned i=0;i<8;++i)snapshots<<",opcode"<<i;
        snapshots<<'\n';
        frames<<"frame,system_cycles,master_instructions,master_execution_cycles,slave_instructions,slave_execution_cycles,master_pc,slave_pc,master_ccr,slave_ccr,ptmr,fbcr,edsr,tvmd,bgon,width,height,draw_begins,draw_ends,fb_swaps,visible_completed_draws,last_begin_cycle,last_end_cycle,last_swap_cycle\n";
        for(const auto& row:debug_frames) {
            for(size_t i=0;i<row.size();++i) { if(i)frames<<',';frames<<row[i]; }
            frames<<'\n';
        }
        JsonWriter report(meta);report.begin_object();
        report.key("version");report.value(uint64_t{1});
        report.key("ymir_revision");report.value(std::string("5c571f680e3606de08813af4de43dc00e90cc6e3"));
        report.key("division_timing_model");report.value(std::string("immediate-result-no-busy-wait"));
        report.key("cache_emulation");report.value(saturn->IsSH2CacheEmulationEnabled());
        report.key("synchronous_video_readback");report.value(true);
        report.key("sh2_clock_factor_num");report.value(static_cast<uint64_t>(clock_factor.Numerator()));
        report.key("sh2_clock_factor_den");report.value(static_cast<uint64_t>(clock_factor.Denominator()));
        report.key("trace_from");report.value(static_cast<uint64_t>(args.trace_from));
        report.key("trace_frames_requested");report.value(static_cast<uint64_t>(args.trace_frames));
        report.key("frames_stored");report.value(static_cast<uint64_t>(debug_frames.size()));
        report.key("dropped_frames");report.value(dropped_debug_frames);
        report.key("cycle_semantics");report.value(std::string(
            "Sum of interpreter step costs per CPU, including modeled access costs and interrupt entry; excludes sleep/standby and separately advanced DMA. Not hardware cycle certification. System cycles are elapsed scheduler time, not CPU work."));
        bool truncated=dropped_debug_frames!=0;
        unsigned cpu_index=0;
        for(const auto* cpu:{&master_instructions,&slave_instructions}) {
            const auto& p=cpu->profile;
            const char* name=cpu_index++?"slave":"master";
            for(const auto& [pc,cost]:p.pcs)
                pcs<<name<<','<<pc<<','<<cost.instructions<<','<<cost.cycles<<'\n';
            for(const auto& e:p.events)
                events<<name<<','<<e.frame<<','<<e.kind<<','<<e.pc<<','<<e.target<<','<<e.instructions<<','<<e.cycles<<'\n';
            for(const auto& [key,n]:p.bus)
                bus<<name<<','<<(key>>8)<<','<<((key>>4)&15u)<<','<<(key&15u)<<','<<n<<'\n';
            for(const auto& [key,n]:p.lines)
                lines<<name<<','<<(key&~15u)<<','<<(key&15u)<<','<<n<<'\n';
            for(const auto& s:cpu->snapshots) {
                snapshots<<name<<','<<s.frame;
                for(auto r:s.regs)snapshots<<','<<r;
                for(auto opcode:s.opcodes)snapshots<<','<<opcode;
                snapshots<<'\n';
            }
            report.key(name);report.begin_object();
            const auto field=[&](const char* key,uint64_t value){report.key(key);report.value(value);};
            field("instructions",p.instructions);field("execution_cycles",p.cycles);
            field("interrupt_entry_cycles",p.interrupt_cycles);field("calls",p.calls);
            field("returns",p.returns);field("interrupts",p.interrupts);
            field("divisions",p.divisions);field("dma_transfers",p.dma_transfers);
            field("dropped_pc_observations",p.dropped_pcs);field("dropped_events",p.dropped_events);
            field("dropped_snapshots",cpu->dropped_snapshots);
            report.end_object();
            truncated|=p.truncated() || cpu->dropped_snapshots;
        }
        report.key("truncated");report.value(truncated);report.end_object();meta<<'\n';
        pcs.flush();events.flush();snapshots.flush();frames.flush();meta.flush();
        if(!pcs || !events || !snapshots || !frames || !meta)return 1;
        if(truncated) {
            std::fprintf(stderr,"debug profile truncated: increase --trace-capacity or shorten window\n");return 1;
        }
    }

    std::fprintf(stderr, "probe: wrote %s after %u frames\n", args.out_path.c_str(), args.frames);
    return 0;
}
