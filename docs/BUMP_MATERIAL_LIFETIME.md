# P3 material ownership — reference slice

The private MaterialContext owns copied normal/color entries and one immutable
8bpp pattern per material. Four material slots and two generations of up to
eight distinct bindings are fixed-size reference limits, not final public API.
A generation-tagged material handle rejects stale slots; an epoch-tagged
binding is available only while its frame is Ready. Generations never wrap.
The caller must not copy/move the context and must explicitly release all
resources before destroying it. All operations are Master-only.

Collect builds complete palettes in WRAM and reserves distinct CRAM ranges.
Exact equality of material identity and palette words deduplicates within a
frame. Different lighting of the same material preserves CMDSRCA and changes
only the bank binding. No cross-frame cache, eviction or approximate matching
yet. Fresh banks are reserved separately from the displayed generation:
six 128-code banks per generation consume 1536 of the 1792 generic nonzero
bank codes, within the 13 full-bank Type-0 limit in an otherwise empty CRAM.
Capacity failures are explicit; caller must abort or use an authored fallback.

State flow: Collecting -> Prepared -> Ready -> Pending -> Displayed ->
Retiring -> Idle. Uploads only target newly reserved ranges; a failure retains
ownership for retry or abort. A stale serial or mere draw completion does not
retire the previous displayed generation. The external presentation owner
must confirm actual settled swap. On release failure, reap retries remaining
ranges without double-free. Abort is permitted only before submission and
after the caller rolls back staged commands. Shutdown requires proof that an
unrelated replacement frame is displayed. The context itself does not prove
the hardware boundary and must not be wired to an arbitrary swap callback.

## Hardware integration blocker

Two existing ownership systems coexist: VDP2 raw CRAM range bitmap in
src/hal/vdp2/allocator.cpp and whole-bank logical/external PaletteRegistry
in src/graphics/2d/palette/registry.hpp. Public sat_vdp2_palette_upload
permanently claims the whole bank as external for the init lifetime, but
the raw range allocator does not consult this registry. Conversely, a raw
reservation alone does not exclude logical allocation or direct uploads.
Do not build a production backend that simply combines those two calls.

A future backend must reconcile all three paths (raw ranges, logical banks,
external uploads), including tint variants, transactional snapshots, reset
and exact lifetime. It must exclude normal-shadow code 0x7FE, refuse
conflicting profiles and provide a verified publication window. The existing
VDP1 held-swap APIs (hold_next_swap, wait_held_draw, present_held_swap,
wait_presented_swap) are candidates for the presentation owner, not a new
independent swap mechanism. No live palette writes have been enabled here.

Host tests use a fake backend to prove shared pattern ownership, exact
deduplication, independent ranges, two six-face 128-code generations,
no old palette overwrite, refusal/abort/retry, and stale handles.
These tests are not proof of real CRAM arbitration or VBlank timing.
