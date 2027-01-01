#include "src/hal/vdp1/vdp1.hpp"
#include "src/hal/vdp1/texture_arena.hpp"
#include "src/hal/scu/dma.hpp"
#include "src/hal/scu/scu.hpp"
#include "src/hal/vdp2/vdp2.hpp"
#include "src/core/runtime/logic.hpp"
#include "src/core/runtime/refusal.hpp"
#include "src/core/memory/section.hpp"
#include "saturn/vdp1.h"
#include "src/graphics/3d/scene/test_metrics.h"

#ifndef SAT_PROFILE_METRICS
#define SAT_PROFILE_METRICS 0
#endif

namespace saturn::hal::vdp1 {

namespace {

constexpr uintptr_t kUncached = 0x20000000u;

/* These are macros rather than reference variables on purpose: a reference or
 * pointer bound to a reinterpret_cast is dynamically initialized, and this
 * build runs no static constructors (crt0.s calls _main directly and the
 * linker script has no .init_array pass). GCC constant-folds most of them at
 * -O2, but the ones it does not silently become null and every access reads or
 * writes address zero. See the long explanation in src/hal/vdp2/vdp2.cpp and the
 * build-time guard in tools/check_no_static_ctors.py. */
#define TVMR (vdp1_reg(0x00u))
#define FBCR (vdp1_reg(0x02u))
#define PTMR (vdp1_reg(0x04u))
#define EWDR (vdp1_reg(0x06u))
#define EWLR (vdp1_reg(0x08u))
#define EWRR (vdp1_reg(0x0Au))
/* These are macros rather than reference variables on purpose: a reference or
 * pointer bound to a reinterpret_cast is dynamically initialized, and this
 * build runs no static constructors (crt0.s calls _main directly and the
 * linker script has no .init_array pass). GCC constant-folds most of them at
 * -O2, but the ones it does not silently become null and every access reads or
 * writes address zero. See the long explanation in src/hal/vdp2/vdp2.cpp and the
 * build-time guard in tools/check_no_static_ctors.py. */
#define VDP2_CRAM (reinterpret_cast<volatile uint16_t*>(kUncached | 0x05F00000u))
/* VDP1 VRAM layout. The command table and the Gouraud tables of a frame are written straight into one of two banks
 * (no staging copy); the VDP1 reads the bank the root points at while the CPU builds the next frame in the other.
 * VRAM 0..31 is the root: a skip-assign command (CMDCTRL JP=101, manual 6.1) whose CMDLINK names the bank to draw.
 * Commands are 32 bytes and Gouraud tables 8 bytes; CMDLINK and CMDGRDA count in 8-byte units. */
constexpr uint32_t kVramSize = 512u * 1024u;
constexpr uint32_t kRootBytes = 32u;
constexpr uint32_t kCommandAreaBytes = 64u * 1024u;
constexpr uint32_t kGouraudAreaBytes = 16u * 1024u;
constexpr uint32_t kBankBytes = kCommandAreaBytes + kGouraudAreaBytes;
constexpr uint32_t kBankCount = 2u;
constexpr uint32_t kTextureBase = kRootBytes + kBankCount * kBankBytes;
constexpr uint16_t kCommandTableLimit = static_cast<uint16_t>(kCommandAreaBytes / 32u);
constexpr uint16_t kGouraudTableLimit = static_cast<uint16_t>(kGouraudAreaBytes / 8u);
constexpr uint32_t bank_base(uint32_t bank) { return kRootBytes + bank * kBankBytes; }
constexpr uint16_t kRootSkipAssign = 0x5000u;

/* Window onto VDP1 VRAM. Null on hardware (the uncached VRAM address); a host test sets its own memory with
 * set_vram_window(), so the same code runs against a plain array. Constant-initialised: no static constructor. */
uint8_t* g_vram_window = nullptr;
inline uint8_t* vram() {
    return g_vram_window != nullptr ? g_vram_window : reinterpret_cast<uint8_t*>(kUncached | 0x05C00000u);
}
/* Register window. Null on hardware (the VDP1 registers); a host test points it at plain memory and gets `poll`
 * called before every EDSR / COPR read, so it can model the VDP1 over time. */
volatile uint8_t* g_vdp1_regs = nullptr;
void (*g_register_poll)() = nullptr;
inline volatile uint16_t& vdp1_reg(uint32_t offset) {
    return g_vdp1_regs != nullptr
        ? *reinterpret_cast<volatile uint16_t*>(g_vdp1_regs + offset)
        : *reinterpret_cast<volatile uint16_t*>(kUncached | (0x05D00000u + offset));
}
inline uint16_t copr() {
    if (g_register_poll != nullptr) g_register_poll();
    return vdp1_reg(0x14u);
}

/* The end of the published list. EDSR.CEF alone cannot tell it from the end of an earlier list: after the PTMR
 * write it stays set until the VDP1 starts. COPR can (VDP1 manual 4.8): fetching the END command leaves its table
 * address / 8 in COPR until the next list starts, and processing updates it constantly. Each list ends with an
 * END at an address of its own bank, and consecutive lists use different banks, so the list has ended exactly
 * when COPR names its END. The address is recorded at publish. Both registers are read-only; nothing touches the
 * SCU status register (the Saturn Technical Bulletin forbids writing it). */
uint16_t g_published_end = 0u;
inline bool draw_end_seen() { return copr() == g_published_end; }
/* 1-cycle: the VDP1 redraws the published list at every field, so a bank is handed back only after the publish that
 * moved the root away from it. Once the root names the new bank the old one is never started again; a draw of it
 * still running at the publish keeps COPR inside it (addresses / 8 from g_reclaim_first up to, not including,
 * g_reclaim_end, its END). begin_frame waits for COPR to leave that range before writing the bank. COPR is not
 * waited to name the old END: after the new list is drawn, COPR no longer shows the old one. */
uint16_t g_reclaim_first = 0u;
uint16_t g_reclaim_end = 0u;
bool g_reclaim_pending = false;
inline volatile uint16_t* vram16() { return reinterpret_cast<volatile uint16_t*>(vram()); }

Command* g_cmd_buffer = nullptr;
uint16_t g_cmd_capacity = 0;
uint16_t g_cmd_count = 0;
uint16_t g_overlay_reserved = 0;
bool g_overlay_pass = false;
/* Bank of the frame in progress and of the last list handed to the VDP1, and the VRAM byte addresses of the frame's
 * command table and Gouraud tables. Without interlace the frame builds in the bank the VDP1 is not reading. */
uint8_t g_build_bank = 0u;
uint8_t g_published_bank = 1u;
uint32_t g_cmd_base = 0u;
uint32_t g_gouraud_base = 0u;
inline uint16_t* gouraud_words() { return reinterpret_cast<uint16_t*>(vram() + g_gouraud_base); }
/* CMDLINK value of command `index` of the frame's table: VRAM address over eight, absolute. */
inline uint16_t command_link(uint32_t index) {
    return static_cast<uint16_t>(g_cmd_base / 8u + index * 4u);
}
uint16_t g_gouraud_count = 0;
uint32_t g_frame_serial=0u;
bool g_frame_submitted=true;
sat_vdp1_command_batch_t* g_command_batch=nullptr;
uint32_t g_command_batch_serial=0u;
/* Set once a command list has been handed to the VDP1: before that, only
 * init's lone END list exists and there is no drawing to wait for. */
bool g_list_submitted=false;
uint32_t g_draw_waits=0u;
uint32_t g_draw_timeouts=0u;
/* Frames submit() dropped because the VDP1 still read the published bank. */
uint32_t g_frames_dropped=0u;
/* ON_SUBMIT swap state. kSwapPending: the list plots, FCT not written yet; the
 * VBlank-IN handler writes it once the list has ended. kSwapRequested: FCT
 * written during VBlank g_swap_vblank; the change happens when that VBlank
 * ends. */
enum SwapState : uint8_t { kSwapIdle, kSwapPending, kSwapRequested };
volatile uint8_t g_swap_state = kSwapIdle;
volatile bool g_hold_pending_swap = false;
bool g_hold_next_swap = false;
/* FBCR holds FCM=1 (manual change): set by the first ON_SUBMIT submit. */
bool g_manual_mode = false;
volatile uint32_t g_vblank_ins = 0u;
volatile uint32_t g_swap_vblank = 0u;
/* VBlank-INs a pending swap waited through: fields that kept the previous
 * picture because the list had not ended yet. */
volatile uint32_t g_late_swaps = 0u;
/* Lists submitted, and the handler told when one's swap is asked for. */
volatile uint32_t g_list_serial = 0u;
void (*volatile g_swap_handler)(uint32_t, void*) = nullptr;
/* Pacing (set_min_swap_fields) and the optional VDP2 commit at each swap. */
volatile uint8_t g_min_swap_fields = 1u;
volatile uint32_t g_last_request_vblank = 0u;
volatile bool g_have_last_request = false;
volatile bool g_swap_commits_vdp2 = false;
void* volatile g_swap_user = nullptr;
/* Address bookkeeping for texture VRAM; see texture_arena.hpp. Constant
 * initialised, so it needs no static constructor. init() resets it. */
TextureArena g_texture_arena(kTextureBase, kVramSize);
uint16_t g_width = 320;
uint16_t g_height = 224;
bool g_double_interlace = false;
uint8_t g_interlace_bank = 0u;
volatile uint32_t g_interlace_publish_frame = 0u;
/* A list was published at the last VBlank-IN: its first field is shown after the next one. */
volatile bool g_interlace_show_due = false;
/* TVSTAT.ODD of the last field shown, read at its VBlank-OUT. */
volatile bool g_shown_odd = false;
volatile uint32_t g_interlace_pending_base = 0u;
/* END command of the list waiting for its pair boundary, published with the root (g_published_end). */
uint16_t g_interlace_pending_end = 0u;
/* 640/704-wide hi-res: TVMR TVM = 001, an 8 bits/pixel framebuffer. */
bool g_hires = false;
/* TVMR TVM = 011, rotation 8: a 512 x 512 x 8 bits framebuffer the VDP2 reads back rotated.
 * It is an 8 bits/pixel buffer like hi-res, so palette codes only and one shared palette. */
bool g_fb_rotation = false;
/* The hardware cannot erase a rotated framebuffer in time (VDP1 manual 4.4: erase/write runs only
 * in the vertical retrace while the VDP2 reads the buffer, and 224 x 448 does not fit in it), so
 * begin_frame starts every list with a clearing polygon over the field, as in ON_SUBMIT mode.
 * What the VDP2 reads outside the field, up to kFbVisibleWidth, is never drawn again: for the
 * first few frames (both framebuffers) the polygon covers that too. */
constexpr uint16_t kFbVisibleWidth = 320u;
uint8_t g_fb_rotation_boot_clear = 0u;
constexpr uint16_t kFbNoErase = (1u << 9u);   // EWRR: a 16 x 1 pixel window
inline bool framebuffer_8bpp() { return g_hires || g_fb_rotation; }
/* SAT_VDP1_FRAME_ON_SUBMIT: the list plots when submitted and the swap waits
 * for it. The hardware erase never runs then, so begin_frame starts each list
 * with a polygon in g_erase_word (EWDR's value) unless erase is off. */
bool g_on_submit = false;
bool g_on_submit_pending = false;
bool g_erase_on = true;
uint16_t g_erase_word = 0x0000u;

/* EWRR for a full-screen erase. X3 counts 8-pixel units at 16 bits/pixel and
 * 16-pixel units at 8 bits/pixel (VDP1 manual 4.4); Y3 is the last line. */
uint16_t full_erase_ewrr(uint16_t width, uint16_t height) {
    const uint16_t unit = framebuffer_8bpp() ? 16u : 8u;
    return static_cast<uint16_t>(((width / unit) << 9u) | ((g_double_interlace ? height / 2u : height) - 1u));
}
#if SAT_PROFILE_METRICS
uint32_t g_test_scene_command_hash;
uint32_t g_test_scene_command_count;

void hash_command_word(uint32_t& hash, uint16_t word) {
    hash ^= static_cast<uint8_t>(word >> 8u);
    hash *= 16777619u;
    hash ^= static_cast<uint8_t>(word);
    hash *= 16777619u;
}

void capture_scene_commands() {
    uint32_t hash = 2166136261u;
    g_test_scene_command_count = g_cmd_count;
    hash_command_word(hash, g_cmd_count);
    for (uint16_t i = 0u; i < g_cmd_count; ++i) {
        const Command& c = g_cmd_buffer[i];
        hash_command_word(hash,c.ctrl); hash_command_word(hash,c.link);
        hash_command_word(hash,c.pmod); hash_command_word(hash,c.colr);
        hash_command_word(hash,c.srca); hash_command_word(hash,c.size);
        hash_command_word(hash,static_cast<uint16_t>(c.xa));
        hash_command_word(hash,static_cast<uint16_t>(c.ya));
        hash_command_word(hash,static_cast<uint16_t>(c.xb));
        hash_command_word(hash,static_cast<uint16_t>(c.yb));
        hash_command_word(hash,static_cast<uint16_t>(c.xc));
        hash_command_word(hash,static_cast<uint16_t>(c.yc));
        hash_command_word(hash,static_cast<uint16_t>(c.xd));
        hash_command_word(hash,static_cast<uint16_t>(c.yd));
        hash_command_word(hash,c.grda);
    }
    hash_command_word(hash,g_gouraud_count);
    for (uint32_t i = 0u; i < static_cast<uint32_t>(g_gouraud_count) * 4u; ++i)
        hash_command_word(hash,gouraud_words()[i]);
    g_test_scene_command_hash = hash;
}
#endif

/* One terminator command is always unavailable to user draw calls. During
 * the world pass, hold additional entries in reserve for the final HUD.
 * A single common check protects EVERY primitive type, including Gouraud
 * whose command is allocated by push_polygon_like. */
/* First command of the open view, 0 for none (the list starts with its own setup). */
uint16_t g_view_first = 0u;

inline bool command_slot_unavailable() {
    return static_cast<uint32_t>(g_cmd_count) + 1u +
        (g_overlay_pass ? 0u : g_overlay_reserved) >= g_cmd_capacity;
}

/* Points the root at the bank `base` (VRAM byte address): one 32-bit store covering CMDCTRL and CMDLINK. */
inline void publish_root(uint32_t base) {
    volatile uint32_t* const root = reinterpret_cast<volatile uint32_t*>(vram());
    root[0] = (static_cast<uint32_t>(kRootSkipAssign) << 16u) | (base / 8u);
}

/* Waits until the VDP1 no longer reads the bank the next frame writes (interlace only: the other bank keeps being
 * drawn). Defined with the waits below. */
bool acquire_interlace_bank();
/* Leaving 1-cycle mode: waits until the list the swaps keep restarting has ended. False on a timeout. */
bool settle_auto_plot();
/* 1-cycle: waits until the VDP1 has left the bank the root no longer names. False on a timeout (the frame is dropped). */
bool reclaim_settled();

}  // namespace

void set_vram_window(uint8_t* window) { g_vram_window = window; }

void set_register_window(volatile uint8_t* vdp1_registers, void (*poll)()) {
    g_vdp1_regs = vdp1_registers;
    g_register_poll = poll;
}

void init(uint16_t width, uint16_t height, uint16_t /* clear_color */) {
    g_width = width;
    g_height = height;
    g_double_interlace = height == 448u;
    g_on_submit_pending = false;
    g_hires = width >= 640u;
    g_fb_rotation = false;
    g_fb_rotation_boot_clear = 0u;
    /* Two command banks plus a root that names the one drawn. Auto plotting
     * must keep running every field even while the CPU builds a new scene. */
    g_interlace_bank = 0u;
    g_interlace_pending_base = 0u;
    g_interlace_pending_end = 0u;
    g_interlace_show_due = false;
    g_shown_odd = false;
    g_build_bank = 0u;
    g_published_bank = 1u;
    g_list_submitted = false;
    g_reclaim_pending = false;
    g_texture_arena.reset(kTextureBase, kVramSize);

    TVMR = g_hires ? 0x0001u : 0x0000u;
    FBCR = g_double_interlace ? 0x0008u : 0x0000u;
    PTMR = 0x0000;
    g_on_submit = false;  // 1-cycle below; begin_frame reapplies a pending mode
    g_swap_state = kSwapIdle;
    g_hold_pending_swap = false;
    g_hold_next_swap = false;
    g_manual_mode = false;
    g_min_swap_fields = 1u;
    g_have_last_request = false;
    set_swap_commits_vdp2(false);
    g_erase_on = true;
    g_erase_word = 0x0000u;
    // Transparent erase. In the 16bpp framebuffer bit15 = 1 is the RGB code,
    // i.e. an OPAQUE pixel; 0x0000 is the "no data" code that lets the VDP2
    // backdrop and lower VDP2 layers show through. See
    // docs/sega_saturn_hardware/hard/vdp1/hon/p04_14.md.
    // clear_color is ignored here because the default erase is transparent;
    // call set_clear_color() for an opaque erase instead.
    EWDR = 0x0000u;
    // Erase enabled on entire screen to clear VDP1 framebuffer each frame.
    // EWRR bit15..9 = X3 (units of 8 px, actual X3 = value*8 - 1),
    // bit8..0 = Y3, the last erased line, hence height - 1.
    EWLR = 0x0000;
    EWRR = full_erase_ewrr(width, height);

    /* No list yet: the root is an END command, so nothing is drawn until the first submit. */
    volatile uint32_t* const root = reinterpret_cast<volatile uint32_t*>(vram());
    root[0] = 0x80000000u;
    root[1] = 0x00000000u;
    root[2] = 0x00000000u;
    root[3] = 0x00000000u;
    PTMR = 0x0002;
}

void set_fb_rotation(uint16_t width, uint16_t height) {
    /* The drawing surface becomes width x height (origin at its centre, as everywhere); the VDP2
     * shows it turned and scaled. */
    g_width = width;
    g_height = height;
    g_fb_rotation = true;
    g_fb_rotation_boot_clear = 4u;
    TVMR = 0x0003u;
    g_erase_word = 0x0000u;
    EWDR = 0x0000u;
    EWLR = 0x0000u;
    EWRR = kFbNoErase;
}

bool fb_rotation() {
    return g_fb_rotation;
}

void set_clear_color(uint16_t rgb555) {
    // Sets bit 15, the RGB code, producing an OPAQUE erase in the given color.
    // This covers the VDP2 backdrop and any VDP2 layer below the sprite layer.
    // Use set_erase_transparent() to restore the see-through default.
    // An 8 bits/pixel hi-res framebuffer holds no RGB: EWDR there is two
    // palette codes, so the erase stays transparent and the VDP2 backdrop
    // provides the colour.
    if (framebuffer_8bpp()) {
        g_erase_word = 0x0000u;
        EWDR = 0x0000u;
        return;
    }
    g_erase_word = static_cast<uint16_t>(rgb555 | 0x8000u);
    EWDR = g_erase_word;
}

void set_erase_transparent() {
    // 0x0000 is the framebuffer "no data" code: nothing is drawn, so the VDP2
    // backdrop and lower VDP2 layers remain visible.
    g_erase_word = 0x0000u;
    EWDR = 0x0000u;
}

void set_frame_mode(bool on_submit) {
    // Applied by the next begin_frame, so a list built under one mode is
    // never submitted under the other.
    g_on_submit_pending = on_submit;
}

void set_erase_enabled(bool enable, uint16_t width, uint16_t height) {
    g_erase_on = enable;
    if (g_fb_rotation) {
        EWLR = 0x0000;
        EWRR = kFbNoErase;   // the clearing polygon is the erase
    } else if (enable) {
        EWLR = 0x0000;
        EWRR = full_erase_ewrr(width, height);
    } else {
        EWLR = 0x0000;
        EWRR = 0x0000;
    }
}

void append_local_coordinate(uint32_t x, uint32_t y) {
    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd = Command{};
    cmd.ctrl = saturn::core::compose_polygon_ctrl(0x000Au, false);  // 1010B: local coordinate set
    cmd.xa = static_cast<int16_t>(x);
    cmd.ya = static_cast<int16_t>(y);
}

void begin_frame(uint16_t capacity) {
    g_view_first = 0u;
    /* A caller must join all workers before beginning another frame. */
#if SAT_NATIVE_SCENE_COMMANDS
    if(g_command_batch)return;
#endif
    g_hold_next_swap = false;
    ++g_frame_serial;
    if(g_frame_serial==0u)g_frame_serial=1u;
    g_frame_submitted=false;
    if (g_double_interlace) {
        if (!acquire_interlace_bank()) {
            g_cmd_buffer = nullptr;
            g_frame_submitted = true;
            ++g_frames_dropped;
            return;
        }
        g_build_bank = g_interlace_bank;
    } else {
        g_build_bank = g_published_bank ^ 1u;
    }
    g_cmd_base = bank_base(g_build_bank);
    g_gouraud_base = g_cmd_base + kCommandAreaBytes;
    g_cmd_buffer = reinterpret_cast<Command*>(vram() + g_cmd_base);
    g_cmd_capacity = capacity != 0u && capacity < kCommandTableLimit ? capacity : kCommandTableLimit;
    g_cmd_count = 0;
    g_overlay_reserved = 0u;
    g_overlay_pass = false;
    g_gouraud_count = 0;
    if (!reclaim_settled()) {
        // The VDP1 still reads this bank: nothing is written to it. The frame is dropped and the next begin_frame
        // builds here again, once the VDP1 has left it.
        g_cmd_buffer = nullptr;
        g_frame_submitted = true;
        ++g_frames_dropped;
        return;
    }

    // Both the local (relative) coordinate register and the system clipping
    // register are hardware-undefined after power-on/reset (VDP1 manual
    // 7.1/7.3) and persist only until explicitly rewritten. Every command
    // list starts a fresh table in its VRAM bank, so without re-issuing these two setup
    // commands every frame, sprite coordinates silently stop being relative
    // to screen center (0,0) as every other function in this HAL assumes,
    // and drift onto whatever garbage the clip/offset registers held.
    if (g_cmd_capacity < 2u) {
        return;
    }

    append_local_coordinate(g_width / 2u, g_height / 2u);

    Command& sys_clip = g_cmd_buffer[g_cmd_count++];
    sys_clip.ctrl = saturn::core::compose_polygon_ctrl(0x0009u, false);  // 1001B: system clipping coordinate set
    sys_clip.link = 0;
    sys_clip.pmod = 0;
    sys_clip.colr = 0;
    sys_clip.srca = 0;
    sys_clip.size = 0;
    sys_clip.xa = 0;
    sys_clip.ya = 0;
    sys_clip.xb = 0;
    sys_clip.yb = 0;
    sys_clip.xc = static_cast<int16_t>((g_fb_rotation_boot_clear != 0u ? kFbVisibleWidth : g_width) - 1u);
    sys_clip.yc = static_cast<int16_t>(g_height - 1u);
    sys_clip.xd = 0;
    sys_clip.yd = 0;
    sys_clip.grda = 0;
    sys_clip.pad = 0;

    if (g_on_submit_pending != g_on_submit) {
        if (g_on_submit_pending) {
            // Plot only on request from now on. submit's FBCR write leaves
            // 1-cycle mode; until then the VDP1 keeps swapping each field.
            // The switch waits for the list in flight; if it does not end, the
            // auto-plot is restored and the frame stays 1-cycle: the switch is
            // retried by the next begin_frame, never taken as done.
            PTMR = 0x0000u;
            if (!settle_auto_plot()) {
                PTMR = saturn::core::kVdp1PtmrPlotAtSwap;
            } else {
                g_on_submit = true;
                g_swap_state = kSwapIdle;
                g_manual_mode = false;
                g_have_last_request = false;
            }
        } else {
            g_on_submit = false;
            FBCR = 0x0000u;
            PTMR = saturn::core::kVdp1PtmrPlotAtSwap;
            g_swap_state = kSwapIdle;
            g_manual_mode = false;
        }
    }
    if ((!g_on_submit && !g_fb_rotation) || !g_erase_on || g_cmd_count >= g_cmd_capacity) {
        return;
    }
    saturn::core::Vdp1ClearRect r = saturn::core::frame_clear_rect(g_width, g_height);
    if (g_fb_rotation_boot_clear != 0u) {
        --g_fb_rotation_boot_clear;
        r.x1 = static_cast<int16_t>(kFbVisibleWidth - 1 - g_width / 2);
    }
    Command& clear = g_cmd_buffer[g_cmd_count++];
    clear.ctrl = saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdPolygon, false);
    clear.link = 0;
    clear.pmod = saturn::core::kVdp1PolygonPmod;
    clear.colr = g_erase_word;
    clear.srca = 0;
    clear.size = 0;
    clear.xa = r.x0;
    clear.ya = r.y0;
    clear.xb = r.x1;
    clear.yb = r.y0;
    clear.xc = r.x1;
    clear.yc = r.y1;
    clear.xd = r.x0;
    clear.yd = r.y1;
    clear.grda = 0;
    clear.pad = 0;
}

