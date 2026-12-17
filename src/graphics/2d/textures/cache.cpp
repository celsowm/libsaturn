#include "saturn/vdp1_texture_cache.h"
#include "src/hal/vdp1/vdp1.hpp"

namespace {
constexpr uint32_t kVramBytes = 512u * 1024u;
constexpr uint32_t kLutBytes = 32u;

bool same_key(const sat_vdp1_texture_cache_key_t& a,
              const sat_vdp1_texture_cache_key_t& b) {
    return a.asset_id == b.asset_id && a.revision == b.revision &&
           a.width == b.width && a.height == b.height &&
           a.format == b.format && a.palette_bank == b.palette_bank;
}

uint32_t packed_bytes(const sat_vdp1_texture_cache_key_t& k) {
    if (!k.width || k.width > 504u || (k.width & 7u) ||
        !k.height || k.height > 255u) return 0u;
    uint32_t bytes = static_cast<uint32_t>(k.width) * k.height;
    if (k.format == SAT_VDP1_TEXTURE_LUT4)
        return k.palette_bank == 0u ? bytes / 2u : 0u;
    if (k.format == SAT_VDP1_TEXTURE_INDEXED8 && k.palette_bank < 8u) return bytes;
    return 0u;
}

void observe_frame(sat_vdp1_texture_cache_t& c, uint32_t serial) {
    if (serial == c.frame_serial) return;
    c.frame_serial = serial;
    for (uint16_t i = 0; i < c.capacity; ++i) c.slots[i].pinned = 0u;
}

/* Exact LRU order, bounded by slot count, independent of timer wrap. */
void remove_slot(sat_vdp1_texture_cache_t& c, uint16_t index) {
    auto& slot = c.slots[index];
    if (!slot.valid) return;
    const uint16_t rank = slot.rank;
    slot.valid = 0u;
    slot.pinned = 0u;
    for (uint16_t i = 0; i < c.capacity; ++i)
        if (c.slots[i].valid && c.slots[i].rank > rank) --c.slots[i].rank;
}

void touch(sat_vdp1_texture_cache_t& c, uint16_t index) {
    auto& slot = c.slots[index];
    for (uint16_t i = 0; i < c.capacity; ++i)
        if (i != index && c.slots[i].valid &&
            (!slot.valid || c.slots[i].rank < slot.rank)) ++c.slots[i].rank;
    slot.rank = 0u;
    slot.valid = 1u;
    slot.pinned = 1u;
}

void bind(const sat_vdp1_texture_cache_t& c, uint16_t index, sat_vdp1_texture_t* out) {
    const auto& k = c.slots[index].key;
    const uint32_t offset = c.base + c.stride * index;
    const uint16_t palette = k.format == SAT_VDP1_TEXTURE_LUT4
        ? static_cast<uint16_t>((offset + c.stride - kLutBytes) / 8u)
        : k.palette_bank;
    *out = {static_cast<uint16_t>(offset / 8u), k.width, k.height, palette, 1u, k.format};
}
}

