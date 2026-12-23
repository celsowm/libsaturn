#ifndef SATURN_HAL_VDP2_COMPOSE_LOGIC_HPP
#define SATURN_HAL_VDP2_COMPOSE_LOGIC_HPP

#include <stdint.h>

/* Pure VDP2 composition policy: the two normal windows (W0, W1) and their line
 * window tables, the per-screen window control, mosaic, and the per-screen
 * colour calculation enables and ratios (manual chapters 8, 4.11 and 12).
 * No register access, so host tests cover it. */
namespace saturn::hal::vdp2::compose {

/* Screens a window can be applied to (WCTLA-WCTLD). The colour calculation
 * window switches colour calculation off where it is not "enabled". */
enum Screen : uint8_t {
    kNbg0 = 0, kNbg1 = 1, kNbg2 = 2, kNbg3 = 3, kRbg0 = 4, kSprite = 5, kColorCalc = 6
};
constexpr uint8_t kScreenCount = 7u;

/* Where a screen is SHOWN relative to a window. The hardware describes the
 * opposite: its window area is the part made transparent (ymir and the manual's
 * "transparency processing window"), and several windows combine by OR/AND on
 * that transparent area. screen_byte() translates, by De Morgan: shown inside
 * is transparent outside, and "shown in both" (AND) is "transparent in either"
 * (OR). Measured on Ymir with a line window and a rectangle. */
enum Area : uint8_t { kAreaOff = 0, kAreaInside = 1, kAreaOutside = 2 };

struct ScreenWindow {
    uint8_t w0;          /* Area */
    uint8_t w1;          /* Area */
    bool logic_and;      /* shown where both windows say so (true) or where either does */
    uint8_t sw;          /* Area of the sprite window (palette window sprites) */
};

/* A window rectangle in TV dots, start and end inclusive. In normal (non
 * hi-res) mode the horizontal registers drop the least significant bit, so
 * an x coordinate is stored shifted left by one. */
struct Rect {
    uint16_t x0, y0, x1, y1;
};

struct Window {
    Rect rect;
    bool line;                  /* horizontal extent comes from a per-line table */
    uint32_t line_table;        /* byte address in VRAM, a multiple of 4 */
};

constexpr uint16_t kMaxX = 1023u;
constexpr uint16_t kMaxY = 511u;

inline uint16_t encode_x(uint16_t x, bool hires) {
    return static_cast<uint16_t>((hires ? x : static_cast<uint16_t>(x << 1u)) & 0x03FFu);
}

inline uint16_t encode_y(uint16_t y) {
    return static_cast<uint16_t>(y & 0x01FFu);
}

/* Register words of one window: WPSX, WPSY, WPEX, WPEY. */
inline void encode_rect(const Rect& r, bool hires, uint16_t out[4]) {
    out[0] = encode_x(r.x0, hires);
    out[1] = encode_y(r.y0);
    out[2] = encode_x(r.x1, hires);
    out[3] = encode_y(r.y1);
}

/* A rectangle the hardware can express. A start beyond its end is legal (the
 * whole screen is outside the window), so only the range is checked. */
inline bool rect_valid(const Rect& r) {
    return r.x0 <= kMaxX && r.x1 <= kMaxX && r.y0 <= kMaxY && r.y1 <= kMaxY;
}

/* Line window table words: start then end of each line, the same 10-bit
 * horizontal coding as the position registers. */
inline uint16_t encode_span_word(uint16_t x, bool hires) {
    return encode_x(x, hires);
}

/* LWTAnU/LWTAnL from a byte address: the table address is a word address
 * (byte / 2) with bit 0 fixed at 0, bit 15 of the upper word enabling it. */
inline void encode_line_table(uint32_t byte_address, uint16_t* upper, uint16_t* lower) {
    const uint32_t words = byte_address >> 1u;
    *upper = static_cast<uint16_t>(0x8000u | ((words >> 16u) & 0x0007u));
    *lower = static_cast<uint16_t>(words & 0xFFFEu);
}

inline bool line_table_valid(uint32_t byte_address) {
    return (byte_address & 3u) == 0u && byte_address < 0x80000u;
}

/* Bytes of a line window table for `lines` lines. */
inline uint32_t line_table_bytes(uint32_t lines) {
    return lines * 4u;
}

/* One screen's byte of the window control registers: bit 0 W0 area, 1 W0
 * enable, 2 W1 area, 3 W1 enable, 4 SW area, 5 SW enable, 7 logic. The
 * sprite window (SW) exists only with palette window sprites on.
 * The register bits describe the transparent part (area bit 1 = outside the
 * window, logic bit 1 = AND), so both are the inverse of "shown". */
inline uint16_t screen_byte(const ScreenWindow& s) {
    uint16_t v = 0u;
    if (s.w0 != kAreaOff) v = static_cast<uint16_t>(v | 0x02u | (s.w0 == kAreaInside ? 0x01u : 0u));
    if (s.w1 != kAreaOff) v = static_cast<uint16_t>(v | 0x08u | (s.w1 == kAreaInside ? 0x04u : 0u));
    if (s.sw != kAreaOff) v = static_cast<uint16_t>(v | 0x20u | (s.sw == kAreaInside ? 0x10u : 0u));
    if (s.w0 != kAreaOff || s.w1 != kAreaOff || s.sw != kAreaOff) {
        if (!s.logic_and) v = static_cast<uint16_t>(v | 0x80u);
    }
    return v;
}

/* The sprite screen's own SW bits (WCTLC 13-12) while palette window sprites
 * are on: SPSWE with the area "inside" transparent, so the dots that make the
 * window are not shown themselves (a GBA OBJ window sprite is never drawn). */
constexpr uint16_t kWctlcSpriteHidesWindow = 0x2000u;

/* WCTLD's low byte, the rotation parameter window (manual 8.2): RBG0 shows
 * image B inside the effective area and A outside. Unlike a transparency
 * window nothing is inverted: `Area` says where B is drawn, and logic_and is
 * the register's own logic bit. There is no sprite window here, and with
 * both windows off the logic bit stays 0 (AND would make the whole screen
 * the effective area). */
inline uint16_t rotation_window_byte(const ScreenWindow& s) {
    uint16_t v = 0u;
    if (s.w0 != kAreaOff) v = static_cast<uint16_t>(v | 0x02u | (s.w0 == kAreaOutside ? 0x01u : 0u));
    if (s.w1 != kAreaOff) v = static_cast<uint16_t>(v | 0x08u | (s.w1 == kAreaOutside ? 0x04u : 0u));
    if (v != 0u && s.logic_and) v = static_cast<uint16_t>(v | 0x80u);
    return v;
}

/* WCTLA..WCTLD. The rotation parameter window (low byte of WCTLD) is left
 * clear here; the caller ORs rotation_window_byte() into out[3]. */
inline void compose_wctl(const ScreenWindow screens[kScreenCount], uint16_t out[4]) {
    static const uint8_t reg[kScreenCount] = {0u, 0u, 1u, 1u, 2u, 2u, 3u};
    static const uint8_t shift[kScreenCount] = {0u, 8u, 0u, 8u, 0u, 8u, 8u};
    out[0] = out[1] = out[2] = out[3] = 0u;
    for (uint8_t i = 0u; i < kScreenCount; ++i) {
        out[reg[i]] = static_cast<uint16_t>(out[reg[i]] | (screen_byte(screens[i]) << shift[i]));
    }
}

/* ------------------------------------------------------------------ */
/* Mosaic                                                               */
/* ------------------------------------------------------------------ */

constexpr uint8_t kMosaicMin = 1u;
constexpr uint8_t kMosaicMax = 16u;

inline bool mosaic_valid(uint8_t width, uint8_t height) {
    return width >= kMosaicMin && width <= kMosaicMax && height >= kMosaicMin && height <= kMosaicMax;
}

/* MZCTL: vertical size (bits 15-12) and horizontal size (11-8), each size-1;
 * per-screen enables N0-N3 in bits 3-0 and RBG0 in bit 4. A mask of 0 leaves
 * the sizes in place with every screen off. */
inline uint16_t compose_mzctl(uint8_t width, uint8_t height, uint8_t screen_mask) {
    return static_cast<uint16_t>(((static_cast<uint16_t>(height - 1u) & 0x0Fu) << 12u) |
                                 ((static_cast<uint16_t>(width - 1u) & 0x0Fu) << 8u) |
                                 (screen_mask & 0x1Fu));
}

/* ------------------------------------------------------------------ */
/* Colour calculation per screen                                        */
/* ------------------------------------------------------------------ */

/* CCRNA..CCRLB order: N0 N1 | N2 N3 | R0 | LNCL BACK. The ratio register
 * selects top:second weights of (31 - r) : (r + 1), in 32nds: 0 is 31:1 and
 * 31 is 0:32. */
constexpr uint8_t kMaxRatio = 31u;

struct ScreenRatios {
    uint8_t nbg[4];
    uint8_t rbg0;
    uint8_t line_color;
    uint8_t back;
};

/* CCCTL bits 0-5: N0CCEN-N3CCEN, R0CCEN, LCCCEN. The sprite bit (6) and the
 * ratio-mode and add bits belong to the sprite colour calculation module. */
constexpr uint16_t kCcctlLayerMask = 0x003Fu;
/* CCCTL bit 8 (CCMD): every colour calculation adds the two images and
 * saturates instead of mixing them by ratio. One bit for the whole screen. */
constexpr uint16_t kCcctlAdd = 0x0100u;
/* CCCTL bit 10 (EXCCEN): extended colour calculation chains top+second+fourth
 * (NBG0+NBG1+NBG2, RBG0+NBG3, etc.); requires normal TV mode and disables
 * line colour insert. Setting it disables BOKEN - they share BOKEN's bit
 * group and are mutually exclusive per the manual. */
constexpr uint16_t kCcctlExccen = 0x0400u;
/* CCCTL bit 15 (BOKEN): the hardware blur operates on the screen BOKN2..0
 * selects (0 sprite, 1 RBG0, 2 NBG0/RBG1, 4 NBG1/EXBG, 5 NBG2, 6 NBG3).
 * Requires normal TV mode and CRAM mode 0. Setting it disables EXCCEN. */
constexpr uint16_t kCcctlBoken = 0x8000u;
/* CCCTL bits 14-12 (BOKN2..0): which screen gets BOKEN's blur. The BOKN value
 * is shifted left by 12. */
constexpr uint16_t kCcctlBoknShift = 12u;

/* The two CCCTL extras, as shadow state: extended colour calculation and
 * hardware blur. The hardware ignores EXCCEN while BOKEN is 1 (manual p12_14),
 * so the shadow keeps at most one of them on and the composed CCCTL word can
 * never carry both. EXCCEN needs normal TV mode - not hi-res, not dedicated
 * monitor mode (p12_12, p12_14) - and is legal while the line colour screen
 * is inserted (that is the manual's four-screen cascade, table 12.2). BOKEN
 * needs normal TV mode and CRAM mode 0 and excludes the line colour screen
 * (p12_13). */
struct CcctlExtras {
    bool extended;
    bool blur;
    uint8_t blur_screen;   /* BOKN 0..6, meaningful only while blur is on */
};

/* BOKN 3 and 7 are setting-prohibited (p12_14). */
inline bool blur_screen_valid(uint8_t screen) {
    return screen <= 6u && screen != 3u;
}

enum CcctlExtrasResult : uint8_t {
    kExtrasOk = 0u,
    kExtrasHires,         /* normal TV mode only */
    kExtrasCramMode,      /* BOKEN needs CRAM mode 0 */
    kExtrasLineColor,     /* BOKEN excludes the line colour screen */
    kExtrasBlurScreen     /* setting-prohibited BOKN value */
};

/* Turning one extra on clears the other. A refusal leaves the state
 * untouched, so a failed call never disturbs a live configuration. */
inline CcctlExtrasResult extras_set_extended(CcctlExtras& extras, bool enabled, bool hires) {
    if (!enabled) {
        extras.extended = false;
        return kExtrasOk;
    }
    if (hires) return kExtrasHires;
    extras.blur = false;
    extras.extended = true;
    return kExtrasOk;
}

inline CcctlExtrasResult extras_set_blur(CcctlExtras& extras, uint8_t screen, bool enabled,
                                         bool hires, uint8_t cram_mode, bool line_color_used) {
    if (!blur_screen_valid(screen)) return kExtrasBlurScreen;
    if (!enabled) {
        extras.blur = false;
        return kExtrasOk;
    }
    if (hires) return kExtrasHires;
    if (cram_mode != 0u) return kExtrasCramMode;
    if (line_color_used) return kExtrasLineColor;
    extras.extended = false;
    extras.blur = true;
    extras.blur_screen = screen;
    return kExtrasOk;
}

/* The CCCTL bits the extras own: BOKEN with its BOKN screen, or EXCCEN. */
inline uint16_t extras_word(const CcctlExtras& extras) {
    if (extras.blur) {
        return static_cast<uint16_t>(kCcctlBoken |
                                     ((extras.blur_screen & 0x7u) << kCcctlBoknShift));
    }
    return extras.extended ? kCcctlExccen : 0u;
}

inline uint16_t ratio_word(uint8_t low, uint8_t high) {
    return static_cast<uint16_t>((low & 0x1Fu) | ((high & 0x1Fu) << 8u));
}

inline void compose_ratios(const ScreenRatios& r, uint16_t out[4]) {
    out[0] = ratio_word(r.nbg[0], r.nbg[1]);
    out[1] = ratio_word(r.nbg[2], r.nbg[3]);
    out[2] = ratio_word(r.rbg0, 0u);
    out[3] = ratio_word(r.line_color, r.back);
}

/* Weights of the top and second images, in 32nds, that a ratio register
 * value selects (table of the colour calculation ratio bits). */
inline uint8_t top_weight(uint8_t ratio) {
    return static_cast<uint8_t>(31u - (ratio & 0x1Fu));
}

inline uint8_t second_weight(uint8_t ratio) {
    return static_cast<uint8_t>((ratio & 0x1Fu) + 1u);
}

/* Ratio register value whose second image weight is nearest to
 * `second_32nds` (1..32); values outside are clamped. */
inline uint8_t ratio_for_second(uint8_t second_32nds) {
    if (second_32nds < 1u) return 0u;
    if (second_32nds > 32u) return kMaxRatio;
    return static_cast<uint8_t>(second_32nds - 1u);
}

/* Palette sprites (sprite type 1) mixed by colour: SPCTL's condition SPCCCS = 3
 * (bits 13-12) mixes the sprite dots whose CRAM colour has its MSB set, by the
 * ratio register (CCRSA-CCRSB) the dot's colour calculation bits 12-11 select;
 * CCCTL bit 6 (SPCCEN) turns it on. */
constexpr uint16_t kSpctlType1 = 0x0001u;
constexpr uint16_t kSpctlCondColorMsb = 0x3000u;
constexpr uint16_t kCcctlSprite = 0x0040u;

/* Palette window sprites: type 3 keeps type 1's colour calculation bits
 * (12-11) and dot colour (10-0) and the low two priority bits (14-13), and
 * turns bit 15 into SD, the sprite window bit (SPWINEN, SPCTL bit 4). So
 * selectors 0-3 mean the same in both types. */
constexpr uint16_t kSpctlType3 = 0x0003u;
constexpr uint16_t kSpctlWindow = 0x0010u;

inline uint16_t palette_sprite_spctl(bool msb_color_calc, bool window = false) {
    return static_cast<uint16_t>((window ? (kSpctlType3 | kSpctlWindow) : kSpctlType1) |
                                 (msb_color_calc ? kSpctlCondColorMsb : 0u));
}

/* Hi-res sprites (type C, SPCTL 0x000C): all eight framebuffer bits are the
 * dot colour and bit 7 also selects the priority register (S0PRIN for codes
 * 0-127, S1PRIN for 128-255). Colour calculation picks its dots with SPCTL's
 * condition SPCCCS (bits 13-12) against SPCCN (bits 10-8): "priority >= 0"
 * takes every dot; "priority == S1PRIN" takes codes 128-255 only, given
 * PRISA with S0PRIN one below S1PRIN. Type C has no ratio-select bits, so
 * its dots mix by CCRSA's S0CCRT. */
enum HiresSpriteCc : uint8_t {
    kHiresSpriteCcOff = 0u,
    kHiresSpriteCcAll = 1u,
    kHiresSpriteCcHighCodes = 2u
};
constexpr uint16_t kSpctlTypeC = 0x000Cu;
constexpr uint16_t kSpctlCondEqual = 0x1000u;    /* SPCCCS = 01 */
constexpr uint16_t kSpctlCondAtLeast = 0x2000u;  /* SPCCCS = 10 */

/* PRISA for the mode: unchanged, except that HIGH_CODES gives codes 128-255
 * their own priority. It keeps the sprite's priority p for those (the lit
 * ones) and puts 0-127 one below, or one above when p < 2 (priority 0 is
 * transparent). */
inline uint16_t hires_sprite_prisa(uint16_t prisa, uint8_t mode) {
    if (mode != kHiresSpriteCcHighCodes) return prisa;
    const uint16_t p = static_cast<uint16_t>(prisa & 7u);
    if (p >= 2u) return static_cast<uint16_t>((p - 1u) | (p << 8u));
    const uint16_t q = p == 0u ? 1u : p;
    return static_cast<uint16_t>(q | ((q + 1u) << 8u));
}

inline uint16_t hires_sprite_spctl(uint16_t prisa, uint8_t mode) {
    if (mode == kHiresSpriteCcAll) return static_cast<uint16_t>(kSpctlTypeC | kSpctlCondAtLeast);
    if (mode == kHiresSpriteCcHighCodes) {
        const uint16_t lit = static_cast<uint16_t>((hires_sprite_prisa(prisa, mode) >> 8u) & 7u);
        return static_cast<uint16_t>(kSpctlTypeC | kSpctlCondEqual | (lit << 8u));
    }
    return kSpctlTypeC;
}

/* LNCLEN bit 5 (SPLCEN): the line colour screen is inserted under the sprite
 * layer; bits 0-4 are NBG0-NBG3 and RBG0. */
constexpr uint16_t kLnclenSprite = 0x0020u;

/* CRAM address offsets (CRAOFA/CRAOFB): a palette screen's colour address
 * gets its 3-bit bank added to the top three of its 11 bits, so in CRAM modes
 * 0 and 1 each bank is 256 colours (0x200 bytes). CRAOFA holds NBG0-NBG3 in
 * bits 2-0, 6-4, 10-8 and 14-12; CRAOFB RBG0 in bits 2-0 and the sprites in
 * bits 6-4. Screens are sat_vdp2_screen_t 0-5. */
struct CramBanks {
    uint16_t craofa;
    uint16_t craofb;
};

inline CramBanks with_cram_bank(CramBanks banks, uint8_t screen, uint8_t bank) {
    const uint16_t value = static_cast<uint16_t>(bank & 0x7u);
    if (screen < 4u) {
        const uint16_t shift = static_cast<uint16_t>(4u * screen);
        banks.craofa = static_cast<uint16_t>((banks.craofa & ~(0x7u << shift)) | (value << shift));
    } else if (screen == 4u) {
        banks.craofb = static_cast<uint16_t>((banks.craofb & ~0x0007u) | value);
    } else if (screen == 5u) {
        banks.craofb = static_cast<uint16_t>((banks.craofb & ~0x0070u) | (value << 4u));
    }
    return banks;
}

}  // namespace saturn::hal::vdp2::compose

#endif  // SATURN_HAL_VDP2_COMPOSE_LOGIC_HPP