Command* frame_commands() { return g_cmd_buffer; }
uint16_t frame_command_link(uint32_t index) { return command_link(index); }

void command_stats(uint16_t& used, uint16_t& capacity,
                   uint16_t& overlay_reserved, bool& overlay_pass) {
    used = g_cmd_count;
    capacity = g_cmd_capacity;
    overlay_reserved = g_overlay_reserved;
    overlay_pass = g_overlay_pass;
}

sat_result_t command_checkpoint(sat_vdp1_command_checkpoint_t* out) {
    if(!out) return SAT_ERR_INVALID_ARG;
    if(!g_cmd_buffer || g_frame_submitted)return SAT_ERR_NOT_INITIALIZED;
    out->frame_serial=g_frame_serial;
    out->used=g_cmd_count;
    out->gouraud_tables=g_gouraud_count;
    out->overlay_reserved=g_overlay_reserved;
    out->overlay_pass=g_overlay_pass?1u:0u;
    out->reserved=0u;
    return SAT_OK;
}

sat_result_t command_rollback(
    const sat_vdp1_command_checkpoint_t* checkpoint) {
    if(!checkpoint)return SAT_ERR_INVALID_ARG;
#if SAT_NATIVE_SCENE_COMMANDS
    if(g_command_batch)return SAT_ERR_BUSY;
#endif
    if(!g_cmd_buffer || g_frame_submitted || !g_frame_serial ||
       checkpoint->frame_serial!=g_frame_serial ||
       checkpoint->used>g_cmd_count ||
       checkpoint->gouraud_tables>g_gouraud_count ||
       checkpoint->overlay_reserved!=g_overlay_reserved ||
       checkpoint->overlay_pass!=(g_overlay_pass?1u:0u))
        return SAT_ERR_INVALID_ARG;
    /* All draw calls append commands and Gouraud words to WORK RAM. The
     * later submit() is the only path writing them to VDP1 VRAM. */
    g_cmd_count=checkpoint->used;
    g_gouraud_count=checkpoint->gouraud_tables;
    if(g_view_first>g_cmd_count)g_view_first=0u;
    return SAT_OK;
}

