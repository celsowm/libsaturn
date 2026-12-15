#include "saturn/vdp1_texture_cache.h"
#include <cassert>
#include <cstring>
#include <cstdio>

namespace {
uint8_t vram[512u * 1024u];
constexpr uint32_t raw = 0x20008u;
uint32_t reserved_bytes, writes, fail_on, frame = 1;
bool supported = true, frame_open = true;
sat_result_t reserve_status = SAT_OK;
alignas(4) uint8_t pixels[128] = {};
alignas(4) uint16_t lut[16] = {};
}
namespace saturn::hal::vdp1 {
bool texture_cache_mode_supported() { return supported; }
}
extern "C" sat_result_t sat_vdp1_vram_reserve(uint32_t bytes, uint32_t* offset) {
    if (reserve_status != SAT_OK) return reserve_status;
    reserved_bytes = bytes;
    *offset = raw;
    return SAT_OK;
}
extern "C" sat_result_t sat_vdp1_vram_write(uint32_t offset, const void* data, uint32_t bytes) {
    assert(offset >= raw && offset + bytes <= raw + reserved_bytes);
    ++writes;
    if (writes == fail_on) return SAT_ERR_TIMEOUT;
    std::memcpy(vram + offset, data, bytes);
    return SAT_OK;
}
extern "C" sat_result_t sat_vdp1_command_checkpoint(sat_vdp1_command_checkpoint_t* out) {
    if (!frame_open) return SAT_ERR_NOT_INITIALIZED;
    *out = {};
    out->frame_serial = frame;
    return SAT_OK;
}
int main() {
    sat_vdp1_texture_cache_t cache = {};
    sat_vdp1_texture_cache_slot_t slots[2] = {};
    sat_vdp1_texture_cache_key_t a{1, 0, 16, 16, SAT_VDP1_TEXTURE_LUT4, 0};
    auto b = a; b.asset_id = 2;
    auto c = a; c.asset_id = 3;
    auto invalid = a; invalid.width = 15;
    sat_vdp1_texture_t t = {}, other = {};
    assert(sat_vdp1_texture_cache_init(&cache, slots, 2, 0) == SAT_ERR_INVALID_ARG);
    assert(sat_vdp1_texture_cache_init(&cache, slots, 2, 512u * 1024u) == SAT_ERR_CAPACITY);
    reserve_status = SAT_ERR_CAPACITY;
    assert(sat_vdp1_texture_cache_init(&cache, slots, 2, 128) == SAT_ERR_CAPACITY);
    assert(!cache.slots);
    reserve_status = SAT_OK;
    assert(sat_vdp1_texture_cache_init(&cache, slots, 2, 128) == SAT_OK);
    assert(reserved_bytes == 2u * 160u + 24u);
    assert(sat_vdp1_texture_cache_init(&cache, slots, 2, 128) == SAT_ERR_ALREADY_EXISTS);
    assert(sat_vdp1_texture_cache_acquire(&cache, &invalid, pixels, sizeof pixels, lut, &t) == SAT_ERR_INVALID_ARG);
    frame_open = false;
    assert(sat_vdp1_texture_cache_acquire(&cache, &a, pixels, sizeof pixels, lut, &t) == SAT_ERR_NOT_INITIALIZED);
    frame_open = true; supported = false;
    assert(sat_vdp1_texture_cache_acquire(&cache, &a, pixels, sizeof pixels, lut, &t) == SAT_ERR_UNSUPPORTED);
    supported = true;
    assert(sat_vdp1_texture_cache_acquire(&cache, &a, nullptr, 0, nullptr, &t) == SAT_ERR_NOT_FOUND);
    pixels[0] = 0x12; lut[2] = 0x8001;
    assert(sat_vdp1_texture_cache_acquire(&cache, &a, pixels, sizeof pixels, lut, &t) == SAT_OK);
    const auto first = t;
    assert(t.valid && t.format == SAT_VDP1_TEXTURE_LUT4 && t.width == 16 && t.height == 16);
    assert((t.srca * 8u) % 32u == 0 && (t.palette * 8u) % 32u == 0);
    assert(vram[t.srca * 8u] == 0x12 && !std::memcmp(vram + t.palette * 8u, lut, 32));
    assert(writes == 2);
    assert(sat_vdp1_texture_cache_acquire(&cache, &a, nullptr, 0, nullptr, &other) == SAT_OK);
    assert(other.srca == first.srca && writes == 2);
    assert(sat_vdp1_texture_cache_acquire(&cache, &b, pixels, sizeof pixels, lut, &other) == SAT_OK);
    const auto second = other;
    assert(first.srca != second.srca && writes == 4);
    assert(sat_vdp1_texture_cache_acquire(&cache, &c, pixels, sizeof pixels, lut, &other) == SAT_ERR_CAPACITY);
    assert(other.srca == second.srca && writes == 4);
    ++frame;
    // Hit pins A; B is the only legal victim. Fail the LUT upload after pixel DMA.
    assert(sat_vdp1_texture_cache_acquire(&cache, &a, nullptr, 0, nullptr, &t) == SAT_OK);
    fail_on = writes + 2;
    assert(sat_vdp1_texture_cache_acquire(&cache, &c, pixels, sizeof pixels, lut, &other) == SAT_ERR_TIMEOUT);
    assert(other.srca == second.srca);
    assert(sat_vdp1_texture_cache_acquire(&cache, &b, nullptr, 0, nullptr, &other) == SAT_ERR_NOT_FOUND);
    assert(sat_vdp1_texture_cache_acquire(&cache, &c, nullptr, 0, nullptr, &other) == SAT_ERR_NOT_FOUND);
    fail_on = 0;
    assert(sat_vdp1_texture_cache_acquire(&cache, &c, pixels, sizeof pixels, lut, &other) == SAT_OK);
    assert(other.srca == second.srca);
    ++frame;
    // A is older than C, so a fresh INDEXED8 key reuses A's region.
    sat_vdp1_texture_cache_key_t d{4, 1, 8, 16, SAT_VDP1_TEXTURE_INDEXED8, 3};
    assert(sat_vdp1_texture_cache_acquire(&cache, &d, pixels, sizeof pixels, nullptr, &t) == SAT_OK);
    assert(t.srca == first.srca && t.palette == 3 && t.format == SAT_VDP1_TEXTURE_INDEXED8);
    auto changed = d; ++changed.revision;
    assert(sat_vdp1_texture_cache_acquire(&cache, &changed, pixels, sizeof pixels, nullptr, &t) == SAT_OK);
    assert(t.srca == second.srca);
    sat_vdp1_texture_cache_stats_t stats = {};
    assert(sat_vdp1_texture_cache_stats(&cache, &stats) == SAT_OK);
    assert(stats.hits == 2 && stats.evictions == 3 && stats.upload_failures == 1 &&
           stats.capacity_failures == 1 && stats.resident == 2 && stats.pinned == 2);
    std::puts("VDP1 texture cache: OK");
}
