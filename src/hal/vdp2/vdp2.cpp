#include "src/hal/vdp2/vdp2.hpp"

#include "src/core/runtime/logic.hpp"
#include "src/hal/scu/dma.hpp"
#include "src/hal/vdp2/color_calc.hpp"
#include "src/hal/vdp2/rbg0_logic.hpp"
#include "src/hal/video_mode_logic.hpp"

namespace saturn::hal::vdp2 {

namespace {

constexpr uintptr_t kUncached = 0x20000000u;
constexpr uintptr_t kVdp2Base = 0x05F80000u;
constexpr uint16_t kTvmdDisp = 0x8000u;
constexpr uint16_t kTvmdBdclmd = 0x0100u;
constexpr uint16_t kTvstatVblank = 0x0008u;
constexpr uint16_t kNbg0MapPlaneAIndex = 0x003Bu;  // JoEngine-style NBG0 map base (MPABN0/MPCDN0 = 0x3B3B)
constexpr uint32_t kVdp2VramWordCapacity = (512u * 1024u) / 2u;
constexpr uint32_t kBackdropTableWordOffset = 0x3FFFFu;
/* VDP2 cycle pattern commands:
 * 0-7 = NBG0-NBG3 pattern/character reads
 * 8   = RBG0 parameter table read
 * 9   = RBG0 bitmap read (bitmap mode) / coefficient read (cell mode)
 * C   = Color RAM read
 * E   = CPU read/write
 * F   = No access
 */
uint16_t g_nbg0_map_plane_index = kNbg0MapPlaneAIndex;
uint16_t g_last_rbg0_bgon_written = 0x0000u;
uint16_t g_last_rbg0_ramctl_written = 0x0000u;
/* CRAM mode (RAMCTL CRMD, bits 13-12), owned here and put into every RAMCTL
 * write. The RAMCTL replays (RBG0's, the NBG0 text layout) used to carry their
 * own value, so a program that used neither switched from the init's mode 1 to
 * mode 0 at its first sat_vdp2_layers_commit(): CRAM banks 4-7 then wrapped to
 * 0-3. Mode 1 (2048 colours) unless set_cram_mode() says otherwise. */
uint16_t g_cram_mode_bits = 0x1000u;
uint16_t g_last_rbg0_chctlb_written = 0x0000u;
uint16_t g_last_rbg0_mpofr_written = 0x0000u;
uint16_t g_last_rbg0_rptau_written = 0x0000u;
uint16_t g_last_rbg0_rptal_written = 0x0000u;
uint16_t g_last_rbg0_rprctl_written = 0x0000u;
uint16_t g_last_rbg0_ktctl_written = 0x0000u;
uint16_t g_last_rbg0_rpmd_written = 0x0000u;
uint16_t g_last_rbg0_prir_written = 0x0000u;
uint16_t g_last_rbg0_bmpnb_written = 0x0000u;
uint16_t g_last_rbg0_plsz_written = 0x0000u;
uint16_t g_last_rbg0_cycle_a0l = 0xEEEEu;
uint16_t g_last_rbg0_cycle_a0u = 0xEEEEu;
uint16_t g_last_rbg0_cycle_a1l = 0xEEEEu;
uint16_t g_last_rbg0_cycle_a1u = 0xEEEEu;
uint16_t g_last_rbg0_cycle_b0l = 0xEEEEu;
uint16_t g_last_rbg0_cycle_b0u = 0xEEEEu;
uint16_t g_last_rbg0_cycle_b1l = 0xEEEEu;
uint16_t g_last_rbg0_cycle_b1u = 0xEEEEu;
uint8_t g_rbg0_bitmap_bank_mask = 0u;
uint8_t g_rbg0_parameter_bank = 0xFFu;
/* NBG0 register shadows.
 *
 * The VDP2 latches most of its configuration registers once per frame, so a
 * write that lands mid-frame -- which is every write a program makes outside
 * its VBlank handler -- may never reach the layer.  commit_rbg0_config()
 * already replays RBG0's registers for that reason; NBG0's were set once at
 * init time and never replayed, so on hardware (and on emulators that model
 * the latch) the sky layer of a program that sets up NBG0 right after
 * sat_init() could simply never appear.  Shadow them here and replay them
 * from commit_layers(), which is what sat_vdp2_layers_commit() has always
 * been documented to do. */
uint16_t g_last_nbg0_chctla_written = 0x0000u;
uint16_t g_last_nbg0_pncn0_written = 0x0000u;
uint16_t g_last_nbg0_plsz_written = 0x0000u;
uint16_t g_last_nbg0_mpofn_written = 0x0000u;
uint16_t g_last_nbg0_mpabn0_written = 0x0000u;
uint16_t g_last_nbg0_mpcdn0_written = 0x0000u;
uint16_t g_last_nbg0_prina_written = 0x0000u;
uint16_t g_last_nbg0_zmxin0_written = 0x0001u;
uint16_t g_last_nbg0_zmxdn0_written = 0x0000u;
uint16_t g_last_nbg0_zmyin0_written = 0x0001u;
uint16_t g_last_nbg0_zmydn0_written = 0x0000u;
uint16_t g_last_nbg0_scxin0_written = 0x0000u;
uint16_t g_last_nbg0_scxdn0_written = 0x0000u;
uint16_t g_last_nbg0_scyin0_written = 0x0000u;
uint16_t g_last_nbg0_scydn0_written = 0x0000u;
uint16_t g_last_prisa_written = 0x0606u;
/* Palette sprites with eight priority selectors (sprite type 1): PRISB-PRISD,
 * and the single-priority PRISA to go back to. */
bool g_palette_priorities = false;
uint16_t g_last_prisbcd_written[3] = {0u, 0u, 0u};
uint16_t g_prisa_before_palette_priorities = 0x0606u;
/* Their colour calculation by CRAM colour MSB, and its CCRSA/CCRSB words. */
bool g_palette_cc = false;
bool g_palette_window = false; /* type 3: colour bit 15 makes the sprite window */
uint16_t g_palette_cc_ratios[2] = {0u, 0u};
/* VDP2 sprite shadows: SDCTL targets, type-2 SPCTL and the two PRISA
 * selectors. Exclusive with the palette priority/window/CC state above. */
bool g_shadow_active = false;
uint8_t g_shadow_mode = 0u;
uint8_t g_shadow_targets = 0u;
bool g_shadow_transparent = false;
uint8_t g_shadow_priority = 7u;
uint16_t g_shadow_sdctl = 0u;
uint8_t g_sprite_priority = 6u; /* ordinary S0 selector, from sat_init */
/* CCCTL carries the screen-global CCMD bit (ratio vs add), which a frame's
 * draws claim; replayed with PRISA so a layers commit never loses it. */
uint16_t g_last_ccctl_written = 0x0000u;
/* Colour offset: CLOFEN, CLOFSL, then COAR/G/B and COBR/G/B. */
uint16_t g_last_color_offset_written[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
bool g_nbg0_configured = false;
/* Per-line raster tables (set_backdrop_lines, set_line_color_screen). */
bool g_back_lines = false;
uint32_t g_back_lines_word = 0u;
bool g_line_color = false;
uint32_t g_line_color_word = 0u;
uint16_t g_lncl_layers = 0u;
bool g_lncl_sprite = false; /* LNCLEN SPLCEN, set_line_color_sprite */
bool g_lncl_used = false;   /* write LNCLEN even once every bit is off again */
/* Hi-res sprite colour calculation (compose::HiresSpriteCc) and its CCRSA
 * S0CCRT ratio; replayed by commit_layers() with SPCTL, PRISA and CCCTL. */
uint8_t g_hires_sprite_cc = 0u;
uint8_t g_hires_sprite_ratio = 0u;
/* Composition: windows, mosaic and per-screen colour calculation. These are
 * write-only registers replayed by commit_layers() once anything sets them. */
bool g_compose_used = false;
compose::Window g_window[2];
bool g_window_on[2];
compose::ScreenWindow g_screen_window[compose::kScreenCount];
compose::ScreenWindow g_rotation_window;   /* where RBG0 draws image B (RPMD 3) */
uint8_t g_mosaic_w = 1u;
uint8_t g_mosaic_h = 1u;
uint8_t g_mosaic_mask = 0u;
uint16_t g_cc_layer_bits = 0u;
bool g_cc_add = false; /* CCMD from set_color_calc_add */
compose::ScreenRatios g_cc_ratios;
/* Special priority / special colour calculation (SFPRMD, SFCCMD, SFCODE,
 * SFSEL): owned once any setter succeeds, then replayed each frame. */
bool g_special_used = false;
uint16_t g_sfprmd = 0u;
uint16_t g_sfccmd = 0u;
uint16_t g_sfcode = 0u;
uint16_t g_sfsel = 0u;
/* Extended colour calculation (EXCCEN) and hardware blur (BOKEN/BOKN): the
 * two mutually exclusive CCCTL extras, kept by the pure CcctlExtras policy. */
compose::CcctlExtras g_cc_extras = {};
/* Hi-res (640/704 wide) state: the VDP1 framebuffer is 8 bits/pixel, which
 * VDP2 must read as sprite type C, and its codes index one 256-colour CRAM
 * bank chosen by CRAOFB. Both are replayed by commit_layers(). */
bool g_hires = false;
/* The VDP1 framebuffer is 8 bits/pixel rotation mode: sprites are palette codes (type C), as in hi-res. */
bool g_sprite_fb8 = false;
/* CRAM banks per screen (set_cram_bank, and the hi-res sprite bank); replayed
 * by commit_layers() once set, or in hi-res. */
compose::CramBanks g_cram_banks = {0u, 0u};
bool g_cram_banks_used = false;

bool hires_sprite_cc_on() {
    return g_hires && g_hires_sprite_cc != compose::kHiresSpriteCcOff;
}

/* CCCTL: the sprite module's word, the per-screen enables, the palette
 * (or hi-res) sprites' bit, CCMD, and the EXCCEN/BOKEN extras. The extras are
 * mutually exclusive by construction (p12_14 ignores EXCCEN while BOKEN is 1),
 * so the word never carries both. */
uint16_t ccctl_value() {
    return static_cast<uint16_t>(g_last_ccctl_written | g_cc_layer_bits |
                                 ((g_palette_cc || hires_sprite_cc_on()) ? compose::kCcctlSprite : 0u) |
                                 (g_cc_add ? compose::kCcctlAdd : 0u) |
                                 compose::extras_word(g_cc_extras));
}

/* PRISA as written: the recorded sprite priority, split by code bit 7 while
 * hi-res colour calculation lights codes 128-255 only. */
uint16_t prisa_value() {
    return g_hires ? compose::hires_sprite_prisa(g_last_prisa_written, g_hires_sprite_cc)
                   : g_last_prisa_written;
}

/* VDP2 control registers are WRITE-ONLY on hardware. Only TVSTAT, VRSIZE,
 * HCNT and VCNT can be read back; everything else returns 0 (mednafen) or
 * open bus. Ymir happens to return the last written value, which hid every
 * read-modify-write in this file: `TVMD = TVMD | BDCLMD` switched the display
 * OFF on mednafen, and `BGON = compose(BGON, ...)` from RBG0 init turned NBG0
 * off. So every register access goes through a shadow: writes update both the
 * shadow and the hardware, reads return the shadow -- except for the few
 * registers that are genuinely readable. .bss, so no static constructor. */
constexpr uint32_t kVdp2RegisterWords = 0x120u / 2u;
uint16_t g_reg_shadow[kVdp2RegisterWords];

class RegRef {
public:
    explicit RegRef(uint32_t offset) : offset_(offset) {}

    RegRef& operator=(uint16_t value) {
        g_reg_shadow[offset_ >> 1u] = value;
        hw() = value;
        return *this;
    }

    RegRef& operator=(const RegRef& other) {
        return *this = static_cast<uint16_t>(other);
    }

    operator uint16_t() const {
        switch (offset_) {
        case 0x004u:  // TVSTAT
        case 0x006u:  // VRSIZE
        case 0x008u:  // HCNT
        case 0x00Au:  // VCNT
            return hw();
        default:
            return g_reg_shadow[offset_ >> 1u];
        }
    }

private:
    volatile uint16_t& hw() const {
        return *reinterpret_cast<volatile uint16_t*>(kUncached | (kVdp2Base + offset_));
    }

    uint32_t offset_;
};

template <uint32_t Offset>
RegRef reg() {
    return RegRef(Offset);
}

/* The register names below are macros, not reference variables, and that is
 * deliberate.
 *
 * `volatile uint16_t& TVMD = reg<0x000>();` at namespace scope looks cleaner
 * but is DYNAMICALLY initialized: a reinterpret_cast is never a constant
 * expression, so the compiler allocates a pointer in .bss and emits a static
 * constructor to fill it. This build never runs static constructors -- crt0.s
 * jumps straight to _main and the linker script has no .init_array pass -- so
 * those pointers stay null and every access silently reads or writes address
 * zero.
 *
 * That failure is nearly invisible: writes are swallowed, and reads return a
 * constant, so TVSTAT polling never observes the VBLANK bit change and every
 * frame burns the full 2,000,000-spin timeout in scu::wait_vblank -- the whole
 * program runs roughly 85x too slow while still looking like it works.
 * GCC happens to constant-fold most of these references at -O2, which is why
 * only some of them were ever broken; a macro does not depend on that luck.
 *
 * tools/check_no_static_ctors.py fails the build if any static constructor
 * survives, so this cannot regress silently.
 */

/* These are macros rather than reference variables on purpose: a reference or
 * pointer bound to a reinterpret_cast is dynamically initialized, and this
 * build runs no static constructors (crt0.s calls _main directly and the
 * linker script has no .init_array pass). GCC constant-folds most of them at
 * -O2, but the ones it does not silently become null and every access reads or
 * writes address zero. See the long explanation in src/hal/vdp2/vdp2.cpp and the
 * build-time guard in tools/check_no_static_ctors.py. */
#define VDP2_VRAM_16 (reinterpret_cast<volatile uint16_t*>(kUncached | 0x05E00000u))
#define VDP2_CRAM_16 (reinterpret_cast<volatile uint16_t*>(kUncached | 0x05F00000u))
#define TVMD reg<0x000>()
#define TVSTAT reg<0x004>()
#define VRSIZE reg<0x006>()
#define RAMCTL reg<0x00E>()
#define CYCA0L reg<0x010>()

inline uint16_t with_cram_mode(uint16_t ramctl) {
    return static_cast<uint16_t>((ramctl & 0xCFFFu) | g_cram_mode_bits);
}
#define CYCA0U reg<0x012>()
#define CYCA1L reg<0x014>()
#define CYCA1U reg<0x016>()
#define CYCB0L reg<0x018>()
#define CYCB0U reg<0x01A>()
#define CYCB1L reg<0x01C>()
#define CYCB1U reg<0x01E>()
#define BGON reg<0x020>()
#define CHCTLA reg<0x028>()
#define PNCN0 reg<0x030>()
#define PLSZ reg<0x03A>()
#define MPOFN reg<0x03C>()
#define MPOFR reg<0x03E>()
#define MPABN0 reg<0x040>()
#define MPCDN0 reg<0x042>()
#define SCXIN0 reg<0x070>()
#define SCXDN0 reg<0x072>()
#define SCYIN0 reg<0x074>()
#define SCYDN0 reg<0x076>()
#define ZMXIN0 reg<0x078>()
#define ZMXDN0 reg<0x07A>()
#define ZMYIN0 reg<0x07C>()
#define ZMYDN0 reg<0x07E>()
#define BKTAU reg<0x0AC>()
#define BKTAL reg<0x0AE>()
#define PRISA reg<0x0F0>()
#define SPCTL reg<0x0E0>()
#define SDCTL reg<0x0E2>()
#define CRAOFA reg<0x0E4>()
#define CRAOFB reg<0x0E6>()
#define PRISB reg<0x0F2>()
#define PRISC reg<0x0F4>()
#define PRISD reg<0x0F6>()
#define PRINA reg<0x0F8>()

/* Colour-operation registers. The library does not use any of them, which is
 * exactly why they have to be written: the BIOS leaves its own splash-screen
 * settings behind, and anything still enabled here silently transforms every
 * pixel the program draws. See reset_color_ops(). */
#define SFSEL  reg<0x024>()
#define SFCODE reg<0x026>()
#define CCCTL  reg<0x0EC>()
#define SFPRMD reg<0x0EA>()
#define SFCCMD reg<0x0EE>()
#define CCRSA  reg<0x100>()
#define CCRSB  reg<0x102>()
#define CLOFEN reg<0x110>()
#define CLOFSL reg<0x112>()
#define COAR   reg<0x114>()
#define COAG   reg<0x116>()
#define COAB   reg<0x118>()
#define COBR   reg<0x11A>()
#define COBG   reg<0x11C>()
#define COBB   reg<0x11E>()
inline uint16_t to_scroll_fraction(uint16_t fraction) {
    if (fraction <= 0x00FFu) {
        return static_cast<uint16_t>(fraction << 8u);
    }
    return static_cast<uint16_t>(fraction & 0xFF00u);
}

inline void set_backdrop_table_word_offset(uint32_t word_offset) {
    const uint32_t bkta = word_offset & 0x0007FFFFu;
    BKTAU = static_cast<uint16_t>((bkta >> 16u) & 0x0007u);  // BKCLMD=0 (single color)
    BKTAL = static_cast<uint16_t>(bkta & 0xFFFFu);
}

inline void set_vram_cycle_pattern(uint16_t bank_id, uint16_t low_pattern, uint16_t high_pattern) {
    switch (bank_id & 0x0003u) {
    case 0u:
        CYCA0L = low_pattern;
        CYCA0U = high_pattern;
        g_last_rbg0_cycle_a0l = low_pattern;
        g_last_rbg0_cycle_a0u = high_pattern;
        break;
    case 1u:
        CYCA1L = low_pattern;
        CYCA1U = high_pattern;
        g_last_rbg0_cycle_a1l = low_pattern;
        g_last_rbg0_cycle_a1u = high_pattern;
        break;
    case 2u:
        CYCB0L = low_pattern;
        CYCB0U = high_pattern;
        g_last_rbg0_cycle_b0l = low_pattern;
        g_last_rbg0_cycle_b0u = high_pattern;
        break;
    case 3u:
        CYCB1L = low_pattern;
        CYCB1U = high_pattern;
        g_last_rbg0_cycle_b1l = low_pattern;
        g_last_rbg0_cycle_b1u = high_pattern;
        break;
    default:
        break;
    }
}

constexpr double kPi = 3.141592653589793238462643383279502884;

inline double wrap_degrees(double degrees) {
    while (degrees > 180.0) {
        degrees -= 360.0;
    }
    while (degrees < -180.0) {
        degrees += 360.0;
    }
    return degrees;
}

inline void sincos_degrees(int32_t angle_deg, double& out_sin, double& out_cos) {
    double degrees = wrap_degrees(static_cast<double>(angle_deg));
    double sign_s = 1.0;
    double sign_c = 1.0;

    if (degrees > 90.0) {
        degrees = 180.0 - degrees;
        sign_c = -1.0;
    } else if (degrees < -90.0) {
        degrees = 180.0 + degrees;
        sign_s = -1.0;
        sign_c = -1.0;
    }

    const double radians = degrees * (kPi / 180.0);
    const double r2 = radians * radians;
    const double r4 = r2 * r2;
    const double r6 = r4 * r2;
    const double r8 = r4 * r4;

    const double sin_approx = radians * (1.0 - (r2 / 6.0) + (r4 / 120.0) - (r6 / 5040.0));
    const double cos_approx = 1.0 - (r2 / 2.0) + (r4 / 24.0) - (r6 / 720.0) + (r8 / 40320.0);

    out_sin = sign_s * sin_approx;
    out_cos = sign_c * cos_approx;
}

inline int32_t fx16_from_double(double value) {
    const double scaled = value * 65536.0;
    return static_cast<int32_t>(scaled >= 0.0 ? (scaled + 0.5) : (scaled - 0.5));
}

inline void write_fx16_pair(volatile uint16_t* vram, uint32_t word_offset, double value) {
    const uint32_t bits = static_cast<uint32_t>(fx16_from_double(value));
    vram[word_offset + 0u] = static_cast<uint16_t>((bits >> 16u) & 0xFFFFu);
    vram[word_offset + 1u] = static_cast<uint16_t>(bits & 0xFFFFu);
}

}  // namespace

/* Puts VDP2 colour calculation and colour offset into a known, neutral state.
 *
 * These registers survive across a soft boot, and the BIOS uses them for its
 * own start-up screen. Whatever it leaves enabled keeps applying to every
 * layer the program draws afterwards, so without this the picture's brightness
 * depends on what ran before -- observed as a colour offset near -223 on every
 * channel, which turned a bright blue maze (r=40 g=64 b=248) into (0, 0, 25):
 * recognisable in shape, almost black on screen, and easy to misread as a
 * palette or draw bug rather than a leftover register.
 */
void reset_color_ops() {
    CCCTL = 0x0000u;   /* no colour calculation on any layer */
    g_last_ccctl_written = 0x0000u;
    for (uint16_t& word : g_last_color_offset_written) word = 0u;
    /* Special priority / colour calculation: clear the BIOS leftovers and
     * release ownership until a program asks for one of the modes. */
    SFSEL = 0x0000u;
    SFCODE = 0x0000u;
    SFPRMD = 0x0000u;
    SFCCMD = 0x0000u;
    g_sfprmd = g_sfccmd = g_sfcode = g_sfsel = 0u;
    g_special_used = false;
    /* Sprite shadows: SDCTL is write-only and cleared by reset too. */
    SDCTL = 0x0000u;
    g_shadow_active = false;
    g_shadow_mode = 0u;
    g_shadow_targets = 0u;
    g_shadow_transparent = false;
    g_shadow_priority = 7u;
    g_shadow_sdctl = 0u;
    CLOFEN = 0x0000u;  /* colour offset disabled for every layer */
    CLOFSL = 0x0000u;  /* ... and both offset registers select A */
    COAR = 0x0000u;
    COAG = 0x0000u;
    COAB = 0x0000u;
    COBR = 0x0000u;
    COBG = 0x0000u;
    COBB = 0x0000u;
    /* Windows, mosaic and per-screen ratios: the BIOS may leave them set too. */
    g_compose_used = false;
    for (bool& on : g_window_on) on = false;
    for (compose::ScreenWindow& s : g_screen_window) s = compose::ScreenWindow{};
    g_rotation_window = compose::ScreenWindow{};
    g_mosaic_w = g_mosaic_h = 1u;
    g_mosaic_mask = 0u;
    g_cc_layer_bits = 0u;
    g_cc_add = false;
    g_cc_ratios = compose::ScreenRatios{};
    g_cc_extras = compose::CcctlExtras{};
    g_hires_sprite_cc = compose::kHiresSpriteCcOff;
    g_hires_sprite_ratio = 0u;
    g_lncl_sprite = false;
    /* The scroll screens' CRAM banks; the sprite bank stays (hi-res owns it). */
    g_cram_banks = compose::with_cram_bank(compose::CramBanks{0u, g_cram_banks.craofb}, 4u, 0u);
    g_cram_banks_used = false;
    CRAOFA = 0x0000u;
    reg<0x0D0>() = 0x0000u;
    reg<0x0D2>() = 0x0000u;
    reg<0x0D4>() = 0x0000u;
    reg<0x0D6>() = 0x0000u;
    reg<0x0D8>() = 0x0000u;
    reg<0x0DC>() = 0x0000u;
    reg<0x022>() = 0x0000u;
    reg<0x108>() = 0x0000u;
    reg<0x10A>() = 0x0000u;
    reg<0x10C>() = 0x0000u;
    reg<0x10E>() = 0x0000u;
}

void init_ntsc_320x224() {
    TVMD = 0x0000;
    g_nbg0_configured = false;
    g_rbg0_bitmap_bank_mask = 0u;
    g_rbg0_parameter_bank = 0xFFu;
    VRSIZE = 0x0000;
    /* Mirror the JoEngine baseline VDP2 setup for NBG0 cell format.
     * This keeps the register state consistent with the working benchmark.
     */
    g_cram_mode_bits = 0x1000u;
    RAMCTL = with_cram_mode(0x0327u);

    CYCA0L = 0x5555u;
    CYCA0U = 0xFEEEu;
    CYCA1L = 0x5555u;
    CYCA1U = 0xFEEEu;
    CYCB0L = 0xFFFFu;
    CYCB0U = 0xEEEEu;
    CYCB1L = 0x044Fu;
    CYCB1U = 0xEEEEu;

    BGON = 0x0000;
    CHCTLA = 0x3210u;
    g_last_nbg0_chctla_written = 0x3210u;
    PNCN0 = 0x800Cu;  // 1-word pattern name + 12-bit character number
    g_last_nbg0_pncn0_written = 0x800Cu;
    PLSZ = 0x0000u;
    g_last_nbg0_plsz_written = 0x0000u;
    MPOFN = 0x0000u;
    g_last_nbg0_mpofn_written = 0x0000u;
    set_nbg0_map_plane_index(kNbg0MapPlaneAIndex);

    SCXIN0 = 0x0000;
    SCXDN0 = 0x0000;
    SCYIN0 = 0x0000;
    SCYDN0 = 0x0000;
    g_last_nbg0_scxin0_written = 0x0000u;
    g_last_nbg0_scxdn0_written = 0x0000u;
    g_last_nbg0_scyin0_written = 0x0000u;
    g_last_nbg0_scydn0_written = 0x0000u;
    ZMXIN0 = 0x0001;
    ZMXDN0 = 0x0000;
    ZMYIN0 = 0x0001;
    ZMYDN0 = 0x0000;
    g_last_nbg0_zmxin0_written = 0x0001u;
    g_last_nbg0_zmxdn0_written = 0x0000u;
    g_last_nbg0_zmyin0_written = 0x0001u;
    g_last_nbg0_zmydn0_written = 0x0000u;

    PRISA = 0x0606;
    g_last_prisa_written = 0x0606u;
    g_sprite_priority = 6u;
    PRINA = static_cast<uint16_t>((PRINA & 0xFFF8u) | 0x0001u);
    g_last_nbg0_prina_written = PRINA;
    /* sat_exec clears VDP2, so the BIOS's value cannot be assumed here. */
    SPCTL = sprite_type_bits();

    reset_color_ops();

    set_backdrop_color(0x0000);
    TVMD = static_cast<uint16_t>(kTvmdDisp | kTvmdBdclmd);
}

namespace {

uint16_t g_video_height = 224u;
uint8_t g_video_interlace = SAT_VIDEO_INTERLACE_NONE;

}  // namespace

void set_video_mode(uint16_t width, uint16_t height, uint8_t interlace) {
    g_video_height = height;
    g_video_interlace = interlace;
    const uint16_t mode = saturn::hal::video_mode::mode_bits(width, height, interlace);
    const bool was_hires = g_hires;
    g_hires = saturn::hal::video_mode::hreso_bits(width) >= 2u;
    TVMD = static_cast<uint16_t>((TVMD & 0xFF00u) | mode);
    /* Only hi-res needs a different sprite format. At 320/352 the library
     * has never written SPCTL/CRAOFB at init; writing SPCTL = 0 there would
     * switch sprite data to palette-only and turn every RGB colour black. */
    if (g_hires) {
        SPCTL = sprite_type_bits();
        CRAOFB = g_cram_banks.craofb;
    } else if (was_hires) {
        /* Back from hi-res: undo the writes above. */
        SPCTL = sprite_type_bits();
        CRAOFB = g_sprite_fb8 ? g_cram_banks.craofb : 0u;
    }
}

uint16_t read_tvmd() {
    return TVMD;
}

void set_horizontal_resolution(uint16_t width) {
    /* Kept for callers that switch 320/352/640/704 after init; the vertical
     * mode and interlace setting of the resolved video mode stay as they are. */
    set_video_mode(width, g_video_height, g_video_interlace);
}

bool hires() {
    return g_hires;
}

bool sprite_8bit() {
    return g_hires || g_sprite_fb8;
}

void set_sprite_fb8(bool on) {
    g_sprite_fb8 = on;
    SPCTL = sprite_type_bits();
    if (on) CRAOFB = g_cram_banks.craofb;
}

uint16_t sprite_type_bits() {
    /* Type C: all 8 framebuffer bits are dot colour (bit 7 doubles as the
     * priority-register select, and PRISA gives both registers the same
     * priority), so a hi-res sprite can use palette codes 0-255. Otherwise
     * type 0 with SPCLMD set: palette and RGB pixels mixed, as the BIOS
     * leaves it (SPCTL = 0 would drop every RGB pixel). */
    if (g_hires || g_sprite_fb8) return compose::hires_sprite_spctl(g_last_prisa_written, g_hires_sprite_cc);
    if (g_shadow_active) return sprite_shadow::kType2Spctl;
    /* Type 1, palette dots only: bits 15-13 select PRISA-PRISD's eight priorities. */
    return g_palette_priorities ? compose::palette_sprite_spctl(g_palette_cc, g_palette_window) : 0x0020u;
}

void set_sprite_palette_color_calc(const uint8_t* ratio) {
    g_palette_cc = ratio != nullptr;
    if (g_palette_cc) {
        g_palette_cc_ratios[0] = compose::ratio_word(ratio[0], ratio[1]);
        g_palette_cc_ratios[1] = compose::ratio_word(ratio[2], ratio[3]);
        CCRSA = g_palette_cc_ratios[0];
        CCRSB = g_palette_cc_ratios[1];
    }
    SPCTL = sprite_type_bits();
    CCCTL = ccctl_value();
}

bool palette_color_calc_active() {
    return g_palette_cc;
}

void set_sprite_palette_window(bool enabled) {
    g_palette_window = enabled;
    SPCTL = sprite_type_bits();
    g_compose_used = true;
    commit_compose();
}

bool palette_window_active() {
    return g_palette_window;
}

void set_sprite_palette_priorities(const uint8_t* priority) {
    if (priority == nullptr) {
        if (!g_palette_priorities) return;
        g_palette_priorities = false;
        g_palette_cc = false;
        if (g_palette_window) {
            g_palette_window = false;
            g_compose_used = true;
            commit_compose();
        }
        CCCTL = ccctl_value();
        g_last_prisa_written = g_prisa_before_palette_priorities;
        for (uint16_t& w : g_last_prisbcd_written) w = 0u;
    } else {
        if (!g_palette_priorities) g_prisa_before_palette_priorities = g_last_prisa_written;
        g_palette_priorities = true;
        g_last_prisa_written = static_cast<uint16_t>((priority[0] & 7u) | ((priority[1] & 7u) << 8u));
        for (uint32_t i = 0u; i < 3u; ++i) {
            g_last_prisbcd_written[i] = static_cast<uint16_t>(
                (priority[2u + 2u * i] & 7u) | ((priority[3u + 2u * i] & 7u) << 8u));
        }
    }
    SPCTL = sprite_type_bits();
    PRISA = g_last_prisa_written;
    PRISB = g_last_prisbcd_written[0];
    PRISC = g_last_prisbcd_written[1];
    PRISD = g_last_prisbcd_written[2];
}

bool palette_priorities_active() {
    return g_palette_priorities;
}

void set_sprite_palette_bank(uint8_t bank) {
    g_cram_banks = compose::with_cram_bank(g_cram_banks, 5u, bank);
    CRAOFB = g_cram_banks.craofb;
}

void set_cram_bank(uint8_t screen, uint8_t bank) {
    g_cram_banks = compose::with_cram_bank(g_cram_banks, screen, bank);
    g_cram_banks_used = true;
}

void write_cram_banks() {
    CRAOFA = g_cram_banks.craofa;
    CRAOFB = g_cram_banks.craofb;
}

uint16_t read_tvstat() {
    return TVSTAT;
}

void configure_nbg0_character(CharacterSize char_size, ColorMode color_mode) {
    uint16_t value = 0x3200u;
    const uint16_t mode = static_cast<uint16_t>(color_mode) & 0x0007u;
    value = static_cast<uint16_t>(value | static_cast<uint16_t>(mode << 4u));
    if (char_size == CHAR_SIZE_2x2) {
        value = static_cast<uint16_t>(value | 0x0001u);
    }
    CHCTLA = value;
    g_last_nbg0_chctla_written = value;
}

void configure_nbg0_text_layout() {
    /* Character data and the map live in B1.  Do not reset A0/A1 here: they
     * may already be feeding an RBG0 ground plane. */
    RAMCTL = with_cram_mode(static_cast<uint16_t>(RAMCTL | 0x0327u));
    g_nbg0_configured = true;
    g_last_rbg0_ramctl_written = RAMCTL;
    CYCB1L = 0x044Fu;
    CYCB1U = 0xEEEEu;
    g_last_rbg0_cycle_b1l = 0x044Fu;
    g_last_rbg0_cycle_b1u = 0xEEEEu;

    /* CHCTLA is set by configure_nbg0_character() - do not overwrite */
    PNCN0 = 0xC00Cu;   /* 1-word pattern name + 12-bit char number, cell base in B1 */
    g_last_nbg0_pncn0_written = 0xC00Cu;
    PLSZ = static_cast<uint16_t>(PLSZ & 0xFFFCu);
    g_last_nbg0_plsz_written = PLSZ;
    MPOFN = static_cast<uint16_t>(MPOFN & 0xFFF8u);
    g_last_nbg0_mpofn_written = MPOFN;
    set_nbg0_map_plane_index(g_nbg0_map_plane_index);

    set_nbg0_scroll(0u, 0u, 0u, 0u);
    ZMXIN0 = 0x0001;
    ZMXDN0 = 0x0000;
    ZMYIN0 = 0x0001;
    ZMYDN0 = 0x0000;
    g_last_nbg0_zmxin0_written = 0x0001u;
    g_last_nbg0_zmxdn0_written = 0x0000u;
    g_last_nbg0_zmyin0_written = 0x0001u;
    g_last_nbg0_zmydn0_written = 0x0000u;

    set_nbg0_priority(7u);
}

/* Palette number bits 6-4, supplied as pattern-name auxiliary data in PNCN0
 * bits 7-5 (N0SPLT6..4).
 *
 * This is the ONLY way an NBG0 in 256-colour mode can pick a CRAM bank. The
 * colour RAM address is then bits 10-8 = palette number 6-4 and bits 7-0 =
 * the dot code (VDP2 manual 4.6, "Number of character colors: 256 colors"),
 * so palette number bits 3-0 -- the ones a 1-word pattern name carries in its
 * top nibble -- are not part of the address at all. Putting the bank there,
 * which is what this library used to do, selects nothing: every layer reads
 * CRAM bank 0 whatever it asked for. */
void set_nbg0_supplementary_palette(uint8_t palette) {
    const uint16_t value = static_cast<uint16_t>(
        (PNCN0 & 0xFF1Fu) | static_cast<uint16_t>((palette & 0x07u) << 5u));
    PNCN0 = value;
    g_last_nbg0_pncn0_written = value;
}

void set_nbg0_map_plane_index(uint16_t plane_index) {
    const uint16_t clamped = static_cast<uint16_t>(plane_index & 0x003Fu);
    g_nbg0_map_plane_index = clamped;
    const uint16_t packed = static_cast<uint16_t>((clamped << 8u) | clamped);
    MPABN0 = packed;
    MPCDN0 = packed;
    g_last_nbg0_mpabn0_written = packed;
    g_last_nbg0_mpcdn0_written = packed;
}

uint16_t nbg0_map_plane_index() {
    return g_nbg0_map_plane_index;
}

void set_nbg0_transparent_code_enabled(bool enabled) {
    uint16_t value = BGON;
    if (enabled) {
        value = static_cast<uint16_t>(value & static_cast<uint16_t>(~0x0100u));
    } else {
        value = static_cast<uint16_t>(value | 0x0100u);
    }
    BGON = value;
    g_last_rbg0_bgon_written = value;
}

void set_nbg0_scroll(uint16_t x_integer, uint16_t x_fraction, uint16_t y_integer, uint16_t y_fraction) {
    SCXIN0 = static_cast<uint16_t>(x_integer & 0x07FFu);
    SCXDN0 = to_scroll_fraction(x_fraction);
    SCYIN0 = static_cast<uint16_t>(y_integer & 0x07FFu);
    SCYDN0 = to_scroll_fraction(y_fraction);
    g_last_nbg0_scxin0_written = SCXIN0;
    g_last_nbg0_scxdn0_written = SCXDN0;
    g_last_nbg0_scyin0_written = SCYIN0;
    g_last_nbg0_scydn0_written = SCYDN0;
}

void enable_nbg0(bool enable) {
    uint16_t value = BGON;
    if (enable) {
        value = static_cast<uint16_t>(value | 0x0001u);
    } else {
        value = static_cast<uint16_t>(value & static_cast<uint16_t>(~0x0001u));
    }
    BGON = value;
    g_last_rbg0_bgon_written = value;
}

void upload_palette(const uint16_t* palette_rgb555, uint16_t count, uint16_t offset) {
    if (palette_rgb555 == nullptr || count == 0u) {
        return;
    }
    for (uint16_t i = 0; i < count; ++i) {
        VDP2_CRAM_16[static_cast<uint32_t>(offset) + i] = palette_rgb555[i];
    }
}

void upload_palette_4(const uint16_t palette_rgb555[4], uint16_t offset) {
    upload_palette(palette_rgb555, 4, offset);
}

void upload_palette_16(const uint16_t palette_rgb555[16], uint16_t offset) {
    upload_palette(palette_rgb555, 16, offset);
}

namespace {

/* Upper bound on polling spins for the VBlank level changes below.
 *
 * These waits are level-triggered on TVSTAT.VBLANK. If the VDP2 CRTC is not
 * advancing the vertical phase (display off, or an emulator/host that does not
 * toggle the flag), an unbounded wait traps the caller forever and the whole
 * application appears frozen - no input, no rendering, no HUD updates.
 *
 * scu::wait_vblank() already bounds its poll for exactly this reason; these
 * helpers must do the same so that any caller degrades into a slow frame
 * instead of a hard hang.
 */
constexpr uint32_t kMaxVblankSpins = 2000000u;

/* Waits for TVSTAT.VBLANK to reach `level`, giving up after kMaxVblankSpins. */
void wait_vblank_level(uint16_t level) {
    uint32_t spin = 0;
    while (static_cast<uint16_t>(TVSTAT & kTvstatVblank) != level) {
        if (++spin >= kMaxVblankSpins) {
            return;
        }
    }
}

}  // namespace

void wait_vblank_start() {
    wait_vblank_level(0u);  /* leave the current VBlank if we are inside one */
    wait_vblank_level(kTvstatVblank);
}

void wait_vblank_end() {
    wait_vblank_level(kTvstatVblank);
    wait_vblank_level(0u);
}

void set_screen_mode(ScreenMode mode) {
    set_cram_mode(mode == SCREEN_MODE_RGB555 ? 0u : 1u);
}

void set_cram_mode(uint8_t mode) {
    g_cram_mode_bits = static_cast<uint16_t>((mode & 3u) << 12u);
    RAMCTL = with_cram_mode(RAMCTL);
    g_last_rbg0_ramctl_written = with_cram_mode(g_last_rbg0_ramctl_written);
}

uint8_t cram_mode() {
    return static_cast<uint8_t>(g_cram_mode_bits >> 12u);
}

void set_display_enable(bool enable) {
    uint16_t value = TVMD;
    if (enable) {
        value = static_cast<uint16_t>(value | kTvmdDisp);
    } else {
        value = static_cast<uint16_t>(value & static_cast<uint16_t>(~kTvmdDisp));
    }
    TVMD = value;
}

void set_map_offset(uint16_t offset) {
    MPOFN = static_cast<uint16_t>((MPOFN & 0xFFF8u) | (offset & 0x0007u));
}

void set_backdrop_color(uint16_t rgb555) {
    g_back_lines = false;
    set_backdrop_table_word_offset(kBackdropTableWordOffset);
    VDP2_VRAM_16[kBackdropTableWordOffset] = static_cast<uint16_t>(rgb555 & 0x7FFFu);
    TVMD = static_cast<uint16_t>(TVMD | kTvmdBdclmd);
}

void write_vram_words(uint32_t word_offset, const uint16_t* words, uint32_t word_count) {
    if (words == nullptr || word_count == 0u) {
        return;
    }
    /* SCU-DMA for longword-aligned blocks of 64 bytes or more, halfword CPU
     * writes otherwise. A DMA that fails leaves the copy incomplete; this
     * void HAL call has no channel to report it, so the CPU redoes it. */
    void* dst = const_cast<uint16_t*>(VDP2_VRAM_16) + word_offset;
    if (scu::dma::copy(dst, words, word_count * 2u) == SAT_OK) return;
    for (uint32_t i = 0; i < word_count; ++i) {
        VDP2_VRAM_16[word_offset + i] = words[i];
    }
}

void read_vram_words(uint32_t word_offset, uint16_t* out, uint32_t word_count) {
    if (out == nullptr || word_count == 0u) return;
    for (uint32_t i = 0u; i < word_count; ++i) out[i] = VDP2_VRAM_16[word_offset + i];
}

void fill_vram_words(uint32_t word_offset, uint16_t value, uint32_t word_count) {
    if (word_count == 0u) {
        return;
    }
    for (uint32_t i = 0; i < word_count; ++i) {
        VDP2_VRAM_16[word_offset + i] = value;
    }
}

/* ================================================================== */
/* RBG0 (Rotation Background 0) Implementation                        */
/* ================================================================== */

#define CHCTLB reg<0x02A>()
#define RNCN0 reg<0x038>()
#define RPMD reg<0x0B0>()
#define RPRCTL reg<0x0B2>()
#define KTCTL reg<0x0B4>()
#define KTAOF reg<0x0B6>()
/* RPTA lives at 0x0BC/0x0BE.
 * 0x0B8/0x0BA are OVPNRA/OVPNRB (screen-over pattern name), not RPTA.
 */
#define RPTAU reg<0x0BC>()
#define RPTAL reg<0x0BE>()
#define PRIR reg<0x0FC>()
#define BMPNB reg<0x02E>()
void configure_rbg0_bitmap(RBG0BitmapSize bitmap_size, ColorMode color_mode,
                           uint32_t bitmap_base_word, uint32_t rot_param_base_word) {
    if (!saturn::core::is_supported_rbg0_bitmap_size(static_cast<sat_vdp2_rbg0_bitmap_size_t>(bitmap_size)) ||
        color_mode > COLOR_MODE_16770000) {
        return;
    }

    const uint32_t bitmap_words = saturn::core::rbg0_bitmap_word_size(
        static_cast<sat_vdp2_rbg0_bitmap_size_t>(bitmap_size));
    const uint16_t ramctl = rbg0::compose_ramctl(
        g_nbg0_configured ? RAMCTL : 0x0000u,
        g_nbg0_configured,
        g_rbg0_bitmap_bank_mask, g_rbg0_parameter_bank,
        bitmap_base_word, bitmap_words, rot_param_base_word);

    RAMCTL = with_cram_mode(ramctl);
    g_last_rbg0_ramctl_written = with_cram_mode(ramctl);

    const uint16_t previous_low[4] = {
        g_last_rbg0_cycle_a0l, g_last_rbg0_cycle_a1l,
        g_last_rbg0_cycle_b0l, g_last_rbg0_cycle_b1l};
    const uint16_t previous_high[4] = {
        g_last_rbg0_cycle_a0u, g_last_rbg0_cycle_a1u,
        g_last_rbg0_cycle_b0u, g_last_rbg0_cycle_b1u};
    const rbg0::CyclePlan cycle_plan = rbg0::make_cycle_plan(
        previous_low, previous_high,
        bitmap_base_word, bitmap_words, rot_param_base_word);
    for (uint16_t bank = 0u; bank < 4u; ++bank) {
        if (cycle_plan.changed[bank]) {
            set_vram_cycle_pattern(bank, cycle_plan.low[bank], cycle_plan.high[bank]);
        }
    }
    g_rbg0_bitmap_bank_mask = rbg0::bitmap_bank_mask(bitmap_base_word, bitmap_words);
    g_rbg0_parameter_bank = rbg0::bank_of(rot_param_base_word);

    /* Configure CHCTLB for RBG0.
     * R0CHCN uses bits 14..12, R0BMEN is bit 9 and R0BMSZ is bit 10.
     * The register lives at 18002AH, not 18002CH.
     */
    const uint16_t chctlb = static_cast<uint16_t>((CHCTLB & 0x89F8u) |
        saturn::core::compose_rbg0_bitmap_control_word(
            static_cast<sat_vdp2_color_mode_t>(color_mode),
            static_cast<sat_vdp2_rbg0_bitmap_size_t>(bitmap_size)));
    CHCTLB = chctlb;
    g_last_rbg0_chctlb_written = chctlb;

    /* Select the VRAM bank that contains the bitmap data.
     * RBG0 bitmap mode only selects a bank base, not an arbitrary word offset.
     */
    const uint16_t bitmap_bank = static_cast<uint16_t>((bitmap_base_word >> 16u) & 0x0007u);
    const uint16_t mpofr = static_cast<uint16_t>((MPOFR & 0xFFF8u) | bitmap_bank);
    MPOFR = mpofr;
    g_last_rbg0_mpofr_written = mpofr;

    /* RNCN0 is ignored in bitmap mode */

    /* Configure RPTA (Rotation Parameter Table Address).
     * RPTA stores address bits A18..A1 directly, i.e. the VRAM word offset.
     * Bit 0 of RPTAL is unused; bit 6 is forced to 0 for parameter A.
     */
    const uint16_t rptau = static_cast<uint16_t>((rot_param_base_word >> 16u) & 0x0007u);
    const uint16_t rptal = static_cast<uint16_t>(rot_param_base_word & 0xFFFEu);
    RPTAU = rptau;
    RPTAL = rptal;
    g_last_rbg0_rptau_written = rptau;
    g_last_rbg0_rptal_written = rptal;

    /* Set default rotation parameter mode (A) */
    RPMD = 0x0000u;
    g_last_rbg0_rpmd_written = 0x0000u;
    RPRCTL = 0x0000u;
    KTCTL = 0x0000u;
    g_last_rbg0_rprctl_written = 0x0000u;
    g_last_rbg0_ktctl_written = 0x0000u;

    /* RBG0 priority (R0PRIN) to visible foreground level. */
    const uint16_t prir = static_cast<uint16_t>((PRIR & 0xFFF8u) | 0x0007u);
    PRIR = prir;
    g_last_rbg0_prir_written = prir;

    /* Configure BMPNB for bitmap palette control.
     * The example uses palette 0, so leave the bitmap palette bits cleared.
     */
    BMPNB = 0x0000u;
    g_last_rbg0_bmpnb_written = 0x0000u;

    /* Set screen-over (overflow) mode to repeat image outside display area.
     * RAOVR bits 11..10 = 00: repeat image (infinite plane effect).
     * RAPLSZ bits 9..8 = 00: 1x1 page plane size.
     */
    const uint16_t plsz = static_cast<uint16_t>(PLSZ & 0xF0FFu);
    PLSZ = plsz;
    g_last_rbg0_plsz_written = plsz;
}

void set_rbg0_screen_over(uint8_t mode) {
    /* PLSZ bits 11..10: RAOVR. 0 repeat, 2 transparent outside the display area, 3 outside 512 x 512. */
    g_last_rbg0_plsz_written = static_cast<uint16_t>((g_last_rbg0_plsz_written & 0xF3FFu) | ((mode & 0x03u) << 10u));
    PLSZ = g_last_rbg0_plsz_written;
}

void enable_rbg0(bool enable) {
    /* Coefficient lines use the transparent bit, so transparent-code handling
     * stays enabled while the layer itself is toggled. */
    uint16_t bgon = saturn::core::compose_rbg0_bgon(BGON, enable, false);
    BGON = bgon;
    g_last_rbg0_bgon_written = bgon;
}

uint16_t last_rbg0_bgon_written() {
    return g_last_rbg0_bgon_written;
}

uint16_t last_rbg0_ramctl_written() {
    return g_last_rbg0_ramctl_written;
}

uint16_t last_rbg0_chctlb_written() {
    return g_last_rbg0_chctlb_written;
}

uint16_t last_rbg0_mpofr_written() {
    return g_last_rbg0_mpofr_written;
}

uint16_t last_rbg0_rptau_written() {
    return g_last_rbg0_rptau_written;
}

uint16_t last_rbg0_rptal_written() {
    return g_last_rbg0_rptal_written;
}

uint16_t last_rbg0_rprctl_written() {
    return g_last_rbg0_rprctl_written;
}

uint16_t last_rbg0_ktctl_written() {
    return g_last_rbg0_ktctl_written;
}

uint16_t last_rbg0_rpmd_written() {
    return g_last_rbg0_rpmd_written;
}

uint16_t last_rbg0_prir_written() {
    return g_last_rbg0_prir_written;
}

uint16_t last_rbg0_bmpnb_written() {
    return g_last_rbg0_bmpnb_written;
}

uint16_t last_rbg0_plsz_written() {
    return g_last_rbg0_plsz_written;
}

void commit_rbg0_config() {
    /* Re-apply all RBG0 VDP2 register values from their shadows.
     * Must be called during VBlank for writes to take effect. */
    RAMCTL = with_cram_mode(g_last_rbg0_ramctl_written);
    CYCA0L = g_last_rbg0_cycle_a0l;
    CYCA0U = g_last_rbg0_cycle_a0u;
    CYCA1L = g_last_rbg0_cycle_a1l;
    CYCA1U = g_last_rbg0_cycle_a1u;
    CYCB0L = g_last_rbg0_cycle_b0l;
    CYCB0U = g_last_rbg0_cycle_b0u;
    CYCB1L = g_last_rbg0_cycle_b1l;
    CYCB1U = g_last_rbg0_cycle_b1u;
    CHCTLB = g_last_rbg0_chctlb_written;
    MPOFR = g_last_rbg0_mpofr_written;
    BMPNB = g_last_rbg0_bmpnb_written;
    PLSZ = g_last_rbg0_plsz_written;
    RPTAU = g_last_rbg0_rptau_written;
    RPTAL = g_last_rbg0_rptal_written;
    RPMD = g_last_rbg0_rpmd_written;
    RPRCTL = g_last_rbg0_rprctl_written;
    KTCTL = g_last_rbg0_ktctl_written;
    PRIR = g_last_rbg0_prir_written;
    BGON = g_last_rbg0_bgon_written;
}

void set_rbg0_transparent_code_enabled(bool enabled) {
    const uint16_t bgon = saturn::core::compose_rbg0_bgon(
        BGON, (BGON & 0x0010u) != 0u, enabled);
    BGON = bgon;
    g_last_rbg0_bgon_written = bgon;
}

void commit_nbg0_config() {
    /* Re-apply NBG0's configuration from its shadows. Safe to call even when
     * NBG0 was never configured: the shadows then still hold the values
     * init_ntsc_320x224() wrote, so this is a no-op rewrite rather than a
     * layer being switched on behind the caller's back. */
    CHCTLA = g_last_nbg0_chctla_written;
    PNCN0 = g_last_nbg0_pncn0_written;
    PLSZ = static_cast<uint16_t>((PLSZ & 0xFFFCu) | (g_last_nbg0_plsz_written & 0x0003u));
    MPOFN = g_last_nbg0_mpofn_written;
    MPABN0 = g_last_nbg0_mpabn0_written;
    MPCDN0 = g_last_nbg0_mpcdn0_written;
    SCXIN0 = g_last_nbg0_scxin0_written;
    SCXDN0 = g_last_nbg0_scxdn0_written;
    SCYIN0 = g_last_nbg0_scyin0_written;
    SCYDN0 = g_last_nbg0_scydn0_written;
    ZMXIN0 = g_last_nbg0_zmxin0_written;
    ZMXDN0 = g_last_nbg0_zmxdn0_written;
    ZMYIN0 = g_last_nbg0_zmyin0_written;
    ZMYDN0 = g_last_nbg0_zmydn0_written;
    PRINA = g_last_nbg0_prina_written;
}

/* ------------------------------------------------------------------ */
/* NBG0..NBG3 layers (nbg_logic.hpp)                                   */
/* ------------------------------------------------------------------ */

namespace {

constexpr uint32_t kOffBgon = 0x020u;
constexpr uint32_t kOffChctla = 0x028u;
constexpr uint32_t kOffChctlb = 0x02Au;
constexpr uint32_t kOffBmpna = 0x02Cu;
constexpr uint32_t kOffPncn = 0x030u;      /* + 2 * layer */
constexpr uint32_t kOffPlsz = 0x03Au;
constexpr uint32_t kOffMpofn = 0x03Cu;
constexpr uint32_t kOffMpabn = 0x040u;     /* + 4 * layer (AB), +2 (CD) */
constexpr uint32_t kOffScroll0 = 0x070u;   /* NBG0: SCXIN SCXDN SCYIN SCYDN ZMXIN ZMXDN ZMYIN ZMYDN */
constexpr uint32_t kOffScroll1 = 0x080u;
constexpr uint32_t kOffScrollN2 = 0x090u;  /* SCXN2 SCYN2 SCXN3 SCYN3 */
constexpr uint32_t kOffZmctl = 0x098u;
constexpr uint32_t kOffScrctl = 0x09Au;
constexpr uint32_t kOffPrinb = 0x0FAu;

inline void set_reg(uint32_t offset, uint16_t value) {
    RegRef reg_ref(offset);   /* not RegRef(offset) = value: that parses as a declaration */
    reg_ref = value;
}

inline uint16_t get_reg(uint32_t offset) {
    return static_cast<uint16_t>(RegRef(offset));
}

/* Replaces only the bits in `mask`. */
inline void merge_reg(uint32_t offset, uint16_t mask, uint16_t bits) {
    set_reg(offset, static_cast<uint16_t>((get_reg(offset) & ~mask) | (bits & mask)));
}

struct NbgScroll {
    uint16_t x_int, x_frac, y_int, y_frac;         /* frac: 8 bits in bits 15-8 */
    uint16_t zx_int, zx_frac, zy_int, zy_frac;     /* coordinate increments (NBG0/1) */
};

nbg::Layer g_nbg_layer[nbg::kLayerCount];
bool g_nbg_used[nbg::kLayerCount];
NbgScroll g_nbg_scroll[nbg::kLayerCount];
nbg::Plan g_nbg_plan;
bool g_nbg_active = false;
bool g_defer_nbg_scroll = false;
/* RBG0 in cell format: once used, the manager owns its registers (a released
 * layer writes zeros into them once). g_rot_table_live: RPTA already points at
 * the table, so later table switches wait for the VBlank. */
rot::Layer g_rot;
bool g_rot_used = false;
bool g_rot_table_live = false;
/* True while the RBG1 takeover bits (CHCTLA/PNCN0/PLSZ/MPOFR/OVPNRB/PRINA)
 * are the ones RBG1 wrote. They are cleared once when RBG1 is hidden, and
 * never while RBG1 was not displaying: PRINA's low bits are NBG0's priority,
 * so an unconditional clear would hide NBG0 whenever an RBG0-only layer is
 * configured after it. */
bool g_rbg1_takeover_live = false;

inline bool vram_split_a() { return (get_reg(0x00Eu) & 0x0100u) != 0u; }
inline bool vram_split_b() { return (get_reg(0x00Eu) & 0x0200u) != 0u; }

/* The NBG cycle patterns around the rotation layer's banks. */
nbg::Plan plan_layers(const nbg::Layer layers[nbg::kLayerCount], const rot::Layer& rotation) {
    const nbg::Reserved reserved = rot::reserved(rotation);
    return nbg::plan_cycles(layers, vram_split_a(), vram_split_b(), &reserved);
}

void rot_write_all(bool may_write_table) {
    if (!g_rot_used) return;
    const rot::Registers r = rot::compose(g_rot);
    merge_reg(0x00Eu, 0x00FFu, r.ramctl_rdbs);
    merge_reg(kOffChctlb, 0x7F00u, r.chctlb);
    set_reg(0x038u, r.pncr);
    merge_reg(kOffPlsz, 0x0F00u, r.plsz);
    merge_reg(0x03Eu, 0x0007u, r.mpofr);
    for (uint32_t i = 0u; i < 8u; ++i) set_reg(0x050u + 2u * i, r.mp[i]);
    set_reg(0x0B8u, r.ovpnra);
    set_reg(0x0B0u, r.rpmd);      /* RPMD: A, B or per-line switching (p06_35) */
    set_reg(0x0B2u, 0u);          /* RPRCTL: Xst, Yst, KAst read on the first line only */
    merge_reg(0x0B4u, 0x1FFFu, r.ktctl);   /* KTCTL: both coefficient contracts (p06_42) */
    merge_reg(0x0FCu, 0x0007u, r.prir);
    if (g_rot.rbg1.enabled) {
        /* Take over the registers RBG1 shares with NBG0 / RBG0 B-set:
         * CHCTLA (N0CHCN 6-4, N0CHSZ 0), PNCN0 (the bits that name size,
         * palette and character-supplementary), the RBMP bits of MPOFR,
         * the RBPLSZ/RBOVR bits of PLSZ, the B map at 0x060..0x06E,
         * OVPNRB at 0x0BA, the N0PRIN bits of PRINA. */
        merge_reg(kOffChctla, 0x007Fu, r.chctla);
        merge_reg(0x030u, 0xCE3Fu, r.pnc0);   /* 0x8000 | 0x4000 | 0x0200 | 0x0100 | 0x00E0 | 0x001F */
        merge_reg(0x03Eu, 0x0070u, r.mpofr_b);
        merge_reg(kOffPlsz, 0xF000u, r.plsz_b);
        for (uint32_t i = 0u; i < 8u; ++i) set_reg(0x060u + 2u * i, r.mp_b[i]);
        set_reg(0x0BAu, r.ovpnrb);
        merge_reg(0x0F8u, 0x0007u, r.prina_rbg1);
        g_rbg1_takeover_live = true;
    } else if (g_rbg1_takeover_live) {
        /* RBG1 was visible and is now hidden: zero the takeover bits once so
         * they don't keep NBG0 pinned at the values written while RBG1 was
         * visible. While RBG1 has never displayed, these registers belong to
         * NBG0/RBG0 and must not be touched here. */
        merge_reg(kOffChctla, 0x007Fu, 0u);
        merge_reg(0x030u, 0xCE3Fu, 0u);
        merge_reg(0x03Eu, 0x0070u, 0u);
        merge_reg(kOffPlsz, 0xF000u, 0u);
        for (uint32_t i = 0u; i < 8u; ++i) set_reg(0x060u + 2u * i, 0u);
        set_reg(0x0BAu, 0u);
        merge_reg(0x0F8u, 0x0007u, 0u);
        g_rbg1_takeover_live = false;
    }
    if (r.b_map && !g_rot.rbg1.enabled) {
        /* RBG0 alone, showing parameter set B on some dots: the same map
         * registers, none of the ones RBG1 shares with NBG0. */
        merge_reg(kOffPlsz, 0xF000u, r.plsz_b);
        merge_reg(0x03Eu, 0x0070u, r.mpofr_b);
        for (uint32_t i = 0u; i < 8u; ++i) set_reg(0x060u + 2u * i, r.mp_b[i]);
        set_reg(0x0BAu, r.ovpnrb);
    }
    if (g_rot.bitmap) {
        /* Bitmap format: the palette number and the picture's base for both
         * parameter sets. RBG1 never coexists with it, so RBMP is free. */
        merge_reg(0x02Eu, 0x0007u, r.bmpnb);
        merge_reg(kOffPlsz, 0xF000u, r.plsz_b);
        merge_reg(0x03Eu, 0x0070u, r.mpofr_b);
    }
    /* The region address and both coefficient offsets switch tables: during
     * the picture that would apply from the current line. */
    if (may_write_table || !g_rot_table_live) {
        merge_reg(0x0B6u, 0x0707u, r.ktaof);   /* KTAOF: A bits 2-0, B bits 10-8 */
        set_reg(0x0BCu, r.rptau);
        set_reg(0x0BEu, r.rptal);
        g_rot_table_live = g_rot.enabled;
    }
}

/* `vblank_replay`: called from commit_layers() after the caller waited for VBlank. The setters
 * call this immediately, mid-frame. Scroll and zoom registers are written only during VBlank (by
 * the replay, or by a setter that happens to run in VBlank): a write during the picture applies
 * from the current scanline, so the layer was drawn torn, its lower part already at the next
 * frame's position (and a write to SCYN2/SCYN3 even restarts that layer's vertical line counter
 * there, which Ymir models). With g_defer_nbg_scroll only the replay writes them, and the scroll
 * table addresses too, so they change with the VDP1 picture. */
void nbg_write_all(bool vblank_replay = false) {
    const bool may_write_scroll = vblank_replay ||
        (!g_defer_nbg_scroll && (static_cast<uint16_t>(TVSTAT) & kTvstatVblank) != 0u);
    const bool may_write_tables = vblank_replay || !g_defer_nbg_scroll;
    nbg::Layer live[nbg::kLayerCount];
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        live[i] = g_nbg_layer[i];
        live[i].enabled = g_nbg_used[i] && g_nbg_layer[i].enabled;
    }
    const nbg::Registers r = nbg::compose(live);
    uint16_t owned_bgon = 0u;
    uint16_t owned_chctla = 0u, owned_chctlb = 0u, owned_bmpna = 0u, owned_plsz = 0u;
    uint16_t owned_mpofn = 0u, owned_zmctl = 0u, owned_scrctl = 0u;
    uint16_t owned_prina = 0u, owned_prinb = 0u;
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        if (!g_nbg_used[i]) continue;
        owned_bgon = static_cast<uint16_t>(owned_bgon | (1u << i) | (1u << (8u + i)));
        owned_plsz = static_cast<uint16_t>(owned_plsz | (3u << (2u * i)));
        owned_mpofn = static_cast<uint16_t>(owned_mpofn | (7u << (4u * i)));
        if (i == 0u) { owned_chctla |= 0x007Fu; owned_bmpna |= 0x0037u; owned_zmctl |= 0x0003u; owned_scrctl |= 0x003Fu; }
        if (i == 1u) { owned_chctla |= 0x3F00u; owned_bmpna |= 0x3700u; owned_zmctl |= 0x0300u; owned_scrctl |= 0x3F00u; }
        if (i == 2u) owned_chctlb |= 0x0003u;
        if (i == 3u) owned_chctlb |= 0x0030u;
        if (i == 0u) owned_prina |= 0x0007u;
        if (i == 1u) owned_prina |= 0x0700u;
        if (i == 2u) owned_prinb |= 0x0007u;
        if (i == 3u) owned_prinb |= 0x0700u;
    }
    /* The VRAM cycle pattern first: a layer must be fetchable the moment it is shown. */
    set_vram_cycle_pattern(0u, g_nbg_plan.cyc[0], g_nbg_plan.cyc[1]);
    set_vram_cycle_pattern(1u, g_nbg_plan.cyc[2], g_nbg_plan.cyc[3]);
    set_vram_cycle_pattern(2u, g_nbg_plan.cyc[4], g_nbg_plan.cyc[5]);
    set_vram_cycle_pattern(3u, g_nbg_plan.cyc[6], g_nbg_plan.cyc[7]);
    merge_reg(kOffChctla, owned_chctla, r.chctla);
    merge_reg(kOffChctlb, owned_chctlb, r.chctlb);
    merge_reg(kOffBmpna, owned_bmpna, r.bmpna);
    merge_reg(kOffPlsz, owned_plsz, r.plsz);
    merge_reg(kOffMpofn, owned_mpofn, r.mpofn);
    merge_reg(kOffPrinb, owned_prinb, r.prinb);
    merge_reg(0x0F8u, owned_prina, r.prina);
    merge_reg(kOffZmctl, owned_zmctl, r.zmctl);
    if (may_write_tables) merge_reg(kOffScrctl, owned_scrctl, r.scrctl);
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        if (!g_nbg_used[i]) continue;
        set_reg(static_cast<uint32_t>(kOffPncn + 2u * i), r.pncn[i]);
        set_reg(static_cast<uint32_t>(kOffMpabn + 4u * i), r.mpab[i]);
        set_reg(static_cast<uint32_t>(kOffMpabn + 4u * i + 2u), r.mpcd[i]);
        const NbgScroll& s = g_nbg_scroll[i];
        if (!may_write_scroll) continue;
        if (i <= 1u) {
            const uint32_t base = i == 0u ? kOffScroll0 : kOffScroll1;
            set_reg(base + 0u, static_cast<uint16_t>(s.x_int & 0x07FFu));
            set_reg(base + 2u, s.x_frac);
            set_reg(base + 4u, static_cast<uint16_t>(s.y_int & 0x07FFu));
            set_reg(base + 6u, s.y_frac);
            set_reg(base + 8u, static_cast<uint16_t>(s.zx_int & 0x0007u));
            set_reg(base + 10u, s.zx_frac);
            set_reg(base + 12u, static_cast<uint16_t>(s.zy_int & 0x0007u));
            set_reg(base + 14u, s.zy_frac);
        } else {
            const uint32_t base = kOffScrollN2 + 4u * (i - 2u);
            set_reg(base + 0u, static_cast<uint16_t>(s.x_int & 0x07FFu));
            set_reg(base + 2u, static_cast<uint16_t>(s.y_int & 0x07FFu));
        }
    }
    /* Vertical cell scroll table (shared) and each layer's line scroll table. */
    if (may_write_tables) {
        if (r.vcsta_u != 0u || r.vcsta_l != 0u) {
            set_reg(0x09Cu, r.vcsta_u);
            set_reg(0x09Eu, r.vcsta_l);
        }
        for (uint8_t i = 0u; i < 2u; ++i) {
            if (!g_nbg_used[i]) continue;
            if (r.lsta_u[i] == 0u && r.lsta_l[i] == 0u) continue;
            set_reg(static_cast<uint32_t>(0x0A0u + 4u * i), r.lsta_u[i]);
            set_reg(static_cast<uint32_t>(0x0A2u + 4u * i), r.lsta_l[i]);
        }
    }
    uint16_t bgon = static_cast<uint16_t>(r.bgon_on | r.bgon_opaque_zero);
    if (g_rot_used) {
        rot_write_all(may_write_scroll);
        owned_bgon = static_cast<uint16_t>(owned_bgon | 0x1010u);
        const rot::Registers rr = rot::compose(g_rot);
        bgon = static_cast<uint16_t>(bgon | rr.bgon | rr.bgon_rbg1);
        /* R1ON (bit 5) and the N0TPON reuse (bit 8) belong to RBG1; own them
         * even when RBG1 is hidden so the live rbg1_set_enabled(0) path can
         * clear bits the previous on-write left set. */
        owned_bgon = static_cast<uint16_t>(owned_bgon | 0x0120u);
    }
    merge_reg(kOffBgon, owned_bgon, bgon);
    g_last_rbg0_bgon_written = get_reg(kOffBgon);
}