namespace {
bool current_batch(const sat_vdp1_command_batch_t* b) {
    return b && b==g_command_batch && b->active && !g_frame_submitted &&
        b->checkpoint.frame_serial==g_frame_serial &&
        b->commands==g_cmd_buffer+b->checkpoint.used;
}
}

sat_result_t command_batch_reserve(uint16_t capacity,sat_vdp1_command_batch_t* out) {
    if(!out || !capacity)return SAT_ERR_INVALID_ARG;
    if(!g_cmd_buffer || g_frame_submitted)return SAT_ERR_NOT_INITIALIZED;
    if(g_command_batch || g_command_batch_serial==g_frame_serial)return SAT_ERR_BUSY;
    if(g_overlay_pass || !g_cmd_count)return SAT_ERR_INVALID_ARG;
    if(static_cast<uint32_t>(g_cmd_count)+capacity+g_overlay_reserved+1u>g_cmd_capacity)
        return SAT_ERR_CAPACITY;
    sat_vdp1_command_batch_t batch{};
    SAT_TRY(command_checkpoint(&batch.checkpoint));
    batch.commands=g_cmd_buffer+g_cmd_count;batch.capacity=capacity;
    batch.head=batch.tail=UINT16_MAX;batch.active=1u;
    for(uint16_t i=0;i<capacity;++i)batch.commands[i].pad=0u;
    g_cmd_count=static_cast<uint16_t>(g_cmd_count+capacity);
    *out=batch;g_command_batch=out;g_command_batch_serial=g_frame_serial;
    return SAT_OK;
}


sat_result_t command_batch_link(sat_vdp1_command_batch_t* b,uint16_t index) {
    if(!current_batch(b) || index<b->checkpoint.used || index>=g_cmd_count)
        return SAT_ERR_INVALID_ARG;
    Command& cmd=g_cmd_buffer[index];
    if(index<static_cast<uint32_t>(b->checkpoint.used)+b->capacity && cmd.pad!=1u)
        return SAT_ERR_BUSY;
    /* JP=000 and END=0 are required on first use; JP=001 marks every linked
     * record, detecting duplicate IDs before they can create a cycle. */
    if(cmd.ctrl&0xF000u)return SAT_ERR_INVALID_ARG;
    cmd.ctrl=static_cast<uint16_t>(cmd.ctrl|0x1000u);cmd.pad=0u;
    if(b->tail!=UINT16_MAX)g_cmd_buffer[b->tail].link=command_link(index);
    else b->head=index;
    b->tail=index;
    return SAT_OK;
}

sat_result_t command_batch_finish(sat_vdp1_command_batch_t* b) {
    if(!current_batch(b))return SAT_ERR_INVALID_ARG;
    const uint16_t first=b->checkpoint.used;
    /* The untouched prefix becomes reachable only after the entire painter
     * traversal is ready. */
    if(b->tail!=UINT16_MAX)g_cmd_buffer[b->tail].link=command_link(g_cmd_count);
    Command& prefix=g_cmd_buffer[first-1u];
    prefix.ctrl=static_cast<uint16_t>((prefix.ctrl&0x8FFFu)|0x1000u);
    prefix.link=command_link(b->head==UINT16_MAX?g_cmd_count:b->head);
    b->active=0;g_command_batch=nullptr;
    return SAT_OK;
}

sat_result_t command_batch_cancel(sat_vdp1_command_batch_t* b) {
    if(!current_batch(b))return SAT_ERR_INVALID_ARG;
    g_cmd_count=b->checkpoint.used;g_gouraud_count=b->checkpoint.gouraud_tables;
    b->active=0;g_command_batch=nullptr;g_command_batch_serial=0u;
    return SAT_OK;
}

bool command_batch_pending() {return g_command_batch!=nullptr;}