extern "C" sat_result_t sat_vdp1_texture_cache_init(sat_vdp1_texture_cache_t* c,
    sat_vdp1_texture_cache_slot_t* slots, uint16_t capacity, uint32_t max_pixel_bytes) {
    if (!c || !slots || !capacity || !max_pixel_bytes || max_pixel_bytes > kVramBytes)
        return SAT_ERR_INVALID_ARG;
    if (c->slots) return SAT_ERR_ALREADY_EXISTS;
    const uint32_t stride = ((max_pixel_bytes + 31u) & ~31u) + kLutBytes;
    if (stride > kVramBytes - 24u || capacity > (kVramBytes - 24u) / stride)
        return SAT_ERR_CAPACITY;
    uint32_t raw = 0u;
    const sat_result_t st = sat_vdp1_vram_reserve(stride * capacity + 24u, &raw);
    if (st != SAT_OK) return st;
    for (uint16_t i = 0; i < capacity; ++i) slots[i] = {};
    *c = {};
    c->slots = slots;
    c->capacity = capacity;
    c->stride = stride;
    c->pixel_bytes = max_pixel_bytes;
    c->base = (raw + 31u) & ~31u;
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_texture_cache_acquire(sat_vdp1_texture_cache_t* c,
    const sat_vdp1_texture_cache_key_t* key, const void* pixels, uint32_t bytes,
    const uint16_t* lut, sat_vdp1_texture_t* out) {
    if (!c || !key || !out) return SAT_ERR_INVALID_ARG;
    if (!c->slots) return SAT_ERR_NOT_INITIALIZED;
    const uint32_t required = packed_bytes(*key);
    if (!required) return SAT_ERR_INVALID_ARG;
    if (required > c->pixel_bytes) return SAT_ERR_CAPACITY;
    sat_vdp1_command_checkpoint_t checkpoint = {};
    const sat_result_t frame_status = sat_vdp1_command_checkpoint(&checkpoint);
    if (frame_status != SAT_OK) return frame_status;
    if (!checkpoint.frame_serial) return SAT_ERR_NOT_INITIALIZED;
    if (!saturn::hal::vdp1::texture_cache_mode_supported()) return SAT_ERR_UNSUPPORTED;
    observe_frame(*c, checkpoint.frame_serial);

    uint16_t empty = c->capacity, victim = c->capacity;
    for (uint16_t i = 0; i < c->capacity; ++i) {
        const auto& s = c->slots[i];
        if (!s.valid) {
            if (empty == c->capacity) empty = i;
            continue;
        }
        if (same_key(s.key, *key)) {
            ++c->stats.hits;
            touch(*c, i);
            bind(*c, i, out);
            return SAT_OK;
        }
        if (!s.pinned && (victim == c->capacity || s.rank > c->slots[victim].rank))
            victim = i;
    }
    ++c->stats.misses;
    if (!pixels) return SAT_ERR_NOT_FOUND;
    if (bytes != required || (key->format == SAT_VDP1_TEXTURE_LUT4 && !lut))
        return SAT_ERR_INVALID_ARG;
    if (empty == c->capacity && victim == c->capacity) {
        ++c->stats.capacity_failures;
        return SAT_ERR_CAPACITY;
    }
    const uint16_t index = empty != c->capacity ? empty : victim;
    /* Copy the key before altering a slot; the caller may reference it. */
    const sat_vdp1_texture_cache_key_t new_key = *key;
    if (c->slots[index].valid) {
        ++c->stats.evictions;
        remove_slot(*c, index);
    }
    const uint32_t offset = c->base + c->stride * index;
    sat_result_t st = sat_vdp1_vram_write(offset, pixels, required);
    if (st == SAT_OK) {
        c->stats.upload_bytes += required;
        if (new_key.format == SAT_VDP1_TEXTURE_LUT4) {
            st = sat_vdp1_vram_write(offset + c->stride - kLutBytes, lut, kLutBytes);
            if (st == SAT_OK) c->stats.upload_bytes += kLutBytes;
        }
    }
    if (st != SAT_OK) {
        ++c->stats.upload_failures;
        return st;
    }
    c->slots[index].key = new_key;
    touch(*c, index);
    bind(*c, index, out);
    return SAT_OK;
}

extern "C" sat_result_t sat_vdp1_texture_cache_stats(const sat_vdp1_texture_cache_t* c,
    sat_vdp1_texture_cache_stats_t* out) {
    if (!c || !out) return SAT_ERR_INVALID_ARG;
    if (!c->slots) return SAT_ERR_NOT_INITIALIZED;
    auto result = c->stats;
    for (uint16_t i = 0; i < c->capacity; ++i) {
        if (c->slots[i].valid) {
            ++result.resident;
            if (c->slots[i].pinned) ++result.pinned;
        }
    }
    *out = result;
    return SAT_OK;
}