/* Raster tables: back screen colour per line, line colour screen. */

void write_raster_tables() {
    if (g_back_lines) {
        set_reg(0x0ACu, static_cast<uint16_t>(0x8000u | ((g_back_lines_word >> 16u) & 7u)));
        set_reg(0x0AEu, static_cast<uint16_t>(g_back_lines_word & 0xFFFFu));
    }
    if (g_line_color) {
        set_reg(0x0A8u, static_cast<uint16_t>(0x8000u | ((g_line_color_word >> 16u) & 7u)));
        set_reg(0x0AAu, static_cast<uint16_t>(g_line_color_word & 0xFFFFu));
    }
    if (g_lncl_layers != 0u || g_line_color || g_lncl_used) {
        set_reg(0x0E8u, static_cast<uint16_t>(g_lncl_layers | (g_lncl_sprite ? compose::kLnclenSprite : 0u)));
    }
}

}  // namespace

void commit_raster_tables() {
    write_raster_tables();
}

void commit_compose() {
    if (!g_compose_used) return;
    for (uint8_t w = 0u; w < 2u; ++w) {
        const uint32_t base = 0x0C0u + 8u * w;
        uint16_t pos[4];
        compose::encode_rect(g_window[w].rect, g_hires, pos);
        set_reg(base + 0u, pos[0]);
        set_reg(base + 2u, pos[1]);
        set_reg(base + 4u, pos[2]);
        set_reg(base + 6u, pos[3]);
        uint16_t upper = 0u, lower = 0u;
        if (g_window_on[w] && g_window[w].line) {
            compose::encode_line_table(g_window[w].line_table, &upper, &lower);
        }
        set_reg(0x0D8u + 4u * w, upper);
        set_reg(0x0DAu + 4u * w, lower);
    }
    uint16_t wctl[4];
    compose::compose_wctl(g_screen_window, wctl);
    wctl[3] = static_cast<uint16_t>(wctl[3] | compose::rotation_window_byte(g_rotation_window));
    if (g_palette_window) wctl[2] = static_cast<uint16_t>(wctl[2] | compose::kWctlcSpriteHidesWindow);
    for (uint8_t i = 0u; i < 4u; ++i) set_reg(0x0D0u + 2u * i, wctl[i]);
    set_reg(0x022u, compose::compose_mzctl(g_mosaic_w, g_mosaic_h, g_mosaic_mask));
    uint16_t ratios[4];
    compose::compose_ratios(g_cc_ratios, ratios);
    for (uint8_t i = 0u; i < 4u; ++i) set_reg(0x108u + 2u * i, ratios[i]);
    CCCTL = ccctl_value();
}

