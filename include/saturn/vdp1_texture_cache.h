#ifndef SATURN_VDP1_TEXTURE_CACHE_H
#define SATURN_VDP1_TEXTURE_CACHE_H

#include "saturn/vdp1.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Low-level, opt-in native texture residency, for ports that emit VDP1 commands.
 * No heap, global cache, callbacks, or hidden WRAM. One permanently reserved
 * VRAM region per instance, released only by sat_init. Zero-initialize the
 * descriptor before first use; after sat_init discard and zero the descriptor
 * and initialize again. Do not move/copy a live descriptor or share its
 * caller-owned slots. Master SH-2 only; no IRQ/worker calls.
 *
 * v1 supports 16-bit, non-double-interlaced SAT_VDP1_FRAME_ON_SUBMIT only.
 * Keep this mode for the cache's lifetime. Acquire after sat_begin_frame and
 * before sat_end_frame. Every acquired native texture is pinned for the
 * entire staged frame, including if its commands are rolled back. Pins are
 * released only when the next staged frame starts. Never retain or reuse a
 * returned native binding across frames; acquire it again before drawing.
 * Previous submitted lists are protected by sat_vdp1_vram_write's wait.
 *
 * A key identifies immutable packed pixel bytes and (for LUT4) all 16 LUT
 * entries. Increment revision or change asset_id whenever either changes.
 * For INDEXED8 palette_bank is an externally managed CRAM bank (0..7);
 * caller owns its contents and synchronization. No CRAM writes here.
 */
typedef struct sat_vdp1_texture_cache_key {
    uint32_t asset_id, revision;
    uint16_t width, height, format, palette_bank;
} sat_vdp1_texture_cache_key_t;

typedef struct sat_vdp1_texture_cache_slot {
    sat_vdp1_texture_cache_key_t key;
    uint16_t rank;
    uint8_t valid, pinned;
} sat_vdp1_texture_cache_slot_t;

typedef struct sat_vdp1_texture_cache_stats {
    uint32_t hits, misses, evictions, upload_bytes, upload_failures, capacity_failures;
    uint16_t resident, pinned;
} sat_vdp1_texture_cache_stats_t;

typedef struct sat_vdp1_texture_cache {
    sat_vdp1_texture_cache_slot_t* slots;
    uint32_t base, stride, pixel_bytes, frame_serial;
    uint16_t capacity, reserved;
    sat_vdp1_texture_cache_stats_t stats;
} sat_vdp1_texture_cache_t;

/* Each fixed slot has a 32-byte aligned pixel area (max_pixel_bytes rounded
 * up to 32) and a private 32-byte LUT. Includes up to 24 alignment bytes.
 * Call at setup, not every frame. Failure leaves the descriptor unchanged.
 * Slot storage must contain capacity entries; its prior contents are ignored. */
sat_result_t sat_vdp1_texture_cache_init(sat_vdp1_texture_cache_t* cache,
    sat_vdp1_texture_cache_slot_t* slots, uint16_t capacity, uint32_t max_pixel_bytes);

/* On a hit, pixels/bytes/lut are ignored and no upload happens. To look up
 * without loading a source, pass NULL pixels; a miss returns NOT_FOUND.
 * On a populated miss, supply exactly width*height (INDEXED8) or half that
 * (LUT4) packed bytes, plus a 16-word LUT for LUT4. LUT4 palette_bank must be 0.
 * A full pinned cache returns CAPACITY without writing VRAM. Failed writes
 * invalidate the chosen slot (including the old key if it was evicted);
 * no partial texture is published. out is unchanged on any failure.
 * All counters are cumulative uint32_t (wrap naturally); resident and pinned
 * count the most recently observed staged frame. */
sat_result_t sat_vdp1_texture_cache_acquire(sat_vdp1_texture_cache_t* cache,
    const sat_vdp1_texture_cache_key_t* key, const void* pixels, uint32_t bytes,
    const uint16_t* lut, sat_vdp1_texture_t* out);

sat_result_t sat_vdp1_texture_cache_stats(const sat_vdp1_texture_cache_t* cache,
    sat_vdp1_texture_cache_stats_t* out);

#ifdef __cplusplus
}
#endif
#endif
