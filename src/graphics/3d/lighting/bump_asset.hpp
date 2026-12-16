#ifndef SATURN_GRAPHICS_3D_LIGHTING_BUMP_ASSET_HPP
#define SATURN_GRAPHICS_3D_LIGHTING_BUMP_ASSET_HPP

#include "src/graphics/3d/lighting/bump_kernel.hpp"

namespace saturn::graphics::bump {

struct AssetInfo {
    uint16_t width, height, capacity, count;
    uint32_t pattern_bytes;
};
constexpr uint32_t kAssetHeader = 32u;
constexpr uint32_t kEntryStride = 10u;

inline uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) | p[1]);
}
inline uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24u) |
        (static_cast<uint32_t>(p[1]) << 16u) |
        (static_cast<uint32_t>(p[2]) << 8u) | p[3];
}
inline int16_t read_signed_be16(const uint8_t* p) {
    const int32_t u = read_be16(p);
    return static_cast<int16_t>(u >= 32768 ? u - 65536 : u);
}
inline Entry read_entry(const uint8_t* p) {
    return {p[0], p[1], p[2], {read_signed_be16(p + 4),
        read_signed_be16(p + 6), read_signed_be16(p + 8)}};
}

/* Strict, canonical LSBM v1. Validate before modifying any output.
 * All output buffers and input must be mutually disjoint. No allocation,
 * retained pointers or direct hardware writes. Entry capacity is measured
 * in Entry objects; pattern capacity is in bytes. */
inline sat_result_t decode_asset(const uint8_t* data, uint32_t bytes,
        AssetInfo* info, Entry* entries, uint16_t entry_capacity,
        uint8_t* pattern, uint32_t pattern_capacity) {
    if (!data || !info || !entries || !pattern || bytes < kAssetHeader)
        return SAT_ERR_INVALID_ARG;
    if (data[0] != 'L' || data[1] != 'S' || data[2] != 'B' || data[3] != 'M' ||
        read_be16(data + 4) != 1u || read_be16(data + 6) != kAssetHeader ||
        read_be16(data + 16) != 1u || read_be16(data + 18) != kEntryStride ||
        read_be32(data + 20) != kAssetHeader)
        return SAT_ERR_INVALID_ARG;
    AssetInfo a{read_be16(data + 8), read_be16(data + 10),
        read_be16(data + 12), read_be16(data + 14), 0u};
    if (!a.width || a.width > 504u || (a.width & 7u) != 0u ||
        !a.height || a.height > 255u ||
        (a.capacity != 64u && a.capacity != 128u) ||
        !a.count || a.count >= a.capacity)
        return SAT_ERR_INVALID_ARG;
    a.pattern_bytes = static_cast<uint32_t>(a.width) * a.height;
    const uint32_t offset = kAssetHeader + a.count * kEntryStride;
    /* All sizes are bounded by validated dimensions and entry count. */
    if (read_be32(data + 24) != offset ||
        read_be32(data + 28) != a.pattern_bytes ||
        bytes != offset + a.pattern_bytes)
        return SAT_ERR_INVALID_ARG;
    for (uint16_t i = 0; i < a.count; ++i) {
        const uint8_t* p = data + kAssetHeader + i * kEntryStride;
        if (p[3] || !unit(read_entry(p).normal)) return SAT_ERR_INVALID_ARG;
    }
    bool opaque = false;
    for (uint32_t i = 0; i < a.pattern_bytes; ++i) {
        const uint8_t index = data[offset + i];
        if (index > a.count) return SAT_ERR_INVALID_ARG;
        opaque |= index != 0u;
    }
    if (!opaque) return SAT_ERR_INVALID_ARG;
    if (entry_capacity < a.count || pattern_capacity < a.pattern_bytes)
        return SAT_ERR_CAPACITY;
    for (uint16_t i = 0; i < a.count; ++i)
        entries[i] = read_entry(data + kAssetHeader + i * kEntryStride);
    for (uint32_t i = 0; i < a.pattern_bytes; ++i) pattern[i] = data[offset + i];
    *info = a;
    return SAT_OK;
}

} // namespace saturn::graphics::bump
#endif
