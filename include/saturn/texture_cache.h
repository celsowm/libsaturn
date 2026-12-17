#ifndef SATURN_TEXTURE_CACHE_H
#define SATURN_TEXTURE_CACHE_H
#include "saturn/texture.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Logical texture residency policy for variable-sized sprites. Owns the
 * returned sat_texture_t handles; callers borrow them for one staged frame
 * and must not destroy/update them. No heap or hidden storage. Master only.
 * Unlike vdp1_texture_cache.h, allocation and palette management remain in
 * the logical texture API. This policy does not introduce new hardware
 * synchronization: obey the texture API's VRAM/CRAM and frame restrictions.
 * Begin exactly once per new frame, after any old staged list is submitted
 * or discarded. Never begin while old commands can still be appended.
 * Keys identify immutable content, including palette, by group/id/revision.
 * Soft quota: once preferred_group reaches preferred_limit, preferentially
 * evict its oldest unpinned entry (even for other groups), then use an empty
 * slot or the oldest unpinned entry overall. Zero limit disables preference.
 * A loader must return a newly created logical texture on success and own
 * cleanup on failure; no cache calls from callbacks. */
typedef struct sat_texture_cache_key {
    uint32_t id, revision;
    uint16_t group;
} sat_texture_cache_key_t;
typedef struct sat_texture_cache_slot {
    sat_texture_cache_key_t key;
    sat_texture_t texture;
    uint16_t rank;
    uint8_t valid, pinned;
} sat_texture_cache_slot_t;
typedef struct sat_texture_cache_stats {
    uint32_t hits, misses, evictions, load_failures, capacity_failures, destroy_failures;
    uint16_t resident, pinned;
} sat_texture_cache_stats_t;
typedef struct sat_texture_cache {
    sat_texture_cache_slot_t* slots;
    uint16_t capacity, preferred_group, preferred_limit;
    uint8_t frame_started;
    sat_texture_cache_stats_t stats;
} sat_texture_cache_t;
typedef sat_result_t (*sat_texture_cache_load_fn)(void* context, sat_texture_t* out);

/* Zero-initialize the descriptor; never copy/move a live cache. Slot storage
 * is caller-owned. After sat_init discard old descriptors (handles invalid). */
sat_result_t sat_texture_cache_init(sat_texture_cache_t* cache,
    sat_texture_cache_slot_t* slots, uint16_t capacity,
    uint16_t preferred_group, uint16_t preferred_limit);
sat_result_t sat_texture_cache_begin_frame(sat_texture_cache_t* cache);
int sat_texture_cache_contains(const sat_texture_cache_t* cache,
    sat_texture_cache_key_t key);
/* Hit pins and refreshes LRU without calling loader. Miss with null loader
 * returns NOT_FOUND. If a victim must be destroyed, do so before loading
 * to free palette/VRAM capacity. On failed load the slot remains empty.
 * Output unchanged on failure; all pinned returns CAPACITY. */
sat_result_t sat_texture_cache_acquire(sat_texture_cache_t* cache,
    sat_texture_cache_key_t key, sat_texture_cache_load_fn loader,
    void* context, sat_texture_t* out);
sat_result_t sat_texture_cache_stats(const sat_texture_cache_t* cache,
    sat_texture_cache_stats_t* out);
/* Clear after discarding/submitting the staged frame, when no consumer will
 * reuse the handles. Stops at first destroy failure; retry clears remainder. */
sat_result_t sat_texture_cache_clear(sat_texture_cache_t* cache);

#ifdef __cplusplus
}
#endif
#endif