bool set_window(uint8_t index, const compose::Window& window) {
    if (index > 1u || !compose::rect_valid(window.rect)) return false;
    if (window.line && !compose::line_table_valid(window.line_table)) return false;
    /* A line window's next table waits for the replay with the scroll tables. */
    const bool hold = g_defer_nbg_scroll && g_window_on[index] && g_window[index].line && window.line;
    g_window[index] = window;
    g_window_on[index] = true;
    g_compose_used = true;
    if (!hold) commit_compose();
    return true;
}

void clear_window(uint8_t index) {
    if (index > 1u) return;
    g_window_on[index] = false;
    g_window[index] = compose::Window{};
    /* Screens that used it stop using it. */
    for (compose::ScreenWindow& s : g_screen_window) {
        if (index == 0u) s.w0 = compose::kAreaOff;
        else s.w1 = compose::kAreaOff;
    }
    if (index == 0u) g_rotation_window.w0 = compose::kAreaOff;
    else g_rotation_window.w1 = compose::kAreaOff;
    g_compose_used = true;
    commit_compose();
}

bool window_in_use(uint8_t index) {
    return index < 2u && g_window_on[index];
}

bool set_rotation_window(const compose::ScreenWindow& config) {
    if (config.w0 > compose::kAreaOutside || config.w1 > compose::kAreaOutside ||
        config.sw != compose::kAreaOff) {
        return false;
    }
    if ((config.w0 != compose::kAreaOff && !g_window_on[0]) ||
        (config.w1 != compose::kAreaOff && !g_window_on[1])) {
        return false;
    }
    g_rotation_window = config;
    g_compose_used = true;
    commit_compose();
    return true;
}