sat_result_t reserve_overlay_commands(uint16_t count) {
    /* Reserving nothing needs no list: a scene without an overlay may begin before sat_begin_frame and build its
     * faces in Work RAM while the VDP1 still reads both banks. */
    if(count==0u && !g_overlay_pass){g_overlay_reserved=0u;return SAT_OK;}
    if(g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    if(g_overlay_pass) return SAT_ERR_UNSUPPORTED;
    if(static_cast<uint32_t>(g_cmd_count)+1u+count>g_cmd_capacity)
        return SAT_ERR_CAPACITY;
    g_overlay_reserved=count;
    return SAT_OK;
}

sat_result_t begin_overlay_pass() {
#if SAT_NATIVE_SCENE_COMMANDS
    if(g_command_batch)return SAT_ERR_BUSY;
#endif
    if(g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
#if SAT_PROFILE_METRICS
    /* Hash world commands before diagnostic/game HUD additions. */
    capture_scene_commands();
#endif
    g_overlay_pass=true;
    return SAT_OK;
}

sat_result_t push_user_clip(const UserClipRequest& req) {
    if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    if (req.x0 > req.x1 || req.y0 > req.y1 ||
        req.x1 >= g_width || req.y1 >= g_height) {
        return SAT_ERR_INVALID_ARG;
    }
    if (command_slot_unavailable()) return SAT_ERR_CAPACITY;

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdUserClip, false);
    cmd.link = 0;
    cmd.pmod = 0;
    cmd.colr = 0;
    cmd.srca = 0;
    cmd.size = 0;
    cmd.xa = static_cast<int16_t>(req.x0);
    cmd.ya = static_cast<int16_t>(req.y0);
    cmd.xb = 0;
    cmd.yb = 0;
    cmd.xc = static_cast<int16_t>(req.x1);
    cmd.yc = static_cast<int16_t>(req.y1);
    cmd.xd = 0;
    cmd.yd = 0;
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

sat_result_t view_begin(uint16_t x, uint16_t y, uint16_t width, uint16_t height) {
    if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    if (width == 0u || height == 0u || ((width | height) & 1u) != 0u ||
        static_cast<uint32_t>(x) + width > g_width ||
        static_cast<uint32_t>(y) + height > g_height) {
        return SAT_ERR_INVALID_ARG;
    }
    if (g_view_first != 0u) return SAT_ERR_BUSY;
#if SAT_NATIVE_SCENE_COMMANDS
    if (g_command_batch) return SAT_ERR_BUSY;
#endif
    const uint16_t before = g_cmd_count;
    SAT_TRY(push_user_clip({x, y, static_cast<uint16_t>(x + width - 1u), static_cast<uint16_t>(y + height - 1u)}));
    if (command_slot_unavailable()) {
        g_cmd_count = before;
        return SAT_ERR_CAPACITY;
    }
    append_local_coordinate(x + width / 2u, y + height / 2u);
    g_view_first = g_cmd_count;
    return SAT_OK;
}

sat_result_t view_end() {
    if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    if (g_view_first == 0u) return SAT_ERR_INVALID_ARG;
    const uint16_t first = g_view_first;
    g_view_first = 0u;
    /* One pass over the finished commands clips every kind of draw alike, and
     * costs nothing to the code that writes them for a whole screen. */
    for (uint32_t i = first; i < g_cmd_count; ++i) {
        Command& cmd = g_cmd_buffer[i];
        if ((cmd.ctrl & 0x000Fu) < 8u)
            cmd.pmod = saturn::core::compose_inside_user_clip_pmod(cmd.pmod, true);
    }
    /* Without room to put the centre back the caller has to roll the view back. */
    if (command_slot_unavailable()) return SAT_ERR_CAPACITY;
    append_local_coordinate(g_width / 2u, g_height / 2u);
    return SAT_OK;
}

typedef uint32_t __attribute__((may_alias)) word_t;

/* Two consecutive command halfwords as the longword that stores them (the host tests run this
 * on little-endian machines). */
inline constexpr uint32_t pair(uint32_t first, uint32_t second) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return (second << 16u) | (first & 0xFFFFu);
#else
    return (first << 16u) | (second & 0xFFFFu);
#endif
}

sat_result_t push_sprite(const SpriteRequest& req) {
    if (g_cmd_buffer == nullptr) {
        return SAT_ERR_NOT_INITIALIZED;
    }
    if (const sat_result_t st = saturn::core::validate_indexed8_sprite_effects(req.flags); st != SAT_OK)
        return SAT_REFUSE_HERE(st);
    if ((req.flags & SAT_SPRITE_FLAG_MSB_ON) != 0u &&
        req.format != SAT_VDP1_TEXTURE_INDEXED8) {
        return SAT_ERR_UNSUPPORTED; /* no color-bank MSB to preserve */
    }
    if (req.width == 0 || req.height == 0) {
        return SAT_ERR_INVALID_ARG;
    }
    if ((req.width & 7u) != 0) {
        return SAT_ERR_INVALID_ARG;
    }
    if (command_slot_unavailable()) {
        return SAT_ERR_CAPACITY;
    }

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = saturn::core::compose_sprite_dir(req.flags);
    cmd.link = 0;
    cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
        saturn::core::compose_sprite_pmod(req.flags, req.format), req.user_clip);
    cmd.colr = saturn::core::compose_sprite_colr(req.palette, req.format);
    cmd.srca = req.srca;
    cmd.size = static_cast<uint16_t>(((req.width / 8u) << 8u) | req.height);
    // VDP1 sprite corners: coordinates are in pixels (0 = center of screen)
    cmd.xa = req.x;
    cmd.ya = req.y;
    cmd.xb = static_cast<int16_t>(req.x + req.width);
    cmd.yb = req.y;
    cmd.xc = static_cast<int16_t>(req.x + req.width);
    cmd.yc = static_cast<int16_t>(req.y + req.height);
    cmd.xd = req.x;
    cmd.yd = static_cast<int16_t>(req.y + req.height);
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

sat_result_t push_ascii_text(const sat_vdp1_texture_t* textures, const char* text,
                             int x, int y, int char_spacing,
                             uint16_t palette_override, uint16_t flags) {
    const sat_result_t effects = saturn::core::validate_indexed8_sprite_effects(flags);
    const uint16_t dir = saturn::core::compose_sprite_dir(flags);
    const bool user_clip = (flags & SAT_SPRITE_FLAG_USER_CLIP) != 0u;
    const int16_t top = static_cast<int16_t>(y);
    int pen_x = x;
    for (const char* p = text; *p != '\0'; ++p) {
        const unsigned char code = static_cast<unsigned char>(*p);
        const sat_vdp1_texture_t& texture =
            textures[(code >= 32u && code <= 127u) ? code - 32u : 0u];
        if (texture.valid == 0u) return SAT_ERR_INVALID_ARG;
        if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
        if (effects != SAT_OK) return effects;
        const uint16_t width = texture.width, height = texture.height;
        if (width == 0 || height == 0 || (width & 7u) != 0) return SAT_ERR_INVALID_ARG;
        if (command_slot_unavailable()) return SAT_ERR_CAPACITY;
        const uint16_t palette = palette_override != 0u ? palette_override : texture.palette;
        const int16_t left = static_cast<int16_t>(pen_x);
        Command& cmd = g_cmd_buffer[g_cmd_count++];
        cmd.ctrl = dir;
        cmd.link = 0;
        cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
            saturn::core::compose_sprite_pmod(flags, texture.format), user_clip);
        cmd.colr = saturn::core::compose_sprite_colr(palette, texture.format);
        cmd.srca = texture.srca;
        cmd.size = static_cast<uint16_t>(((width / 8u) << 8u) | height);
        cmd.xa = left;
        cmd.ya = top;
        cmd.xb = static_cast<int16_t>(left + width);
        cmd.yb = top;
        cmd.xc = static_cast<int16_t>(left + width);
        cmd.yc = static_cast<int16_t>(top + height);
        cmd.xd = left;
        cmd.yd = static_cast<int16_t>(top + height);
        cmd.grda = 0;
        cmd.pad = 0;
        pen_x += (char_spacing > 0) ? char_spacing : static_cast<int>(width);
    }
    return SAT_OK;
}

/* The bits of a batch frame's first two command longwords (CMDCTRL/CMDLINK, CMDPMOD/CMDCOLR). */
constexpr uint32_t kW0HFlip = pair(0x0010u, 0u);       /* CMDCTRL Dir bit 4 */
constexpr uint32_t kW1UserClip = pair(0x0400u, 0u);    /* CMDPMOD Clip */
constexpr uint32_t kW1PreclipOff = pair(0x0800u, 0u);  /* CMDPMOD Pclp */

struct BatchCounts {
    uint32_t used;        /* the next free command slot */
    uint32_t no_preclip;
    uint32_t culled;
    uint32_t dropped;
    uint32_t invalid;
};

/* The per-instance loop of push_sprite_batch, written for the SH-2: a frame is 16 bytes whose
 * first 12 are the command's first 12 bytes, so a command is three longwords copied from the
 * frame and one for the position, and the work between is a handful of adds and one combined
 * sign test for "wholly on screen". `kChecked` adds the capacity check (only needed when the
 * list may not hold every instance), `kPreclipOff` the Pclp rule. A normal sprite reads only its
 * first 16 bytes (VDP1 manual 7.4), so the vertices B, C and D are not written. */
template <bool kChecked, bool kPreclipOff>
void batch_loop(const sat_sprite_frame_t* frames, uint32_t frame_count,
                const sat_sprite_instance_t* in, uint32_t count, uint32_t limit,
                int32_t screen_w, int32_t screen_h, bool cull, BatchCounts& c) {
    static_assert(sizeof(sat_sprite_frame_t) == 16u, "a batch frame is four longwords");
    static_assert(sizeof(Command) == 32u, "a VDP1 command table is 32 bytes");
    const int32_t origin_x = screen_w / 2;
    const int32_t origin_y = screen_h / 2;
    uint32_t used = c.used;
    uint32_t preclip_off = 0u;
    word_t* w = reinterpret_cast<word_t*>(&g_cmd_buffer[used]);
    for (const sat_sprite_instance_t* const end = in + count; in != end; ++in) {
        const uint32_t index = in->frame;
        if (index >= frame_count) {
            ++c.invalid;
            continue;
        }
        const sat_sprite_frame_t* const f = frames + index;
        const int32_t left = static_cast<int32_t>(in->x) - f->pivot_x;
        const int32_t top = static_cast<int32_t>(in->y) - f->pivot_y;
        const uint32_t size = f->size;
        const int32_t width = static_cast<int32_t>(size >> 8u) << 3;
        const int32_t height = static_cast<int32_t>(size & 0xFFu);
        const bool inside = (left | top | (screen_w - width - left) | (screen_h - height - top)) >= 0;
        if (!inside && cull &&
            (left + width <= 0 || top + height <= 0 || left >= screen_w || top >= screen_h)) {
            ++c.culled;
            continue;
        }
        if (kChecked && used >= limit) {
            ++c.dropped;
            continue;
        }
        const word_t* const fw = reinterpret_cast<const word_t*>(f);
        const uint32_t w0 = fw[0];
        uint32_t w1 = fw[1];
        if (kPreclipOff && inside && ((w0 & kW0HFlip) | (w1 & kW1UserClip)) == 0u) {
            w1 |= kW1PreclipOff;
            ++preclip_off;
        }
        w[0] = w0;
        w[1] = w1;
        w[2] = fw[2];
        w[3] = pair(static_cast<uint16_t>(left - origin_x), static_cast<uint16_t>(top - origin_y));
        w += 8;
        ++used;
    }
    c.used = used;
    c.no_preclip += preclip_off;
}

sat_result_t push_sprite_batch(const sat_sprite_frame_t* frames, uint32_t frame_count,
                               const sat_sprite_instance_t* instances, uint32_t count,
                               uint32_t options, sat_sprite_batch_stats_t* stats) {
    if (g_cmd_buffer == nullptr) {
        return SAT_ERR_NOT_INITIALIZED;
    }
    if (count != 0u && (frames == nullptr || instances == nullptr)) {
        return SAT_ERR_INVALID_ARG;
    }
    /* command_slot_unavailable() as a single limit: the END slot and the
     * overlay quota stay free. */
    const uint32_t reserve = g_overlay_pass ? 0u : g_overlay_reserved;
    const uint32_t limit = g_cmd_capacity > 1u + reserve ? g_cmd_capacity - 1u - reserve : 0u;
    const bool cull = (options & SAT_SPRITE_BATCH_NO_CULL) == 0u;
    const bool preclip_off_allowed = (options & SAT_SPRITE_BATCH_KEEP_PRECLIP) == 0u;
    BatchCounts c{g_cmd_count, 0u, 0u, 0u, 0u};
    const uint32_t first = c.used;
    /* Every instance fits: no capacity check inside the loop. */
    const bool fits = c.used <= limit && count <= limit - c.used;
    const int32_t w = g_width, h = g_height;
    if (fits) {
        if (preclip_off_allowed) batch_loop<false, true>(frames, frame_count, instances, count, limit, w, h, cull, c);
        else batch_loop<false, false>(frames, frame_count, instances, count, limit, w, h, cull, c);
    } else {
        if (preclip_off_allowed) batch_loop<true, true>(frames, frame_count, instances, count, limit, w, h, cull, c);
        else batch_loop<true, false>(frames, frame_count, instances, count, limit, w, h, cull, c);
    }
    g_cmd_count = static_cast<decltype(g_cmd_count)>(c.used);
    if (stats != nullptr) {
        stats->submitted = c.used - first;
        stats->culled = c.culled;
        stats->dropped = c.dropped;
        stats->invalid = c.invalid;
        stats->no_preclip = c.no_preclip;
    }
    if (c.dropped != 0u) return SAT_ERR_CAPACITY;
    return c.invalid != 0u ? SAT_ERR_INVALID_ARG : SAT_OK;
}

