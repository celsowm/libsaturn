# Bump mapping: initial hardware contract and implementation evidence

Baseline: `ff0621c252c5ccf85010381e573397e8cba90a78` (0.2.0 version metadata).
Pre-release Phase 3 and Cube pipeline gates passed at `6eab4f3`.
This is an initial P0 inventory and P1 allocator slice, not P0 sign-off.

## Native command contract

See vendored VDP1 manual p06_36, p06_37 and p01_13; VDP2 manual p09_10
and p09_20. Mode 2 uses CMDPMOD color bits 0x0010 (64 colors);
mode 3 uses 0x0018 (128 colors). Both consume one byte per texel.
CMDCOLR's lower six/seven bits are replaced by the texel index. In
16-bit Sprite Type 0, DC is bits 10..0, CC bits 13..11 and PR bits
15..14. A proposed opaque binding uses priority selector 1, CC zero,
and an aligned 11-bit CRAM base, so CMDCOLR = 0x4000 | base.
No VDP1 Gouraud or half-luminance arithmetic on palette codes.
Use SPD=0, ECD=1 for the probe, subject to end-code verification.
The actual VDP2 profile, color offset, CRAM mode, shadow behavior,
safe VBlank publication and high-resolution refusal need emulator
and hardware qualification. No new native texture format is exposed yet.

## Allocator slice

The existing bitmap remains the only CRAM allocator. Aligned allocation
and its transactional counterpart use power-of-two code alignment
within each 256-code bank. Legacy callers retain first-fit alignment 1.
Bank zero remains reserved. Raw capacity is at most 28 64-code or 14
128-code banks; the current transaction ledger has only eight slots,
which is an additional independent constraint. Do not increase it
without checking memory and lifetime semantics. Raw allocation is not
generation-tagged; a stale or fabricated fully allocated range cannot
be distinguished by the bitmap. Higher-level material ownership must
address this before dynamic palette reuse. No CRAM writes are added.

## Remaining inventory and gates

- Audit VDP1 HAL, native descriptor validation, managed texture registry,
  indexed rendering and scene compiled prefixes for format assumptions.
- Freeze the LSBM asset format and validate the actual sprite profile.
- Add a raw mode probe with shared pattern, independent palettes, max
  index, zero, adjacent sentinels, and missed-frame behavior.
- Run the existing host tests and both emulator wrappers; record traces,
  screenshots, and actual hardware evidence separately.
- The new host tests cover aligned first fit, fragmentation/reuse,
  invalid alignment, full capacity and transaction rollback. CI is
  required before merge; no hardware measurements are claimed.