bool set_screen_window(uint8_t screen, const compose::ScreenWindow& config) {
    if (screen >= compose::kScreenCount) return false;
    if (config.w0 > compose::kAreaOutside || config.w1 > compose::kAreaOutside ||
        config.sw > compose::kAreaOutside) {
        return false;
    }
    /* The sprite screen's own SW bits hide the window dots (palette window). */
    if (screen == compose::kSprite && config.sw != compose::kAreaOff) return false;
    /* A screen cannot use a window that was never defined. */
    if ((config.w0 != compose::kAreaOff && !g_window_on[0]) ||
        (config.w1 != compose::kAreaOff && !g_window_on[1])) {
        return false;
    }
    g_screen_window[screen] = config;
    g_compose_used = true;
    commit_compose();
    return true;
}

bool set_mosaic(uint8_t width, uint8_t height, uint8_t screen_mask) {
    if (!compose::mosaic_valid(width, height)) return false;
    /* Mosaic on NBG0/NBG1 takes the vertical cell scroll away. */
    for (uint8_t i = 0u; i < 2u; ++i) {
        if ((screen_mask & (1u << i)) != 0u && g_nbg_used[i] && g_nbg_layer[i].vcs) return false;
    }
    g_mosaic_w = width;
    g_mosaic_h = height;
    g_mosaic_mask = static_cast<uint8_t>(screen_mask & 0x1Fu);
    g_compose_used = true;
    commit_compose();
    return true;
}