sat_result_t sprite_batch_window_begin(sat_sprite_batch_window_t* win, uint32_t max_commands, uint32_t options) {
    if (win == nullptr) return SAT_ERR_INVALID_ARG;
    if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    const uint32_t reserve = g_overlay_pass ? 0u : g_overlay_reserved;
    const uint32_t limit = g_cmd_capacity > 1u + reserve ? g_cmd_capacity - 1u - reserve : 0u;
    const uint32_t room = limit > g_cmd_count ? limit - g_cmd_count : 0u;
    const uint32_t n = max_commands < room ? max_commands : room;
    *win = sat_sprite_batch_window_t{};
    uint32_t* const first = reinterpret_cast<uint32_t*>(&g_cmd_buffer[g_cmd_count]);
    win->base = first;
    win->next = first;
    win->limit = first + n * 8u;
    win->screen_w = g_width;
    win->screen_h = g_height;
    win->origin_x = g_width / 2;
    win->origin_y = g_height / 2;
    win->keep_preclip = (options & SAT_SPRITE_BATCH_KEEP_PRECLIP) != 0u;
    win->cull = (options & SAT_SPRITE_BATCH_NO_CULL) == 0u;
    return SAT_OK;
}

sat_result_t sprite_batch_window_end(const sat_sprite_batch_window_t* win, sat_sprite_batch_stats_t* stats) {
    if (win == nullptr) return SAT_ERR_INVALID_ARG;
    if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    const uint32_t emitted = static_cast<uint32_t>(win->next - win->base) / 8u;
    g_cmd_count = static_cast<decltype(g_cmd_count)>(g_cmd_count + emitted);
    if (stats != nullptr) {
        stats->submitted = emitted;
        stats->culled = win->culled;
        stats->dropped = win->dropped;
        stats->invalid = 0u;
        stats->no_preclip = win->no_preclip;
    }
    return win->dropped != 0u ? SAT_ERR_CAPACITY : SAT_OK;
}

sat_result_t push_scaled_sprite(const ScaledSpriteRequest& req) {
    if (g_cmd_buffer == nullptr) {
        return SAT_ERR_NOT_INITIALIZED;
    }
    if (const sat_result_t st = saturn::core::validate_indexed8_sprite_effects(req.flags); st != SAT_OK)
        return SAT_REFUSE_HERE(st);
    if ((req.flags & SAT_SPRITE_FLAG_MSB_ON) != 0u &&
        req.format != SAT_VDP1_TEXTURE_INDEXED8) {
        return SAT_ERR_UNSUPPORTED;
    }
    if (req.width == 0u || req.height == 0u || (req.width & 7u) != 0u) {
        return SAT_ERR_INVALID_ARG;
    }
    if (command_slot_unavailable()) {
        return SAT_ERR_CAPACITY;
    }

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = static_cast<uint16_t>(
        saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdScaledSprite, false) |
        saturn::core::compose_sprite_dir(req.flags));
    cmd.link = 0;
    cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
        saturn::core::compose_sprite_pmod(req.flags, req.format), req.user_clip);
    cmd.colr = saturn::core::compose_sprite_colr(req.palette, req.format);
    cmd.srca = req.srca;
    cmd.size = static_cast<uint16_t>(((req.width / 8u) << 8u) | req.height);
    /* Two-coordinate rectangle: A top-left, C bottom-right. B and D are filled
     * consistently even though the hardware only reads A/C in this form. */
    cmd.xa = req.x0;
    cmd.ya = req.y0;
    cmd.xb = req.x1;
    cmd.yb = req.y0;
    cmd.xc = req.x1;
    cmd.yc = req.y1;
    cmd.xd = req.x0;
    cmd.yd = req.y1;
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

/* Fused scene writer: no intermediate command/resolved/request coordinate
 * arrays. It writes only the current Work RAM list, never in-flight VRAM. */
sat_result_t push_projected_program(const sat_quad2_t& quad,
    const uint16_t* prefix,const sat_vdp1_texture_t& texture) {
    if (!g_cmd_buffer) return SAT_ERR_NOT_INITIALIZED;
    if (!prefix || !texture.valid) return SAT_ERR_INVALID_ARG;
    if (command_slot_unavailable()) return SAT_ERR_CAPACITY;
    Command& cmd=g_cmd_buffer[g_cmd_count++];
    cmd.ctrl=prefix[0];cmd.link=0;
    cmd.pmod=prefix[2];cmd.colr=prefix[3];
    cmd.srca=prefix[4];cmd.size=prefix[5];
    cmd.xa=quad.x[0];cmd.ya=quad.y[0];
    cmd.xb=quad.x[1];cmd.yb=quad.y[1];
    cmd.xc=quad.x[2];cmd.yc=quad.y[2];
    cmd.xd=quad.x[3];cmd.yd=quad.y[3];
    cmd.grda=0;cmd.pad=0;
    return SAT_OK;
}

Command* projected_program_slots(uint32_t* available) {
    *available=0u;
    if (!g_cmd_buffer) return nullptr;
    const uint32_t used=static_cast<uint32_t>(g_cmd_count)+1u+
        (g_overlay_pass ? 0u : g_overlay_reserved);
    if (used<g_cmd_capacity) *available=g_cmd_capacity-used;
    return &g_cmd_buffer[g_cmd_count];
}

void commit_projected_programs(uint32_t count) {
    g_cmd_count=static_cast<uint16_t>(g_cmd_count+count);
}

sat_result_t push_projected_sprite(const sat_quad2_t& quad,
    const sat_vdp1_texture_t& texture, uint16_t flags) {
    if (g_cmd_buffer == nullptr) return SAT_ERR_NOT_INITIALIZED;
    if (!texture.valid) return SAT_ERR_INVALID_ARG;
    SAT_TRY(saturn::core::validate_indexed8_sprite_effects(flags));
    if (!texture.width || !texture.height || (texture.width & 7u))
        return SAT_ERR_INVALID_ARG;
    if (command_slot_unavailable()) return SAT_ERR_CAPACITY;

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = static_cast<uint16_t>(
        saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdDistortedSprite, false) |
        saturn::core::compose_sprite_dir(flags));
    cmd.link = 0;
    cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
        saturn::core::compose_sprite_pmod(flags, texture.format),
        (flags & SAT_SPRITE_FLAG_USER_CLIP) != 0u);
    cmd.colr = saturn::core::compose_sprite_colr(texture.palette, texture.format);
    cmd.srca = texture.srca;
    cmd.size = static_cast<uint16_t>(((texture.width / 8u) << 8u) | texture.height);
    cmd.xa = quad.x[0]; cmd.ya = quad.y[0];
    cmd.xb = quad.x[1]; cmd.yb = quad.y[1];
    cmd.xc = quad.x[2]; cmd.yc = quad.y[2];
    cmd.xd = quad.x[3]; cmd.yd = quad.y[3];
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

sat_result_t push_distorted_sprite(const DistortedSpriteRequest& req) {
    if (g_cmd_buffer == nullptr) {
        return SAT_ERR_NOT_INITIALIZED;
    }
    if (const sat_result_t st = saturn::core::validate_indexed8_sprite_effects(req.flags); st != SAT_OK)
        return SAT_REFUSE_HERE(st);
    if ((req.flags & SAT_SPRITE_FLAG_MSB_ON) != 0u &&
        req.format != SAT_VDP1_TEXTURE_INDEXED8) {
        return SAT_ERR_UNSUPPORTED;
    }
    if (req.width == 0u || req.height == 0u || (req.width & 7u) != 0u) {
        return SAT_ERR_INVALID_ARG;
    }
    if (command_slot_unavailable()) {
        return SAT_ERR_CAPACITY;
    }

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = static_cast<uint16_t>(
        saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdDistortedSprite, false) |
        saturn::core::compose_sprite_dir(req.flags));
    cmd.link = 0;
    cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
        saturn::core::compose_sprite_pmod(req.flags, req.format), req.user_clip);
    cmd.colr = saturn::core::compose_sprite_colr(req.palette, req.format);
    cmd.srca = req.srca;
    cmd.size = static_cast<uint16_t>(((req.width / 8u) << 8u) | req.height);
    cmd.xa = req.x[0];
    cmd.ya = req.y[0];
    cmd.xb = req.x[1];
    cmd.yb = req.y[1];
    cmd.xc = req.x[2];
    cmd.yc = req.y[2];
    cmd.xd = req.x[3];
    cmd.yd = req.y[3];
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

namespace {

inline sat_result_t push_polygon_like(uint16_t command_select, const PolygonRequest& req) {
    if (g_cmd_buffer == nullptr) {
        return SAT_ERR_NOT_INITIALIZED;
    }
    SAT_TRY(saturn::core::validate_polygon_effects(req.color, req.flags));
    if (command_slot_unavailable()) {
        return SAT_ERR_CAPACITY;
    }

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = saturn::core::compose_polygon_ctrl(command_select, false);
    cmd.link = 0;
    cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
        saturn::core::compose_polygon_pmod(req.flags), req.user_clip);
    cmd.colr = req.color;
    cmd.srca = 0;
    cmd.size = 0;
    cmd.xa = req.xa;
    cmd.ya = req.ya;
    cmd.xb = req.xb;
    cmd.yb = req.yb;
    cmd.xc = req.xc;
    cmd.yc = req.yc;
    cmd.xd = req.xd;
    cmd.yd = req.yd;
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

}  // namespace

sat_result_t push_polygon(const PolygonRequest& req) {
    return push_polygon_like(saturn::core::kVdp1CmdPolygon, req);
}

sat_result_t push_polyline(const PolygonRequest& req) {
    return push_polygon_like(saturn::core::kVdp1CmdPolyline, req);
}

sat_result_t push_line(const LineRequest& req) {
    if (g_cmd_buffer == nullptr) {
        return SAT_ERR_NOT_INITIALIZED;
    }
    SAT_TRY(saturn::core::validate_polygon_effects(req.color, req.flags));
    if (command_slot_unavailable()) {
        return SAT_ERR_CAPACITY;
    }

    Command& cmd = g_cmd_buffer[g_cmd_count++];
    cmd.ctrl = saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdLine, false);
    cmd.link = 0;
    cmd.pmod = saturn::core::compose_inside_user_clip_pmod(
        saturn::core::compose_polygon_pmod(req.flags), req.user_clip);
    cmd.colr = req.color;
    cmd.srca = 0;
    cmd.size = 0;
    cmd.xa = req.x0;
    cmd.ya = req.y0;
    cmd.xb = req.x1;
    cmd.yb = req.y1;
    cmd.xc = 0;
    cmd.yc = 0;
    cmd.xd = 0;
    cmd.yd = 0;
    cmd.grda = 0;
    cmd.pad = 0;
    return SAT_OK;
}

