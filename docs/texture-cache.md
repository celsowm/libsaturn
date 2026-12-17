# Logical texture cache

Use `saturn/texture_cache.h` for variable-sized logical textures (for example,
Ikemen's indexed sprites with shared palettes, alpha and Gouraud).
Use `saturn/vdp1_texture_cache.h` for fixed-size native VDP1 residency.

The logical cache extracts Ikemen's repeated lookup, eviction, per-frame
pinning and soft effect-group quota into the SDK. The caller retains asset
read/decode and palette selection via a synchronous loader callback, which
returns a newly created logical texture. The cache owns its handle thereafter.
No additional VRAM pool is reserved. The existing texture registry and
palette ownership remain authoritative. The cache does not change video
mode or claim to fix existing hardware synchronization hazards.

Begin once for each new staged frame; reacquire every texture used in that
frame. All pinned returns CAPACITY. A failed destroy preserves the old entry;
a failed load leaves a free slot. Keys must distinguish content revisions,
including palette changes. Clear only after submission/discard; after
sat_init discard invalid handles and reinitialize the descriptor.

Host test: make build/tests/test_texture_cache && ./build/tests/test_texture_cache.