bool mosaic_blocks_vcs(uint8_t layer) {
    return layer < 2u && (g_mosaic_mask & (1u << layer)) != 0u;
}

bool set_screen_color_calc(uint8_t screen, bool enabled, uint8_t ratio) {
    /* 0-3 NBG0-NBG3, 4 RBG0, 5 line colour screen, 6 back screen (ratio only). */
    if (screen > 6u || ratio > compose::kMaxRatio) return false;
    if (screen < 4u) g_cc_ratios.nbg[screen] = ratio;
    else if (screen == 4u) g_cc_ratios.rbg0 = ratio;
    else if (screen == 5u) g_cc_ratios.line_color = ratio;
    else g_cc_ratios.back = ratio;
    if (screen <= 5u) {
        const uint16_t bit = static_cast<uint16_t>(1u << screen);
        g_cc_layer_bits = enabled ? static_cast<uint16_t>(g_cc_layer_bits | bit)
                                  : static_cast<uint16_t>(g_cc_layer_bits & ~bit);
    }
    g_compose_used = true;
    commit_compose();
    return true;
}

void set_color_calc_add(bool add) {
    g_cc_add = add;
    g_compose_used = true;
    commit_compose();
}

bool hardware_blur_active() {
    return g_cc_extras.blur;
}

/* Extended colour calculation (EXCCEN, CCCTL bit 10): the second image
 * becomes the extended result (third + second at the fixed ratio, plus the
 * line colour screen when it is inserted - manual table 12.2), so the top
 * image blends a pre-mixed pair. Requires normal TV mode (refused in hi-res;
 * p12_12, p12_14). Legal with line colour insertion. Mutually exclusive with
 * BOKEN: turning one on clears the other, so CCCTL never carries both. */
