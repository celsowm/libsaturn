#include "saturn/texture_cache.h"
#include <cassert>
#include <cstdio>

namespace {
uint16_t next_id = 1;
unsigned loads, destroys;
sat_result_t load_status = SAT_OK, destroy_status = SAT_OK;
sat_result_t load(void*, sat_texture_t* out) {
    ++loads;
    if (load_status != SAT_OK) return load_status;
    *out = {next_id++, 1};
    return SAT_OK;
}
}
extern "C" sat_result_t sat_texture_destroy(sat_texture_t texture) {
    assert(texture.generation == 1);
    ++destroys;
    return destroy_status;
}
int main() {
    sat_texture_cache_t cache = {};
    sat_texture_cache_slot_t slots[3] = {};
    sat_texture_cache_key_t a{1,0,1}, b{2,0,1}, fx{1,0,2}, fx2{2,0,2};
    sat_texture_t out = {};
    assert(sat_texture_cache_init(&cache, slots, 3, 2, 4) == SAT_ERR_INVALID_ARG);
    assert(sat_texture_cache_init(&cache, slots, 3, 2, 1) == SAT_OK);
    assert(sat_texture_cache_acquire(&cache, a, load, nullptr, &out) == SAT_ERR_NOT_INITIALIZED);
    assert(sat_texture_cache_begin_frame(&cache) == SAT_OK);
    assert(sat_texture_cache_acquire(&cache, a, load, nullptr, &out) == SAT_OK);
    const auto first = out;
    assert(sat_texture_cache_acquire(&cache, a, nullptr, nullptr, &out) == SAT_OK);
    assert(out.slot == first.slot && loads == 1);
    assert(sat_texture_cache_acquire(&cache, fx, load, nullptr, &out) == SAT_OK);
    // FX pinned: use a spare slot, even above the soft quota.
    assert(sat_texture_cache_acquire(&cache, fx2, load, nullptr, &out) == SAT_OK);
    assert(sat_texture_cache_acquire(&cache, b, load, nullptr, &out) == SAT_ERR_CAPACITY);
    assert(destroys == 0);
    assert(sat_texture_cache_begin_frame(&cache) == SAT_OK);
    // Prefer the oldest FX over older fighter A.
    assert(sat_texture_cache_acquire(&cache, b, load, nullptr, &out) == SAT_OK);
    assert(!sat_texture_cache_contains(&cache, fx) && sat_texture_cache_contains(&cache, a));
    destroy_status = SAT_ERR_BUSY;
    assert(sat_texture_cache_acquire(&cache, fx, load, nullptr, &out) == SAT_ERR_BUSY);
    assert(sat_texture_cache_contains(&cache, fx2));
    destroy_status = SAT_OK; load_status = SAT_ERR_IO;
    assert(sat_texture_cache_acquire(&cache, fx, load, nullptr, &out) == SAT_ERR_IO);
    assert(!sat_texture_cache_contains(&cache, fx2));
    assert(sat_texture_cache_acquire(&cache, fx, nullptr, nullptr, &out) == SAT_ERR_NOT_FOUND);
    load_status = SAT_OK;
    assert(sat_texture_cache_acquire(&cache, fx, load, nullptr, &out) == SAT_OK);
    sat_texture_cache_stats_t stats = {};
    assert(sat_texture_cache_stats(&cache, &stats) == SAT_OK);
    assert(stats.hits == 1 && stats.evictions == 2 && stats.load_failures == 1 &&
           stats.destroy_failures == 1 && stats.capacity_failures == 1 &&
           stats.resident == 3 && stats.pinned == 2);
    assert(sat_texture_cache_clear(&cache) == SAT_OK);
    assert(sat_texture_cache_stats(&cache, &stats) == SAT_OK && stats.resident == 0);
    std::puts("Logical texture cache: OK");
}
