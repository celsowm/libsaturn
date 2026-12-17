# VDP1 texture residency (v1)

This opt-in native API extracts the fixed-slot, per-frame pinning approach used by
KOF98 Saturn. It complements the logical texture registry instead of replacing
it. Use it for streamed sprites or tiles whose native VDP1 commands are built
by a game or port. There is no heap allocation and no default static table.

## Use

1. Zero-initialize a `sat_vdp1_texture_cache_t` and allocate an array of
   `sat_vdp1_texture_cache_slot_t` for the intended number of slots.
2. After `sat_init`, reserve the cache once via
   `sat_vdp1_texture_cache_init`. Budget `capacity * (round_up(max_pixel_bytes,
   32) + 32) + 24` bytes of VDP1 VRAM. A 16x16 LUT4 tile needs 128 pixel bytes;
   64 slots therefore reserve 10,264 bytes. Each slot includes its own LUT,
   including INDEXED8 slots (a deliberate v1 simplicity tradeoff).
3. Set `SAT_VDP1_FRAME_ON_SUBMIT` and keep it enabled. After a successful
   `sat_begin_frame`, acquire each texture before emitting native commands.
   Keys include asset ID, content revision, dimensions and format. A null
   pixel pointer probes the cache without uploading. On a miss load the
   packed bytes and retry; for LUT4 supply the 16-entry RGB555 LUT.
4. Submit normally. Native bindings are frame-local; reacquire them before
   drawing next frame. Every successful acquire pins the slot for that
   staged frame, including after a command rollback. A pinned-full cache
   returns CAPACITY: do not overwrite or submit stale bindings.
5. Poll cumulative counters via `sat_vdp1_texture_cache_stats`.
   The next `sat_init` releases the reserved region; discard and zero
   the descriptor and initialize anew.

The cache uses exact LRU ranks, 32-byte LUT alignment, synchronous
`sat_vdp1_vram_write` for uploads, and the current command checkpoint serial
to protect the staged frame. Failed writes never publish partially uploaded
textures. The caller is responsible for CRAM palette ownership in INDEXED8,
source revision identity, Master-only execution and keeping the selected mode.

## Scope and qualification

v1 deliberately does not implement logical texture handles, variable-size
allocation, shared LUT deduplication, asynchronous DMA, CD/cart loading, AUTO
mode (which can redraw an old list), or 8-bit/double-interlace modes. The
KOF98-specific tile/strip format stays in the game. Before promoting this
API, qualify a KOF98 adapter and a second independent consumer, compare
frame output, track peak VRAM and cache hit rate, and test repeated swaps
and upload failures in Ymir/Mednafen and on real hardware.

Host gate: `make build/tests/test_vdp1_texture_cache &&
./build/tests/test_vdp1_texture_cache`.