bool set_extended_color_calc(bool enabled) {
    if (compose::extras_set_extended(g_cc_extras, enabled, g_hires) != compose::kExtrasOk) {
        return false;
    }
    g_compose_used = true;
    commit_compose();
    return true;
}

/* Hardware blur (BOKEN, CCCTL bit 15, BOKN2..0 in bits 14-12). The screen
 * selector follows the manual's table (p12_14): 0 sprite, 1 RBG0, 2 NBG0/RBG1,
 * 3 setting-prohibited, 4 NBG1/EXBG, 5 NBG2, 6 NBG3, 7 setting-prohibited.
 * Requires normal TV mode and CRAM mode 0; refuses to enable while line
 * colour insert is on, and the public line-colour insert wrappers refuse a
 * new insert behind a live blur (p12_13). Turning blur on clears any pending
 * EXCCEN (p12_14 ignores EXCCEN while BOKEN is 1). */
bool set_hardware_blur(uint8_t screen, bool enabled) {
    /* p12_13 excludes a *live* line-colour insertion. g_lncl_used only
     * records that LNCLEN is ours to keep writing after the last insert is
     * cleared; treating it as an insertion would keep blur refused forever
     * once a program had ever used the line-colour screen. */
    const bool line_color_inserted = g_lncl_layers != 0u || g_lncl_sprite;
    if (compose::extras_set_blur(g_cc_extras, screen, enabled, g_hires, cram_mode(),
                                 line_color_inserted) != compose::kExtrasOk) {
        return false;
    }
    g_compose_used = true;
    commit_compose();
    return true;
}

void set_backdrop_lines(uint32_t table_word_offset) {
    g_back_lines = true;
    g_back_lines_word = table_word_offset & 0x0007FFFFu;
    write_raster_tables();
    TVMD = static_cast<uint16_t>(TVMD | kTvmdBdclmd);
}

void set_line_color_screen(uint32_t table_word_offset) {
    g_line_color = true;
    g_line_color_word = table_word_offset & 0x0007FFFFu;
    write_raster_tables();
}

void set_line_color_layers(uint16_t layer_mask) {
    g_lncl_layers = static_cast<uint16_t>(layer_mask & 0x001Fu);
    g_lncl_used = true;
    write_raster_tables();
}

void set_line_color_sprite(bool enabled) {
    g_lncl_sprite = enabled;
    g_lncl_used = true;
    write_raster_tables();
}

void set_hires_sprite_color_calc(uint8_t mode, uint8_t ratio) {
    g_hires_sprite_cc = mode;
    g_hires_sprite_ratio = static_cast<uint8_t>(ratio & 0x1Fu);
    if (!g_hires) return;
    SPCTL = sprite_type_bits();
    PRISA = prisa_value();
    CCCTL = ccctl_value();
    if (hires_sprite_cc_on()) CCRSA = compose::ratio_word(g_hires_sprite_ratio, 0u);
}

uint8_t hires_sprite_color_calc() {
    return g_hires_sprite_cc;
}

bool nbg_active() {
    return g_nbg_active;
}

