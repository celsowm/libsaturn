#ifndef SATURN_HAL_VDP1_COLOR_BANK_HPP
#define SATURN_HAL_VDP1_COLOR_BANK_HPP

#include "saturn/vdp1.h"
#include "saturn/vdp2_alloc.h"

namespace saturn::hal::vdp1 {

/* Private P1 probe contract: Type 0, 16-bit mixed RGB/palette framebuffer,
 * CRAM mode 1, zero sprite palette offset and no sprite colour calculation.
 * The caller verifies the live VDP2 configuration and retains the range
 * and immutable pattern until the last displayed frame retires. */
struct ColorBankWords {
    uint16_t pmod;
    uint16_t colr;
};

inline sat_result_t encode_color_bank(const sat_vdp2_palette_range_t& range,
                                      uint16_t flags, bool profile_ok,
                                      ColorBankWords* out) {
    if (!out || (range.count != 64u && range.count != 128u) ||
        range.bank < 1u || range.bank > 7u ||
        (range.code & (range.count - 1u)) != 0u ||
        static_cast<uint32_t>(range.code) + range.count > 256u)
        return SAT_ERR_INVALID_ARG;
    /* P1 permits flips only. SPD stays clear and ECD is set; max index is
     * usable except when the final bank would include VDP2 normal shadow. */
    constexpr uint16_t allowed = SAT_SPRITE_FLAG_FLIP_H | SAT_SPRITE_FLAG_FLIP_V;
    if (!profile_ok || (flags & ~allowed) != 0u) return SAT_ERR_UNSUPPORTED;
    const uint16_t base = static_cast<uint16_t>(range.bank * 256u + range.code);
    /* VDP2 manual 14.1: 11-bit dot code 0x7FE is normal shadow even
     * for Type 0. Refuse the complete bank instead of silently losing
     * a normal-map entry. A later allocator policy can avoid that range. */
    if (base <= 0x07FEu && static_cast<uint32_t>(base) + range.count > 0x07FEu)
        return SAT_ERR_UNSUPPORTED;
    out->pmod = range.count == 64u ? 0x0090u : 0x0098u;
    out->colr = static_cast<uint16_t>(0x4000u | base);
    return SAT_OK;
}

}  // namespace saturn::hal::vdp1
#endif
