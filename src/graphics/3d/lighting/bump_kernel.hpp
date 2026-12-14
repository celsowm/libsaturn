#ifndef SATURN_GRAPHICS_3D_LIGHTING_BUMP_KERNEL_HPP
#define SATURN_GRAPHICS_3D_LIGHTING_BUMP_KERNEL_HPP

#include <stdint.h>
#include "saturn/core.h"

namespace saturn::graphics::bump {

constexpr int32_t kOne = 16384;
constexpr int32_t kUnitSquared = kOne * kOne;
/* Accept quantized unit vectors within 1% of squared unit length.
 * All components are individually bounded before multiplication. */
constexpr int32_t kUnitTolerance = kUnitSquared / 100;

struct VecQ14 { int16_t x, y, z; };
struct Entry { uint8_t r, g, b; VecQ14 normal; };
struct Light {
    VecQ14 direction;  // normalized tangent-space surface-to-light
    VecQ14 halfway;    // normalized tangent-space L+V, or zero
    uint16_t ambient, diffuse, specular; // unsigned Q14, each <= 1
    uint8_t shininess; // 1, 2, 4, 8, 16, 32, 64
    uint8_t terminator; // integer multiplier 1..4
};

inline bool zero(VecQ14 v) { return v.x == 0 && v.y == 0 && v.z == 0; }
inline bool component_valid(int16_t x) { return x >= -kOne && x <= kOne; }
inline bool unit(VecQ14 v) {
    if (!component_valid(v.x) || !component_valid(v.y) ||
        !component_valid(v.z)) return false;
    const int32_t norm = static_cast<int32_t>(v.x) * v.x +
        static_cast<int32_t>(v.y) * v.y + static_cast<int32_t>(v.z) * v.z;
    return norm >= kUnitSquared - kUnitTolerance &&
           norm <= kUnitSquared + kUnitTolerance;
}
inline uint32_t clamp_unit(int32_t v) {
    return v <= 0 ? 0u : v >= kOne ? static_cast<uint32_t>(kOne)
                                 : static_cast<uint32_t>(v);
}
/* All arguments to the internal arithmetic are validated Q14 vectors or
 * nonnegative unit scalars. Worst case dot sum is 3*2^28, below INT32_MAX.
 * No signed right shift, floating point, division by a vector length or
 * 64-bit operations in the per-entry arithmetic. */
inline uint32_t dot_positive(VecQ14 a, VecQ14 b) {
    const int32_t sum = static_cast<int32_t>(a.x) * b.x +
        static_cast<int32_t>(a.y) * b.y + static_cast<int32_t>(a.z) * b.z;
    return sum <= 0 ? 0u : clamp_unit((sum + kOne / 2) / kOne);
}
inline uint32_t mul_unit(uint32_t a, uint32_t b) {
    return (a * b + kOne / 2u) / kOne;
}
inline uint32_t pow_unit(uint32_t a, uint8_t exponent) {
    while (exponent > 1u) {
        a = mul_unit(a, a);
        exponent >>= 1u;
    }
    return a;
}
inline bool valid_light(const Light& light) {
    const unsigned p = light.shininess;
    return (unit(light.direction) || zero(light.direction)) &&
        (unit(light.halfway) || zero(light.halfway)) &&
        light.ambient <= kOne && light.diffuse <= kOne &&
        light.specular <= kOne && p != 0u && p <= 64u &&
        (p & (p - 1u)) == 0u &&
        light.terminator >= 1u && light.terminator <= 4u;
}
/* Byte-domain RGB888 albedo (not linear-light). Convert to the VDP2
 * RGB555 word with R in bits 4..0, G 9..5, B 14..10; bit 15 clear.
 * brightness may be <= 2 in Q14. spec is <= 1 in Q14.
 * Numerator after saturation is bounded by 255*16384*31. */
inline uint16_t channel(uint8_t albedo, uint32_t brightness, uint32_t spec) {
    constexpr uint32_t white = 255u * kOne;
    uint32_t value = static_cast<uint32_t>(albedo) * brightness + 255u * spec;
    if (value > white) value = white;
    return static_cast<uint16_t>((value * 31u + white / 2u) / white);
}

inline uint16_t shade(const Entry& entry, const Light& light, uint32_t gate) {
    const uint32_t d = dot_positive(entry.normal, light.direction);
    const uint32_t diffuse = mul_unit(mul_unit(light.diffuse, gate), d);
    const uint32_t brightness = light.ambient + diffuse;
    const uint32_t spec = light.specular == 0u || gate == 0u ? 0u :
        mul_unit(mul_unit(light.specular, gate),
                 pow_unit(dot_positive(entry.normal, light.halfway), light.shininess));
    return static_cast<uint16_t>(channel(entry.r, brightness, spec) |
        (channel(entry.g, brightness, spec) << 5u) |
        (channel(entry.b, brightness, spec) << 10u));
}

/* Private reference palette kernel: output has capacity entries (64 or
 * 128), source has count opaque entries (1..capacity-1), no overlap.
 * Preflight every input before writing. Zero and unused entries are
 * deterministic zero. No register writes, allocation or scene state.
 * A zero light vector produces ambient only; zero half-vector disables
 * specular. Caller constructs/normalizes tangent vectors once per face. */
inline sat_result_t build_palette(const Entry* entries, uint16_t count,
        uint16_t capacity, const Light& light, uint16_t* out) {
    if (!entries || !out || (capacity != 64u && capacity != 128u) ||
        count == 0u || count >= capacity || !valid_light(light))
        return SAT_ERR_INVALID_ARG;
    for (uint16_t i = 0; i < count; ++i)
        if (!unit(entries[i].normal)) return SAT_ERR_INVALID_ARG;
    const uint32_t gate = clamp_unit(static_cast<int32_t>(light.direction.z) *
                                    light.terminator);
    out[0] = 0u;
    for (uint16_t i = 0; i < count; ++i)
        out[i + 1u] = shade(entries[i], light, gate);
    for (uint16_t i = count + 1u; i < capacity; ++i) out[i] = 0u;
    return SAT_OK;
}

} // namespace saturn::graphics::bump
#endif