NbgResult nbg_configure(uint8_t index, const nbg::Layer& layer) {
    if (index >= nbg::kLayerCount) return NbgResult::BadLayer;
    /* The legacy NBG0 API and RBG0 keep their own cycle patterns and replay
     * shadows; the two managers cannot share the VRAM cycle registers. */
    if (g_nbg0_configured || ((BGON & 0x0010u) != 0u && !g_rot_used)) return NbgResult::Busy;
    /* Manual p06_20: "When displaying RBG1 ... the normal scroll screen will
     * not be able to be displayed at all." Once RBG1 is on, refuse NBGs
     * until the rotation layer is reconfigured with RBG1 off. */
    if (rot_rbg1_enabled()) return NbgResult::Busy;
    nbg::Layer trial[nbg::kLayerCount];
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        trial[i] = g_nbg_layer[i];
        trial[i].enabled = g_nbg_used[i] && g_nbg_layer[i].enabled;
    }
    trial[index] = layer;
    const nbg::Status st = nbg::validate(index, layer, vram_split_a(), vram_split_b());
    if (st != nbg::Status::Ok) {
        switch (st) {
            case nbg::Status::BadLayer: return NbgResult::BadLayer;
            case nbg::Status::BadFormat: return NbgResult::BadFormat;
            case nbg::Status::BadReduction: return NbgResult::BadReduction;
            default: return NbgResult::BadPlane;
        }
    }
    const nbg::Plan plan = plan_layers(trial, g_rot);
    if (plan.status != nbg::Status::Ok) {
        return plan.status == nbg::Status::NoCyclePattern ? NbgResult::NoCyclePattern
                                                          : NbgResult::BadPlane;
    }
    if (!g_nbg_used[index]) {
        g_nbg_scroll[index] = {};
        g_nbg_scroll[index].zx_int = 1u;      /* coordinate increment 1.0: no zoom */
        g_nbg_scroll[index].zy_int = 1u;
    }
    g_nbg_layer[index] = layer;
    g_nbg_used[index] = true;
    g_nbg_plan = plan;
    g_nbg_active = true;
    g_nbg0_configured = false;
    nbg_write_all();
    return NbgResult::Ok;
}

NbgResult nbg_set_plane_base(uint8_t index, uint32_t base) {
    if (index >= nbg::kLayerCount || !g_nbg_used[index]) return NbgResult::BadLayer;
    nbg::Layer trial[nbg::kLayerCount];
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        trial[i] = g_nbg_layer[i];
        trial[i].enabled = g_nbg_used[i] && g_nbg_layer[i].enabled;
    }
    const nbg::Status retarget = nbg::retarget_plane_base(trial[index], base);
    if (retarget != nbg::Status::Ok) {
        switch (retarget) {
            case nbg::Status::BadLayer: return NbgResult::BadLayer;
            case nbg::Status::BadFormat: return NbgResult::BadFormat;
            case nbg::Status::BadReduction: return NbgResult::BadReduction;
            default: return NbgResult::BadPlane;
        }
    }
    const nbg::Plan plan = plan_layers(trial, g_rot);
    if (plan.status != nbg::Status::Ok) {
        return plan.status == nbg::Status::NoCyclePattern ? NbgResult::NoCyclePattern
                                                          : NbgResult::BadPlane;
    }
    /* The next commit_layers() VBlank replay writes MPABN/MPCDN. Keeping the
     * old registers until then is what makes the buffer switch tear-free. */
    g_nbg_layer[index] = trial[index];
    g_nbg_plan = plan;
    return NbgResult::Ok;
}

void nbg_release(uint8_t index) {
    if (index >= nbg::kLayerCount || !g_nbg_used[index]) return;
    g_nbg_layer[index].enabled = false;
    nbg::Layer trial[nbg::kLayerCount];
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        trial[i] = g_nbg_layer[i];
        trial[i].enabled = g_nbg_used[i] && g_nbg_layer[i].enabled;
    }
    const nbg::Plan plan = plan_layers(trial, g_rot);
    if (plan.status == nbg::Status::Ok) g_nbg_plan = plan;
    nbg_write_all();
    g_nbg_used[index] = false;
    bool any = g_rot_used;
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) any = any || g_nbg_used[i];
    g_nbg_active = any;
}

NbgResult rot_configure(const rot::Layer& layer) {
    if (g_nbg0_configured || ((BGON & 0x0010u) != 0u && !g_rot_used)) return NbgResult::Busy;
    switch (rot::validate(layer)) {
        case rot::Status::Ok: break;
        case rot::Status::BadFormat: return NbgResult::BadFormat;
        default: return NbgResult::BadPlane;
    }
    nbg::Layer trial[nbg::kLayerCount];
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        trial[i] = g_nbg_layer[i];
        trial[i].enabled = g_nbg_used[i] && g_nbg_layer[i].enabled;
    }
    const nbg::Plan plan = plan_layers(trial, layer);
    if (plan.status != nbg::Status::Ok) {
        return plan.status == nbg::Status::NoCyclePattern ? NbgResult::NoCyclePattern
                                                          : NbgResult::BadPlane;
    }
    if (!g_rot_used || !g_rot.enabled || !layer.enabled) g_rot_table_live = false;
    g_rot = layer;
    g_rot_used = true;
    g_nbg_plan = plan;
    g_nbg_active = true;
    nbg_write_all();
    return NbgResult::Ok;
}

void rot_release() {
    if (!g_rot_used) return;
    g_rot.enabled = false;
    nbg::Layer trial[nbg::kLayerCount];
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) {
        trial[i] = g_nbg_layer[i];
        trial[i].enabled = g_nbg_used[i] && g_nbg_layer[i].enabled;
    }
    const nbg::Plan plan = plan_layers(trial, g_rot);
    if (plan.status == nbg::Status::Ok) g_nbg_plan = plan;
    nbg_write_all();   /* zeros into the registers it owned */
    g_rot_used = false;
    g_rot_table_live = false;
    bool any = false;
    for (uint8_t i = 0u; i < nbg::kLayerCount; ++i) any = any || g_nbg_used[i];
    g_nbg_active = any;
}

bool rot_layer(rot::Layer* out) {
    if (!g_rot_used || out == nullptr) return false;
    *out = g_rot;
    return true;
}

void rot_set_table(uint32_t table_address, uint8_t ktaof, uint8_t ktaof_b) {
    if (!g_rot_used) return;
    g_rot.table_address = table_address;
    g_rot.ktaof = static_cast<uint8_t>(ktaof & 7u);
    g_rot.ktaof_b = static_cast<uint8_t>(ktaof_b & 7u);
    nbg_write_all();
}

bool rot_set_rbg1_enabled(bool enabled) {
    if (!g_rot_used || !g_rot.enabled) return false;
    /* Manual p06_20: RBG1 reads parameter set B, but the configure-time
     * rule is "Mode 0 must be set when displaying RBG1". Refuse a live
     * flip on if the current parameter mode is not A. */
    if (enabled && (g_rot.parameter_mode != 0u || g_rot.bitmap)) return false;
    g_rot.rbg1.enabled = enabled;
    nbg_write_all();
    return true;
}

bool rot_rbg1_enabled() { return g_rot_used && g_rot.enabled && g_rot.rbg1.enabled; }

bool nbg_layer(uint8_t index, nbg::Layer* out) {
    if (index >= nbg::kLayerCount || !g_nbg_used[index] || out == nullptr) return false;
    *out = g_nbg_layer[index];
    return true;
}

void nbg_set_scroll(uint8_t index, uint16_t x_int, uint16_t x_frac, uint16_t y_int, uint16_t y_frac) {
    if (index >= nbg::kLayerCount || !g_nbg_used[index]) return;
    NbgScroll& s = g_nbg_scroll[index];
    s.x_int = x_int;
    s.x_frac = static_cast<uint16_t>(x_frac & 0xFF00u);
    s.y_int = y_int;
    s.y_frac = static_cast<uint16_t>(y_frac & 0xFF00u);
    if (!g_defer_nbg_scroll) nbg_write_all();
}

void nbg_set_zoom_increment(uint8_t index, uint16_t x_int, uint16_t x_frac, uint16_t y_int,
                            uint16_t y_frac) {
    if (index > 1u || !g_nbg_used[index]) return;
    NbgScroll& s = g_nbg_scroll[index];
    s.zx_int = x_int;
    s.zx_frac = static_cast<uint16_t>(x_frac & 0xFF00u);
    s.zy_int = y_int;
    s.zy_frac = static_cast<uint16_t>(y_frac & 0xFF00u);
    nbg_write_all();
}

uint16_t nbg_cycle_word(uint8_t i) {
    return i < 8u ? g_nbg_plan.cyc[i] : 0u;
}

void defer_nbg_scroll(bool enable) { g_defer_nbg_scroll = enable; }

void commit_nbg_layers() {
    if (g_nbg_active) nbg_write_all(true);
}

/* ------------------------------------------------------------------ */
/* Special priority and special colour calculation                     */
/* ------------------------------------------------------------------ */

namespace {

SpecialResult special_layer_traits(uint8_t layer, special::LayerTraits& traits) {
    if (layer >= nbg::kLayerCount || !g_nbg_used[layer]) return SpecialResult::InvalidArg;
    const nbg::Layer& l = g_nbg_layer[layer];
    traits.two_word_names = !l.pn_one_word;
    traits.bitmap = l.bitmap;
    traits.rgb = l.colors == nbg::Colors::C32768 || l.colors == nbg::Colors::C16M;
    return SpecialResult::Ok;
}

}  // namespace

SpecialResult set_special_priority_mode(uint8_t layer, uint8_t mode) {
    special::LayerTraits traits{};
    if (special_layer_traits(layer, traits) != SpecialResult::Ok) {
        return SpecialResult::InvalidArg;
    }
    if (!special::priority_mode_supported(mode, traits)) {
        return mode > 2u ? SpecialResult::InvalidArg : SpecialResult::Unsupported;
    }
    const uint16_t mask = static_cast<uint16_t>(3u << (2u * layer));
    g_sfprmd = static_cast<uint16_t>((g_sfprmd & ~mask) | special::compose_mode_bits(layer, mode));
    g_special_used = true;
    commit_special();
    return SpecialResult::Ok;
}

SpecialResult set_special_color_mode(uint8_t layer, uint8_t mode) {
    special::LayerTraits traits{};
    if (special_layer_traits(layer, traits) != SpecialResult::Ok) {
        return SpecialResult::InvalidArg;
    }
    if (!special::color_mode_supported(mode, traits)) {
        return mode > 3u ? SpecialResult::InvalidArg : SpecialResult::Unsupported;
    }
    const uint16_t mask = static_cast<uint16_t>(3u << (2u * layer));
    g_sfccmd = static_cast<uint16_t>((g_sfccmd & ~mask) | special::compose_mode_bits(layer, mode));
    g_special_used = true;
    commit_special();
    return SpecialResult::Ok;
}

SpecialResult set_special_function_select(uint8_t layer, uint8_t select) {
    special::LayerTraits traits{};
    if (special_layer_traits(layer, traits) != SpecialResult::Ok || select > 1u) {
        return SpecialResult::InvalidArg;
    }
    const uint16_t mask = static_cast<uint16_t>(1u << layer);
    g_sfsel = static_cast<uint16_t>((g_sfsel & ~mask) | static_cast<uint16_t>((select & 1u) << layer));
    g_special_used = true;
    commit_special();
    return SpecialResult::Ok;
}

void set_special_function_code(uint8_t code_a, uint8_t code_b) {
    g_sfcode = special::compose_function_code(code_a, code_b);
    g_special_used = true;
    commit_special();
}

void commit_special() {
    if (!g_special_used) return;
    SFPRMD = g_sfprmd;
    SFCCMD = g_sfccmd;
    SFCODE = g_sfcode;
    SFSEL = g_sfsel;
}

void commit_layers() {
    /* The NBG layer manager and the legacy NBG0/RBG0 replay both drive the VRAM
     * cycle registers and BGON, so only one of them runs. */
    if (!g_nbg_active) {
        /* NBG0 first: commit_rbg0_config() rewrites RAMCTL and the VRAM cycle
         * patterns, which decide whether NBG0's bank is reachable at all, so it
         * must have the last word on those. */
        if (g_nbg0_configured) {
            commit_nbg0_config();
        }
    }
    /* Sprite priority decides whether the VDP1's output is in front of the
     * VDP2 layers, so it is replayed whether or not NBG0 is in use. */
    PRISA = prisa_value();
    if (g_shadow_active) {
        SPCTL = sprite_type_bits();
        SDCTL = g_shadow_sdctl;
    }
    CCCTL = ccctl_value();
    CLOFEN = g_last_color_offset_written[0];
    CLOFSL = g_last_color_offset_written[1];
    COAR = g_last_color_offset_written[2];
    COAG = g_last_color_offset_written[3];
    COAB = g_last_color_offset_written[4];
    COBR = g_last_color_offset_written[5];
    COBG = g_last_color_offset_written[6];
    COBB = g_last_color_offset_written[7];
    if (g_hires || g_sprite_fb8) {
        SPCTL = sprite_type_bits();
        CRAOFB = g_cram_banks.craofb;
        if (hires_sprite_cc_on()) CCRSA = compose::ratio_word(g_hires_sprite_ratio, 0u);
    }
    if (g_cram_banks_used) {
        write_cram_banks();
    }
    if (g_palette_priorities) {
        SPCTL = sprite_type_bits();
        PRISB = g_last_prisbcd_written[0];
        PRISC = g_last_prisbcd_written[1];
        PRISD = g_last_prisbcd_written[2];
        if (g_palette_cc) {
            CCRSA = g_palette_cc_ratios[0];
            CCRSB = g_palette_cc_ratios[1];
        }
    }
    if (g_nbg_active) {
        commit_nbg_layers();
    } else {
        commit_rbg0_config();
    }
    commit_raster_tables();
    commit_compose();
    commit_special();
}

void set_rbg0_param_mode(RBG0ParamMode mode) {
    RPMD = static_cast<uint16_t>(mode & 0x0003u);
}