namespace {

/* Stages the next Gouraud table and returns the CMDGRDA value that points at
 * it. Lines use two corners; C and D stay neutral. */
inline sat_result_t stage_gouraud(const uint16_t* corners, int corner_count, uint16_t* out_grda) {
    if (corners == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    if (g_gouraud_count >= kGouraudTableLimit) {
        return SAT_ERR_CAPACITY;
    }
    uint16_t* table = &gouraud_words()[static_cast<uint32_t>(g_gouraud_count) * 4u];
    for (int i = 0; i < 4; ++i) {
        table[i] = (i < corner_count) ? corners[i] : saturn::core::kGouraudNeutral;
    }
    *out_grda = saturn::core::gouraud_table_grda(g_gouraud_base, g_gouraud_count);
    ++g_gouraud_count;
    return SAT_OK;
}

/* Turns the command just pushed into a Gouraud-shaded one, or releases the
 * staged table when the push itself failed. */
inline sat_result_t shade_last_command(sat_result_t pushed, uint16_t grda) {
    if (pushed != SAT_OK) {
        --g_gouraud_count;
        return pushed;
    }
    Command& cmd = g_cmd_buffer[g_cmd_count - 1u];
    cmd.pmod = saturn::core::compose_gouraud_pmod(cmd.pmod);
    cmd.grda = grda;
    return SAT_OK;
}

}  // namespace

sat_result_t push_polygon_gouraud(const PolygonRequest& req, const uint16_t* gouraud) {
    SAT_TRY(saturn::core::validate_polygon_effects(req.color, req.flags));
    uint16_t grda = 0u;
    const sat_result_t st = stage_gouraud(gouraud, 4, &grda);
    if (st != SAT_OK) {
        return st;
    }
    return shade_last_command(push_polygon(req), grda);
}
sat_result_t push_distorted_sprite_gouraud(const DistortedSpriteRequest& req, const uint16_t* gouraud) {
    if(framebuffer_8bpp() || req.format!=SAT_VDP1_TEXTURE_LUT4)return SAT_ERR_UNSUPPORTED;
    uint16_t grda=0u;
    SAT_TRY(stage_gouraud(gouraud,4,&grda));
    return shade_last_command(push_distorted_sprite(req),grda);
}

sat_result_t push_polyline_gouraud(const PolygonRequest& req, const uint16_t* gouraud) {
    SAT_TRY(saturn::core::validate_polygon_effects(req.color, req.flags));
    uint16_t grda = 0u;
    const sat_result_t st = stage_gouraud(gouraud, 4, &grda);
    if (st != SAT_OK) {
        return st;
    }
    return shade_last_command(push_polyline(req), grda);
}

sat_result_t push_line_gouraud(const LineRequest& req, const uint16_t* gouraud) {
    SAT_TRY(saturn::core::validate_polygon_effects(req.color, req.flags));
    uint16_t grda = 0u;
    const sat_result_t st = stage_gouraud(gouraud, 2, &grda);
    if (st != SAT_OK) {
        return st;
    }
    return shade_last_command(push_line(req), grda);
}

namespace {

constexpr uint16_t kTvstatVblank = 0x0008u;

bool in_vblank() {
    return (vdp2::read_tvstat() & kTvstatVblank) != 0u;
}

/* kSwapPending: asks for the swap if the list has ended and this is a VBlank.
 * Called by the VBlank-IN handler, and polled by the waits below in case the
 * handler does not run (interrupts stopped). */
void request_swap() {
    FBCR = saturn::core::kVdp1FbcrManualChange;
    g_swap_vblank = g_vblank_ins;
    g_last_request_vblank = g_vblank_ins;
    g_have_last_request = true;
    g_swap_state = kSwapRequested;
    /* Register writes only (no DMA, no waits): safe in the VBlank-IN handler.
     * The VDP2 latches them at the end of this VBlank, with the new picture. */
    if (g_swap_commits_vdp2) vdp2::commit_layers();
    void (*const handler)(uint32_t, void*) = g_swap_handler;
    if (handler != nullptr) handler(g_list_serial, g_swap_user);
}

bool swap_interval_met() {
    return saturn::core::vdp1_swap_interval_met(
        g_last_request_vblank, g_vblank_ins, g_min_swap_fields, g_have_last_request);
}

void service_swap() {
    if (g_swap_state != kSwapPending || g_hold_pending_swap) return;
    if (!swap_interval_met()) return;
    if (!saturn::core::vdp1_swap_may_request(draw_end_seen(), in_vblank())) return;
    request_swap();
}

/* ON_SUBMIT: the last list's swap has happened (or none is outstanding), so
 * the back framebuffer is free for the next list. */
bool swap_settled() {
    switch (g_swap_state) {
    case kSwapPending:
        service_swap();
        return false;
    case kSwapRequested:
        if (saturn::core::vdp1_swap_done(g_swap_vblank, g_vblank_ins, in_vblank())) {
            g_swap_state = kSwapIdle;
            return true;
        }
        return false;
    default:
        return true;
    }
}

/* The last list reached its END command (draw_end_seen). A pending swap means "ended" once the end is seen, and a
 * requested or finished one means it was. */
bool list_ended() {
    if (!g_on_submit) return draw_end_seen();
    switch (g_swap_state) {
    case kSwapPending:
        service_swap();
        return g_swap_state != kSwapPending || draw_end_seen();
    default:
        return true;
    }
}

/* Spins until `done` holds, bounded: about `frames` display frames, or a
 * register-poll budget with an uncalibrated frame clock. */
template <typename Done>
bool spin_until(Done done, uint32_t frames) {
    const uint32_t frame_ticks = saturn::hal::scu::ticks_per_frame();
    if (frame_ticks != 0u) {
        const uint64_t start = saturn::hal::scu::elapsed_ticks();
        while (!done()) {
            if (saturn::hal::scu::elapsed_ticks() - start > frames * frame_ticks) return false;
        }
        return true;
    }
    for (uint32_t i = 0u; i < 0x100000u * frames; ++i) {
        if (done()) return true;
    }
    return false;
}

/* spin_until for the CPU waits on the VDP1, counted in the frame stats. */
template <typename Done>
bool wait_until(Done done, uint32_t frames) {
    if (done()) return true;
    ++g_draw_waits;
    if (spin_until(done, frames)) return true;
    ++g_draw_timeouts;
    return false;
}

/* PTMR is already 0, so nothing restarts the list: it is over once its END was fetched. */
bool settle_auto_plot() {
    if (!g_list_submitted) return true;
    return wait_until([] { return draw_end_seen(); }, 2u);
}

bool reclaim_settled() {
    if (!g_reclaim_pending) return true;
    if (!wait_until([] {
            const uint16_t at = copr();
            return at < g_reclaim_first || at >= g_reclaim_end;
        }, 2u)) return false;
    g_reclaim_pending = false;
    return true;
}

bool acquire_interlace_bank() {
    /* Before writing the inactive bank, allow the previous root jump to be consumed at a field start. The other
     * bank keeps rendering. */
    if (!g_list_submitted) return true;
    return wait_until([] {
        if (g_interlace_pending_base != 0u ||
            g_vblank_ins == g_interlace_publish_frame || in_vblank()) return false;
        /* A late draw may still be in the bank even after the field boundary.
         * Keep the whole command area reserved until COPR has left it. */
        const uint16_t at = copr();
        const uint32_t first = bank_base(g_interlace_bank) / 8u;
        return at < first || at >= first + kCommandAreaBytes / 8u;
    }, 4u);
}

}  // namespace

bool wait_draw_end() {
    if (!g_list_submitted) return true;
    return wait_until([] { return list_ended(); }, 2u);
}

bool needs_vblank_out() { return g_double_interlace; }

/* One-cycle swaps every field, right after this interrupt. FBCR changes here
 * and not at VBlank-IN: a long list still draws until the swap, and its last
 * commands would land on the other field's lines (VDP1 manual 4.2: write it
 * just after VBlank-OUT). By now TVSTAT.ODD names the field about to be shown;
 * the draw starting with it is shown in the next one. An odd field holds lines
 * 0, 2, 4... (VDP2 manual 2.5: VCT0 is 0 in it), which DIL = 0 draws. */
void on_vblank_out() {
    if (!g_double_interlace) return;
    const bool odd = (vdp2::read_tvstat() & 0x0002u) != 0u;
    g_shown_odd = odd;
    FBCR = static_cast<uint16_t>(0x0008u | (odd ? 0x0004u : 0u));
}

void on_vblank_in() {
    if (g_double_interlace) {
        /* The draw that starts at the coming swap is shown a field later: in
         * the same kind of field as the one that just ended. */
        const bool odd = g_shown_odd;
        if (g_interlace_show_due) {
            g_interlace_show_due = false;
            if (g_swap_commits_vdp2) vdp2::commit_layers();
        }
        /* Publish before the EVEN draw, retaining that scene for ODD too.
         * This prevents a weave pair from combining different pose lists. */
        const uint32_t base = g_interlace_pending_base;
        if (odd && base != 0u) {
            g_published_end = g_interlace_pending_end;
            publish_root(base);
            g_interlace_publish_frame = g_vblank_ins;
            g_interlace_pending_base = 0u;
            g_interlace_show_due = true;
        }
    }
    g_vblank_ins = g_vblank_ins + 1u;
    if (g_swap_state == kSwapPending) {
        /* A field held only by the pacing interval is on time, not late. */
        const bool due = swap_interval_met();
        service_swap();
        if (due && g_swap_state == kSwapPending) g_late_swaps = g_late_swaps + 1u;
    }
}

uint32_t late_swaps() { return g_late_swaps; }

void set_swap_handler(void (*handler)(uint32_t, void*), void* user) {
    g_swap_handler = nullptr;
    g_swap_user = user;
    g_swap_handler = handler;
}

uint32_t list_serial() { return g_list_serial; }

void set_min_swap_fields(uint8_t fields) { g_min_swap_fields = fields; }
uint8_t min_swap_fields() { return g_min_swap_fields; }
void set_swap_commits_vdp2(bool enable) {
    vdp2::defer_nbg_scroll(enable);
    g_swap_commits_vdp2 = enable;
}

/* ON_SUBMIT, right after the VBlank-IN wait: returns in the VBlank whose end
 * shows the last list, so VDP2 state written next appears with it. A list
 * still drawing at VBlank-IN gets its swap asked for here if it ends before
 * the VBlank does; otherwise at the next VBlank-IN (by the handler, or by this
 * poll with interrupts stopped). Bounded like the other VDP1 waits. */
void wait_swap_requested() {
    if (g_double_interlace) {
        /* Up to two fields to the pair boundary, and one more until the list is shown. */
        (void)wait_until([] { return g_interlace_pending_base == 0u && !g_interlace_show_due; }, 4u);
        return;
    }
    if (!g_on_submit || g_hold_pending_swap) return;
    for (uint32_t n = 0u; n < 4u + g_min_swap_fields && g_swap_state == kSwapPending; ++n) {
        (void)spin_until([] {
            service_swap();
            return g_swap_state != kSwapPending || !in_vblank();
        }, 1u);
        if (g_swap_state != kSwapPending) return;
        (void)spin_until([] { return g_swap_state != kSwapPending || in_vblank(); }, 2u);
    }
}

bool held_swap_pending() {
    return g_hold_pending_swap;
}

sat_result_t hold_next_swap() {
    if (!g_on_submit || g_double_interlace || framebuffer_8bpp() ||
        g_width != 320u || g_height != 224u) return SAT_ERR_UNSUPPORTED;
    if (!g_cmd_buffer || g_frame_submitted) return SAT_ERR_NOT_INITIALIZED;
    if (g_hold_pending_swap) return SAT_ERR_BUSY;
    g_hold_next_swap = true;
    return SAT_OK;
}

sat_result_t wait_held_draw(uint32_t serial) {
    if (!g_hold_pending_swap || serial != g_list_serial ||
        g_swap_state != kSwapPending) return SAT_ERR_INVALID_ARG;
    return wait_until([] { return draw_end_seen() && (vdp1_reg(0x10u) & 2u); }, 4u)
        ? SAT_OK : SAT_ERR_TIMEOUT;
}

sat_result_t present_held_swap(uint32_t serial) {
    if (!g_hold_pending_swap || serial != g_list_serial ||
        g_swap_state != kSwapPending) return SAT_ERR_INVALID_ARG;
    if (!in_vblank()) return SAT_ERR_BUSY;
    request_swap();
    g_hold_pending_swap = false;
    return SAT_OK;
}

sat_result_t wait_presented_swap(uint32_t serial) {
    if (serial != g_list_serial || g_hold_pending_swap) return SAT_ERR_INVALID_ARG;
    return wait_until([] { return swap_settled(); }, 4u) ? SAT_OK : SAT_ERR_TIMEOUT;
}

namespace {
constexpr uint16_t kAuxPolygon = 4u;
constexpr uint16_t kAuxReplace = 0x04c0u;

bool effect_command(const Command& command) {
    return command.ctrl == kAuxPolygon && command.pmod == 0x00c3u &&
        (command.colr & 0x8000u) != 0u;
}

bool mask_command(const Command& command) {
    if (command.ctrl == kAuxPolygon)
        return command.pmod == 0x00c0u || command.pmod == 0x00c4u;
    // Distorted INDEX8, end codes disabled, transparent pixels disabled.
    return (command.ctrl & 0xffcfu) == 2u && (command.pmod & 0xefffu) == 0x00e0u;
}

Command clip_command(uint16_t type, int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    Command command{};
    command.ctrl = type;
    command.xa = x0; command.ya = y0;
    command.xc = x1; command.yc = y1;
    return command;
}

Command erase_rect(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    Command command = clip_command(kAuxPolygon, x0, y0, x1, y1);
    command.pmod = kAuxReplace;
    command.xb = x1; command.yb = y0;
    command.xd = x0; command.yd = y1;
    return command;
}
}

sat_result_t append_effect_pass(const sat_vdp1_command_checkpoint_t& first,
    const sat_vdp1_command_checkpoint_t& last, const sat_fx_mask_t* masks, uint16_t mask_count,
    uint8_t& first_row, uint8_t& end_row) {
    if (!g_cmd_buffer || g_frame_submitted || !g_on_submit ||
        g_command_batch || first.frame_serial != g_frame_serial || last.frame_serial != g_frame_serial ||
        first.used > last.used || last.used > g_cmd_count || (mask_count && !masks))
        return SAT_ERR_INVALID_ARG;
    if (g_width != 320u || g_height != 224u || g_double_interlace || framebuffer_8bpp())
        return SAT_ERR_UNSUPPORTED;
    for (uint16_t i = 0; i < mask_count; ++i) {
        const auto& mask = masks[i];
        if (!mask.width || !mask.height || mask.x + mask.width > 320 ||
            mask.y + mask.height > 224) return SAT_ERR_INVALID_ARG;
    }
    uint16_t first_effect = last.used;
    int16_t min_y = 224, max_y = -224;
    for (uint16_t i = first.used; i < last.used; ++i) {
        const Command command = g_cmd_buffer[i];
        if (effect_command(command)) {
            if (first_effect == last.used) first_effect = i;
            const int16_t corners[] = {command.ya, command.yb, command.yc, command.yd};
            for (const int16_t y : corners) {
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        } else if (!mask_command(command)) {
            return SAT_ERR_UNSUPPORTED;
        }
    }
    if (first_effect == last.used) return SAT_ERR_NOT_FOUND;
    // Include one rasterization row past either edge of the projected bound.
    const int start = (min_y >> 1) + 55;
    const int end = (max_y >> 1) + 58;
    if (start >= 112 || end <= 0) return SAT_ERR_NOT_FOUND;
    const uint16_t overlay = g_overlay_pass ? 0 : g_overlay_reserved;
    if (static_cast<uint32_t>(g_cmd_count) + (last.used - first_effect) + mask_count + 8u + overlay > g_cmd_capacity)
        return SAT_ERR_CAPACITY;

    Command user_clip = clip_command(8u, 0, 0, 319, 223);
    for (uint16_t i = 0; i < g_cmd_count; ++i) {
        if (g_cmd_buffer[i].ctrl == 8u) user_clip = g_cmd_buffer[i];
    }
    g_cmd_buffer[g_cmd_count++] = clip_command(9u, 0, 0, 511, 255);
    g_cmd_buffer[g_cmd_count++] = clip_command(8u, 320, 0, 479, 111);
    g_cmd_buffer[g_cmd_count++] = clip_command(10u, 400, 56, 0, 0);
    g_cmd_buffer[g_cmd_count++] = erase_rect(-80, -56, 79, 55);
    for (uint16_t i = first_effect; i < last.used; ++i) {
        Command& original = g_cmd_buffer[i];
        Command effect{};
        effect.ctrl = kAuxPolygon;
        effect.pmod = kAuxReplace;
        if (effect_command(original)) {
            effect.colr = original.colr;
            original.ctrl |= 0x4000u; // Skip to the next command in the visible pass.
        }
        effect.xa = original.xa >> 1; effect.ya = original.ya >> 1;
        effect.xb = original.xb >> 1; effect.yb = original.yb >> 1;
        effect.xc = original.xc >> 1; effect.yc = original.yc >> 1;
        effect.xd = original.xd >> 1; effect.yd = original.yd >> 1;
        g_cmd_buffer[g_cmd_count++] = effect;
    }
    for (uint16_t i = 0; i < mask_count; ++i) {
        const auto& m = masks[i];
        g_cmd_buffer[g_cmd_count++] = erase_rect(m.x / 2 - 80, m.y / 2 - 56,
            (m.x + m.width - 1) / 2 - 80, (m.y + m.height - 1) / 2 - 56);
    }
    g_cmd_buffer[g_cmd_count++] = clip_command(10u, 160, 112, 0, 0);
    g_cmd_buffer[g_cmd_count++] = user_clip;
    g_cmd_buffer[g_cmd_count++] = clip_command(9u, 0, 0, 319, 223);
    first_row = static_cast<uint8_t>(start < 0 ? 0 : start);
    end_row = static_cast<uint8_t>(end > 112 ? 112 : end);
    return SAT_OK;
}

uint32_t draw_waits() { return g_draw_waits; }
uint32_t draw_timeouts() { return g_draw_timeouts; }
uint32_t frames_dropped() { return g_frames_dropped; }

void submit() {
#if SAT_NATIVE_SCENE_COMMANDS
    if(g_command_batch)return; /* never present an unpublished command span */
#endif
    if (g_cmd_buffer == nullptr) {
        return;
    }
    if (g_cmd_count >= g_cmd_capacity) {
        g_cmd_count = static_cast<uint16_t>(g_cmd_capacity - 1u);
    }

    /* The list is finished in the bank the frame built in, which the VDP1 does not read: no wait is needed for that. */
    Command& end = g_cmd_buffer[g_cmd_count++];
    end.ctrl = saturn::core::compose_polygon_ctrl(saturn::core::kVdp1CmdNormalSprite, true);
    end.link = 0;
    end.pmod = 0;
    end.colr = 0;
    end.srca = 0;
    end.size = 0;
    end.xa = 0;
    end.ya = 0;
    end.xb = 0;
    end.yb = 0;
    end.xc = 0;
    end.yc = 0;
    end.xd = 0;
    end.yd = 0;
    end.grda = 0;
    end.pad = 0;
    /* Reading the list's last command back makes sure its uncached stores have reached VRAM before the root names
     * the bank. */
    (void)*reinterpret_cast<volatile uint32_t*>(vram() + g_cmd_base + (g_cmd_count - 1u) * 32u);

    /* Bank ownership. The published bank is the one the root names and the VDP1 may read; the other is the CPU's.
     * ON_SUBMIT: the previous list is over, and its swap has happened, before the root moves: the wait is bounded and
     * on a timeout nothing is published, the frame is dropped and the next begin_frame builds in this same bank.
     * 1-cycle: the VDP1 starts the published list again at every field, so the root moves first and the bank the
     * CPU gets back is reclaimed by begin_frame, after the VDP1 has left it (reclaim_settled). */
    if (g_list_submitted && g_on_submit) {
        if (!wait_until([] { return list_ended() && swap_settled(); }, 4u)) {
            ++g_frames_dropped;
            g_frame_submitted = true;
            return;
        }
    }

    /* The list was built in its bank; nothing is copied. */
    if (g_double_interlace) {
        /* The VBlank handler publishes the bank at a pair boundary (on_vblank_in). SKIP ASSIGN reads no texture;
         * all later links target this bank. */
        g_interlace_pending_end = static_cast<uint16_t>((g_cmd_base + (g_cmd_count - 1u) * 32u) / 8u);
        /* The interrupt treats a nonzero base as the publication flag. */
        asm volatile("" ::: "memory");
        g_interlace_pending_base = g_cmd_base;
        g_interlace_bank ^= 1u;
    } else {
        if (g_list_submitted && !g_on_submit) {
            g_reclaim_first = static_cast<uint16_t>(bank_base(g_published_bank) / 8u);
            g_reclaim_end = g_published_end;
            g_reclaim_pending = true;
        }
        publish_root(g_cmd_base);
        g_published_bank = g_build_bank;
        g_published_end = static_cast<uint16_t>((g_cmd_base + (g_cmd_count - 1u) * 32u) / 8u);
    }

    g_frame_submitted=true;
    g_list_submitted=true;
    g_list_serial = g_list_serial + 1u;
    if (g_on_submit) {
        // Draw into the back framebuffer now; the VBlank-IN after the list's
        // END asks for the change (service_swap). The first list after 1-cycle
        // mode enters manual mode first, without a change: a change requested
        // with the list would stop it at the next field if it plots longer.
        if (!g_manual_mode) {
            FBCR = saturn::core::kVdp1FbcrManualHold;
            g_manual_mode = true;
        }
        PTMR = saturn::core::kVdp1PtmrPlotNow;
        g_hold_pending_swap = g_hold_next_swap;
        g_swap_state = kSwapPending;
    }
}


sat_result_t upload_palette(const uint16_t* palette_rgb555, uint16_t palette_index) {
    if (palette_rgb555 == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    const uint32_t base = static_cast<uint32_t>(palette_index) * 256u;
    /* 512 bytes of colour RAM: SCU-DMA when the palette is longword aligned. */
    return scu::dma::copy(const_cast<uint16_t*>(VDP2_CRAM) + base,
                          palette_rgb555, 256u * sizeof(uint16_t));
}

namespace {

sat_result_t validate_indexed8_transfer(
    const uint8_t* pixels, uint16_t width, uint16_t height, uint16_t pitch) {
    if (pixels == nullptr || width == 0u || height == 0u || pitch < width || (width & 7u) != 0u) {
        return SAT_ERR_INVALID_ARG;
    }
    if (width > 504u || height > 255u) return SAT_ERR_INVALID_ARG;
    return SAT_OK;
}

/* Pixel bytes are stored in memory order, which is what both the old 16-bit
 * packing and a DMA byte stream produce. A pitch equal to the width is one
 * contiguous block; otherwise one copy per row. */
sat_result_t write_indexed8_rows(
    uint32_t start, const uint8_t* pixels, uint16_t width, uint16_t height, uint16_t pitch) {
    uint8_t* const dst = vram() + start;
    if (pitch == width) {
        return scu::dma::copy(dst, pixels, static_cast<uint32_t>(width) * height);
    }
    for (uint16_t y = 0u; y < height; ++y) {
        SAT_TRY(scu::dma::copy(dst + static_cast<uint32_t>(y) * width,
                               pixels + static_cast<uint32_t>(y) * pitch, width));
    }
    return SAT_OK;
}

/* Takes `bytes` of texture VRAM. A span that was used before may still be read
 * by the command list the VDP1 is drawing, so a recycled one waits for the
 * drawing to finish before the caller overwrites it; fresh arena never waits. */
sat_result_t arena_take(uint32_t bytes, uint32_t align, uint32_t* out_start) {
    bool recycled = false;
    if (!g_texture_arena.alloc(bytes, align, out_start, &recycled)) return SAT_ERR_CAPACITY;
    if (recycled && !wait_draw_end()) {
        (void)g_texture_arena.free_block(*out_start, bytes);
        return SAT_ERR_BUSY;
    }
    return SAT_OK;
}

}  // namespace

sat_result_t upload_texture_indexed8_pitched(
    const uint8_t* pixels, uint16_t width, uint16_t height, uint16_t pitch, uint16_t* out_srca) {
    if (out_srca == nullptr) return SAT_ERR_INVALID_ARG;
    const sat_result_t st = validate_indexed8_transfer(pixels, width, height, pitch);
    if (st != SAT_OK) return st;
    const uint32_t size = static_cast<uint32_t>(width) * static_cast<uint32_t>(height);
    uint32_t start = 0u;
    SAT_TRY(arena_take(size, 8u, &start));
    /* A failed copy hands the span straight back: the caller sees an error and
     * never learns the address, so nothing else could free it. */
    const sat_result_t wr = write_indexed8_rows(start, pixels, width, height, pitch);
    if (wr != SAT_OK) {
        (void)g_texture_arena.free_block(start, size);
        return wr;
    }
    *out_srca = static_cast<uint16_t>(start >> 3u);
    return SAT_OK;
}

void release_texture_indexed8(uint16_t srca, uint16_t width, uint16_t height) {
    (void)g_texture_arena.free_block(
        static_cast<uint32_t>(srca) << 3u,
        static_cast<uint32_t>(width) * static_cast<uint32_t>(height));
}

sat_result_t reserve_texture_region(uint32_t bytes, uint32_t* out_offset) {
    if (out_offset == nullptr || bytes == 0u) return SAT_ERR_INVALID_ARG;
    uint32_t start = 0u;
    SAT_TRY(arena_take(bytes, 8u, &start));
    *out_offset = start;
    return SAT_OK;
}

uint32_t texture_arena_free_bytes() {
    return g_texture_arena.limit() - g_texture_arena.cursor();
}

volatile void* texture_region_address(uint32_t offset, uint32_t bytes) {
    if (bytes == 0u || offset < kTextureBase || offset + bytes > g_texture_arena.cursor() ||
        offset + bytes < offset) return nullptr;
    return vram() + offset;
}

sat_result_t write_texture_region(uint32_t offset, const void* src, uint32_t bytes) {
    if (src == nullptr || bytes == 0u) return SAT_ERR_INVALID_ARG;
    if (offset < kTextureBase || offset + bytes > g_texture_arena.cursor() || offset + bytes < offset) {
        return SAT_ERR_INVALID_ARG;
    }
    if (!wait_draw_end()) return SAT_ERR_TIMEOUT;
    return scu::dma::copy(vram() + offset, src, bytes);
}

sat_result_t upload_texture_indexed8(
    const uint8_t* pixels, uint16_t width, uint16_t height, uint16_t* out_srca) {
    return upload_texture_indexed8_pitched(pixels, width, height, width, out_srca);
}

sat_result_t upload_lut(const uint16_t* lut_rgb555, uint16_t* out_colr) {
    if (lut_rgb555 == nullptr || out_colr == nullptr) return SAT_ERR_INVALID_ARG;
    constexpr uint32_t kLutBytes = 32u;
    uint32_t start = 0u;
    SAT_TRY(arena_take(kLutBytes, kLutBytes, &start));
    for (uint32_t i = 0u; i < 16u; ++i) {
        vram16()[start / 2u + i] = lut_rgb555[i];
    }
    *out_colr = static_cast<uint16_t>(start >> 3u);
    return SAT_OK;
}

sat_result_t upload_texture_lut4(
    const uint8_t* pixels, uint16_t width, uint16_t height, uint16_t* out_srca) {
    if (out_srca == nullptr) return SAT_ERR_INVALID_ARG;
    /* Same geometry rules as INDEXED8, at half a byte per texel. */
    const sat_result_t st = validate_indexed8_transfer(pixels, width, height, width);
    if (st != SAT_OK) return st;
    const uint32_t size = static_cast<uint32_t>(width) * height / 2u;
    uint32_t start = 0u;
    SAT_TRY(arena_take(size, 8u, &start));
    const sat_result_t wr = write_indexed8_rows(
        start, pixels, static_cast<uint16_t>(width / 2u), height,
        static_cast<uint16_t>(width / 2u));
    if (wr != SAT_OK) {
        (void)g_texture_arena.free_block(start, size);
        return wr;
    }
    *out_srca = static_cast<uint16_t>(start >> 3u);
    return SAT_OK;
}

namespace {

/* The texture must lie wholly inside the arena this HAL has allocated. */
bool resident_texture(uint16_t srca, uint16_t width, uint16_t height) {
    const uint32_t start = static_cast<uint32_t>(srca) << 3u;
    const uint32_t size = static_cast<uint32_t>(width) * static_cast<uint32_t>(height);
    return start >= kTextureBase && start + size <= g_texture_arena.cursor() &&
           start + size <= kVramSize;
}

}  // namespace

sat_result_t check_texture_indexed8_update(
    uint16_t srca, uint16_t width, uint16_t height, uint16_t pitch) {
    // Any non-null pointer: the caller's pixels are checked where they are passed.
    static const uint8_t kProbe = 0u;
    const sat_result_t st = validate_indexed8_transfer(&kProbe, width, height, pitch);
    if (st != SAT_OK) return st;
    return resident_texture(srca, width, height) ? SAT_OK : SAT_ERR_INVALID_ARG;
}

sat_result_t check_texture_indexed8_rect(
    uint16_t srca, uint16_t texture_width, uint16_t texture_height, uint16_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height) {
    const sat_result_t st =
        check_texture_indexed8_update(srca, texture_width, texture_height, pitch);
    if (st != SAT_OK) return st;
    if (width == 0u || height == 0u ||
        static_cast<uint32_t>(x) + width > texture_width ||
        static_cast<uint32_t>(y) + height > texture_height)
        return SAT_ERR_INVALID_ARG;
    return SAT_OK;
}

sat_result_t update_texture_indexed8_pitched(
    uint16_t srca, const uint8_t* pixels, uint16_t width, uint16_t height, uint16_t pitch) {
    if (pixels == nullptr) return SAT_ERR_INVALID_ARG;
    const sat_result_t st = check_texture_indexed8_update(srca, width, height, pitch);
    if (st != SAT_OK) return st;
    return write_indexed8_rows(static_cast<uint32_t>(srca) << 3u, pixels, width, height, pitch);
}

/* INDEX8 patterns are byte-addressed but the VDP1 transfer uses 16-bit
 * writes. Round odd X bounds outward, retaining the adjacent source byte.
 * Validate the complete resident texture range before any VRAM write. */
sat_result_t update_texture_indexed8_rect(
    uint16_t srca, const uint8_t* pixels,
    uint16_t texture_width, uint16_t texture_height, uint16_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height) {
    if (pixels == nullptr) return SAT_ERR_INVALID_ARG;
    const sat_result_t st = check_texture_indexed8_rect(
        srca, texture_width, texture_height, pitch, x, y, width, height);
    if (st != SAT_OK) return st;
    const uint32_t start = static_cast<uint32_t>(srca) << 3u;

    const uint16_t first_x = static_cast<uint16_t>(x & ~1u);
    const uint16_t end_x = static_cast<uint16_t>(
        (static_cast<uint32_t>(x) + width + 1u) & ~1u);
    const uint32_t first_word = start / 2u;
    for (uint32_t row = y; row < static_cast<uint32_t>(y) + height; ++row) {
        const uint8_t* source = pixels + row * pitch;
        const uint32_t dst =
            first_word + (row * texture_width + first_x) / 2u;
        for (uint32_t col = first_x; col < end_x; col += 2u)
            vram16()[dst + (col - first_x) / 2u] =
                static_cast<uint16_t>(
                    (static_cast<uint16_t>(source[col]) << 8u) |
                     static_cast<uint16_t>(source[col + 1u]));
    }
    return SAT_OK;
}

#if SAT_PROFILE_METRICS
extern "C" uint32_t sat_vdp1_test_scene_command_hash(void) {
    return g_test_scene_command_hash;
}

extern "C" uint32_t sat_vdp1_test_scene_command_count(void) {
    return g_test_scene_command_count;
}

extern "C" uint32_t sat_vdp1_test_scene_command_capacity(void) {
    return g_cmd_capacity;
}

extern "C" uint32_t sat_vdp1_test_draw_waits(void) {
    return g_draw_waits;
}

extern "C" uint32_t sat_vdp1_test_draw_timeouts(void) {
    return g_draw_timeouts;
}

extern "C" uint32_t sat_vdp1_test_frames_dropped(void) {
    return g_frames_dropped;
}
#endif

}  // namespace saturn::hal::vdp1
