#include "saturn/texture_cache.h"

namespace {
bool equal(sat_texture_cache_key_t a, sat_texture_cache_key_t b) {
    return a.id == b.id && a.revision == b.revision && a.group == b.group;
}
void remove(sat_texture_cache_t& c, uint16_t i) {
    auto& s = c.slots[i];
    const uint16_t rank = s.rank;
    s = {};
    for (uint16_t j = 0; j < c.capacity; ++j)
        if (c.slots[j].valid && c.slots[j].rank > rank) --c.slots[j].rank;
}
void touch(sat_texture_cache_t& c, uint16_t i) {
    auto& s = c.slots[i];
    for (uint16_t j = 0; j < c.capacity; ++j)
        if (j != i && c.slots[j].valid &&
            (!s.valid || c.slots[j].rank < s.rank)) ++c.slots[j].rank;
    s.rank = 0; s.valid = 1; s.pinned = 1;
}
}
extern "C" sat_result_t sat_texture_cache_init(sat_texture_cache_t* c,
    sat_texture_cache_slot_t* slots, uint16_t capacity,
    uint16_t group, uint16_t limit) {
    if (!c || !slots || !capacity || limit > capacity) return SAT_ERR_INVALID_ARG;
    if (c->slots) return SAT_ERR_ALREADY_EXISTS;
    *c = {};
    c->slots = slots; c->capacity = capacity;
    c->preferred_group = group; c->preferred_limit = limit;
    for (uint16_t i = 0; i < capacity; ++i) slots[i] = {};
    return SAT_OK;
}
extern "C" sat_result_t sat_texture_cache_begin_frame(sat_texture_cache_t* c) {
    if (!c) return SAT_ERR_INVALID_ARG;
    if (!c->slots) return SAT_ERR_NOT_INITIALIZED;
    for (uint16_t i = 0; i < c->capacity; ++i) c->slots[i].pinned = 0;
    c->frame_started = 1;
    return SAT_OK;
}
extern "C" int sat_texture_cache_contains(const sat_texture_cache_t* c,
    sat_texture_cache_key_t key) {
    if (!c || !c->slots) return 0;
    for (uint16_t i = 0; i < c->capacity; ++i)
        if (c->slots[i].valid && equal(c->slots[i].key, key)) return 1;
    return 0;
}
extern "C" sat_result_t sat_texture_cache_acquire(sat_texture_cache_t* c,
    sat_texture_cache_key_t key, sat_texture_cache_load_fn loader,
    void* context, sat_texture_t* out) {
    if (!c || !out) return SAT_ERR_INVALID_ARG;
    if (!c->slots || !c->frame_started) return SAT_ERR_NOT_INITIALIZED;
    uint16_t empty = c->capacity, victim = c->capacity, preferred = c->capacity;
    uint16_t group_count = 0;
    for (uint16_t i = 0; i < c->capacity; ++i) {
        auto& s = c->slots[i];
        if (!s.valid) { if (empty == c->capacity) empty = i; continue; }
        if (equal(s.key, key)) {
            ++c->stats.hits; touch(*c, i); *out = s.texture; return SAT_OK;
        }
        if (s.key.group == c->preferred_group) ++group_count;
        if (s.pinned) continue;
        if (victim == c->capacity || s.rank > c->slots[victim].rank) victim = i;
        if (s.key.group == c->preferred_group &&
            (preferred == c->capacity || s.rank > c->slots[preferred].rank)) preferred = i;
    }
    ++c->stats.misses;
    if (!loader) return SAT_ERR_NOT_FOUND;
    uint16_t index = empty != c->capacity ? empty : victim;
    if (c->preferred_limit && group_count >= c->preferred_limit &&
        preferred != c->capacity) index = preferred;
    if (index == c->capacity) { ++c->stats.capacity_failures; return SAT_ERR_CAPACITY; }
    if (c->slots[index].valid) {
        const sat_result_t st = sat_texture_destroy(c->slots[index].texture);
        if (st != SAT_OK) { ++c->stats.destroy_failures; return st; }
        remove(*c, index); ++c->stats.evictions;
    }
    sat_texture_t texture = {};
    const sat_result_t st = loader(context, &texture);
    if (st != SAT_OK) { ++c->stats.load_failures; return st; }
    auto& s = c->slots[index];
    s.key = key; s.texture = texture; touch(*c, index); *out = texture;
    return SAT_OK;
}
extern "C" sat_result_t sat_texture_cache_stats(const sat_texture_cache_t* c,
    sat_texture_cache_stats_t* out) {
    if (!c || !out) return SAT_ERR_INVALID_ARG;
    if (!c->slots) return SAT_ERR_NOT_INITIALIZED;
    auto result = c->stats;
    for (uint16_t i = 0; i < c->capacity; ++i)
        if (c->slots[i].valid) { ++result.resident; if (c->slots[i].pinned) ++result.pinned; }
    *out = result;
    return SAT_OK;
}
extern "C" sat_result_t sat_texture_cache_clear(sat_texture_cache_t* c) {
    if (!c) return SAT_ERR_INVALID_ARG;
    if (!c->slots) return SAT_ERR_NOT_INITIALIZED;
    c->frame_started = 0;
    for (uint16_t i = 0; i < c->capacity; ++i) {
        if (!c->slots[i].valid) continue;
        const sat_result_t st = sat_texture_destroy(c->slots[i].texture);
        if (st != SAT_OK) { ++c->stats.destroy_failures; return st; }
        remove(*c, i);
    }
    return SAT_OK;
}