void set_rbg0_rotation_read_control(uint16_t rprctl) {
    RPRCTL = rprctl;
    g_last_rbg0_rprctl_written = rprctl;
}

void set_rbg0_coefficient_control(uint16_t ktctl) {
    KTCTL = ktctl;
    g_last_rbg0_ktctl_written = ktctl;
}

void set_rbg0_ktaof(uint16_t ktaof) {
    KTAOF = ktaof;
}

void set_rbg0_priority(uint8_t priority) {
    const uint16_t prir = static_cast<uint16_t>((PRIR & 0xFFF8u) | (priority & 0x07u));
    PRIR = prir;
    g_last_rbg0_prir_written = prir;
}

void set_rbg0_sprite_priority(uint8_t priority) {
    g_sprite_priority = static_cast<uint8_t>(priority & 7u);
    const uint16_t prisa = g_shadow_active
        ? sprite_shadow::prisa_word(g_sprite_priority, g_shadow_priority)
        : static_cast<uint16_t>((priority & 0x07u) | ((priority & 0x07u) << 8u));
    g_last_prisa_written = prisa;
    PRISA = prisa_value();
    if (g_hires || g_sprite_fb8) SPCTL = sprite_type_bits();
}

void set_nbg0_priority(uint8_t priority) {
    PRINA = saturn::core::compose_nbg0_priority(PRINA, priority);
    g_last_nbg0_prina_written = PRINA;
}

void set_sprite_priority(uint8_t priority) {
    /* computed, not read back: PRISA is write-only on hardware. While the
     * shadow mode owns selector 1, only selector 0 changes. */
    g_sprite_priority = static_cast<uint8_t>(priority & 7u);
    g_last_prisa_written = g_shadow_active
        ? sprite_shadow::prisa_word(g_sprite_priority, g_shadow_priority)
        : saturn::core::compose_sprite_priority(priority);
    PRISA = prisa_value();
    if (g_hires || g_sprite_fb8) SPCTL = sprite_type_bits();
}

SpriteShadowResult set_sprite_shadow(uint8_t mode, uint8_t targets, bool transparent,
                                     uint8_t base_priority, uint8_t shadow_priority) {
    const sprite_shadow::ConfigStatus status = sprite_shadow::validate_config(
        mode, targets, transparent ? 1u : 0u, base_priority, shadow_priority,
        g_hires, sprite_8bit());
    if (status == sprite_shadow::ConfigStatus::InvalidArg) return SpriteShadowResult::InvalidArg;
    if (status == sprite_shadow::ConfigStatus::Unsupported) return SpriteShadowResult::Unsupported;
    if (status == sprite_shadow::ConfigStatus::Off) {
        disable_sprite_shadow();
        return SpriteShadowResult::Ok;
    }
    /* SPCTL and PRISA have a single owner. The palette priority, palette
     * window and palette CC features all drive the same registers, and the
     * VDP1 sprite colour-calculation module claims SPCTL/PRISA too. */
    if (g_palette_priorities || g_palette_window || g_palette_cc ||
        saturn::hal::vdp2_color_calc::enabled()) {
        return SpriteShadowResult::Busy;
    }

    g_shadow_active = true;
    g_shadow_mode = mode;
    g_shadow_targets = static_cast<uint8_t>(targets & sprite_shadow::kTargetMask);
    g_shadow_transparent = transparent;
    g_shadow_priority = static_cast<uint8_t>(shadow_priority & 7u);
    g_sprite_priority = static_cast<uint8_t>(base_priority & 7u);
    g_shadow_sdctl = sprite_shadow::sdctl_word(g_shadow_targets, g_shadow_transparent);
    g_last_prisa_written = sprite_shadow::prisa_word(g_sprite_priority, g_shadow_priority);
    SPCTL = sprite_type_bits();
    SDCTL = g_shadow_sdctl;
    PRISA = g_last_prisa_written;
    PRISB = 0u;
    PRISC = 0u;
    PRISD = 0u;
    return SpriteShadowResult::Ok;
}

void disable_sprite_shadow() {
    if (!g_shadow_active) {
        SDCTL = 0x0000u;
        return;
    }
    g_shadow_active = false;
    g_shadow_mode = 0u;
    g_shadow_targets = 0u;
    g_shadow_transparent = false;
    g_shadow_sdctl = 0u;
    SDCTL = 0x0000u;
    SPCTL = sprite_type_bits();
    g_last_prisa_written = saturn::core::compose_sprite_priority(g_sprite_priority);
    PRISA = g_last_prisa_written;
    PRISB = 0u;
    PRISC = 0u;
    PRISD = 0u;
}

bool sprite_shadow_active() {
    return g_shadow_active;
}

void set_color_calc_control(uint16_t ccctl) {
    g_last_ccctl_written = ccctl;
    CCCTL = ccctl_value();
}

void set_color_offset(uint8_t bank, uint16_t r, uint16_t g, uint16_t b) {
    uint16_t* words = &g_last_color_offset_written[bank == 0u ? 2u : 5u];
    words[0] = r;
    words[1] = g;
    words[2] = b;
    if (bank == 0u) {
        COAR = r;
        COAG = g;
        COAB = b;
    } else {
        COBR = r;
        COBG = g;
        COBB = b;
    }
}

void set_color_offset_layers(uint16_t clofen, uint16_t clofsl) {
    g_last_color_offset_written[0] = clofen;
    g_last_color_offset_written[1] = clofsl;
    CLOFEN = clofen;
    CLOFSL = clofsl;
}

void set_sprite_priority_pair(uint8_t normal_priority, uint8_t faded_priority) {
    /* PRISA is replayed by commit_layers() every frame. Without updating
     * that shadow, the generic commit resets selector 1 from faded to normal
     * priority before color-calc's separate VBlank commit can restore it.
     * On a busy SH-2 that second commit waits for another VBlank, producing
     * alternating opaque/faded frames on otherwise stationary geometry.
     * While shadow mode owns selector 1, a colour-calc disable/commit must
     * not put the ordinary priority back into that selector. */
    g_last_prisa_written = g_shadow_active
        ? sprite_shadow::prisa_word(g_sprite_priority, g_shadow_priority)
        : static_cast<uint16_t>((normal_priority & 0x07u) |
                                (static_cast<uint16_t>(faded_priority & 0x07u) << 8u));
    PRISA = prisa_value();
}

void upload_rbg0_rotation_params(uint32_t rot_param_word_offset, const uint16_t* params, uint32_t word_count) {
    if (params == nullptr || word_count == 0u) {
        return;
    }
    if (word_count > saturn::core::kRbg0RotationParamWordCount) {
        return;
    }
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }
    write_vram_words(rot_param_word_offset, params, word_count);
}

void set_rbg0_scroll(uint32_t rot_param_word_offset,
                     int32_t xst_int, int32_t xst_frac,
                     int32_t yst_int, int32_t yst_frac) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;

    vram[rot_param_word_offset + saturn::core::kRbg0ScrollWordOffset] = static_cast<uint16_t>(xst_int & 0x1FFFu);
    vram[rot_param_word_offset + saturn::core::kRbg0ScrollFracWordOffset] = static_cast<uint16_t>(xst_frac & 0xFFFFu);
    vram[rot_param_word_offset + saturn::core::kRbg0ScrollYWordOffset] = static_cast<uint16_t>(yst_int & 0x1FFFu);
    vram[rot_param_word_offset + saturn::core::kRbg0ScrollYFracWordOffset] = static_cast<uint16_t>(yst_frac & 0xFFFFu);
}

void set_rbg0_rotation_matrix(uint32_t rot_param_word_offset,
                              int32_t angle_x, int32_t angle_y, int32_t angle_z) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;
    const uint32_t base = rot_param_word_offset + saturn::core::kRbg0MatrixWordOffset;

    double sin_x = 0.0;
    double cos_x = 1.0;
    double sin_y = 0.0;
    double cos_y = 1.0;
    double sin_z = 0.0;
    double cos_z = 1.0;

    sincos_degrees(angle_x, sin_x, cos_x);
    sincos_degrees(angle_y, sin_y, cos_y);
    sincos_degrees(angle_z, sin_z, cos_z);

    /* ZYX rotation order: pitch (X), yaw (Y), roll (Z). */
    const double a = cos_z * cos_y;
    const double b = (cos_z * sin_y * sin_x) - (sin_z * cos_x);
    const double c = (cos_z * sin_y * cos_x) + (sin_z * sin_x);
    const double d = sin_z * cos_y;
    const double e = (sin_z * sin_y * sin_x) + (cos_z * cos_x);
    const double f = (sin_z * sin_y * cos_x) - (cos_z * sin_x);

    write_fx16_pair(vram, base + 0u, a);
    write_fx16_pair(vram, base + 2u, b);
    write_fx16_pair(vram, base + 4u, c);
    write_fx16_pair(vram, base + 6u, d);
    write_fx16_pair(vram, base + 8u, e);
    write_fx16_pair(vram, base + 10u, f);
}

void set_rbg0_viewpoint(uint32_t rot_param_word_offset,
                        int32_t px, int32_t py, int32_t pz) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;
    const uint32_t base = rot_param_word_offset + saturn::core::kRbg0ViewpointWordOffset;

    /* Viewpoint is stored as signed integer-only fields. */
    vram[base + 0] = static_cast<uint16_t>(static_cast<int16_t>(px >> 16u));
    vram[base + 1] = static_cast<uint16_t>(static_cast<int16_t>(py >> 16u));
    vram[base + 2] = static_cast<uint16_t>(static_cast<int16_t>(pz >> 16u));
}

void set_rbg0_center(uint32_t rot_param_word_offset,
                     int32_t cx, int32_t cy, int32_t cz) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;
    const uint32_t base = rot_param_word_offset + saturn::core::kRbg0CenterWordOffset;

    /* Center is stored as signed integer-only fields. */
    vram[base + 0] = static_cast<uint16_t>(static_cast<int16_t>(cx >> 16u));
    vram[base + 1] = static_cast<uint16_t>(static_cast<int16_t>(cy >> 16u));
    vram[base + 2] = static_cast<uint16_t>(static_cast<int16_t>(cz >> 16u));
}

void set_rbg0_scaling(uint32_t rot_param_word_offset,
                      int32_t kx, int32_t ky) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;
    const uint32_t base = rot_param_word_offset + saturn::core::kRbg0ScalingWordOffset;

    /* Scaling uses a fixed-point split across the two words. */
    vram[base + 0] = static_cast<uint16_t>((kx >> 16u) & 0x7FFFu);
    vram[base + 1] = static_cast<uint16_t>(kx & 0xFFFFu);
    vram[base + 2] = static_cast<uint16_t>((ky >> 16u) & 0x7FFFu);
    vram[base + 3] = static_cast<uint16_t>(ky & 0xFFFFu);
}

/* Set screen vertical coordinate increments (ΔXst, ΔYst).
 * For a normal 1:1 2D bitmap: ΔXst = 0, ΔYst = 1.0.
 */
void set_rbg0_vertical_increments(uint32_t rot_param_word_offset,
                                   int32_t dxst_int, int32_t dxst_frac,
                                   int32_t dyst_int, int32_t dyst_frac) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;

    vram[rot_param_word_offset + saturn::core::kRbg0DScrollWordOffset] = static_cast<uint16_t>(dxst_int & 0x07FFu);
    vram[rot_param_word_offset + saturn::core::kRbg0DScrollFracWordOffset] = static_cast<uint16_t>(dxst_frac & 0xFFFFu);
    vram[rot_param_word_offset + saturn::core::kRbg0DScrollYWordOffset] = static_cast<uint16_t>(dyst_int & 0x07FFu);
    vram[rot_param_word_offset + saturn::core::kRbg0DScrollYFracWordOffset] = static_cast<uint16_t>(dyst_frac & 0xFFFFu);
}

/* Set screen horizontal coordinate increments (ΔX, ΔY).
 * For a normal 1:1 2D bitmap: ΔX = 1.0, ΔY = 0.
 * Integer field is 9-bit signed, fraction is 10-bit.
 */
void set_rbg0_coordinate_increments(uint32_t rot_param_word_offset,
                                     int32_t dx_int, int32_t dx_frac,
                                     int32_t dy_int, int32_t dy_frac) {
    if (saturn::core::validate_rbg0_rotation_table_offset(rot_param_word_offset) != SAT_OK) {
        return;
    }

    volatile uint16_t* vram = VDP2_VRAM_16;

    vram[rot_param_word_offset + saturn::core::kRbg0DotStepWordOffset] = static_cast<uint16_t>(dx_int & 0x07FFu);
    vram[rot_param_word_offset + saturn::core::kRbg0DotStepFracWordOffset] = static_cast<uint16_t>(dx_frac & 0xFFFFu);
    vram[rot_param_word_offset + saturn::core::kRbg0DotStepYWordOffset] = static_cast<uint16_t>(dy_int & 0x07FFu);
    vram[rot_param_word_offset + saturn::core::kRbg0DotStepYFracWordOffset] = static_cast<uint16_t>(dy_frac & 0xFFFFu);
}

}  // namespace saturn::hal::vdp2
