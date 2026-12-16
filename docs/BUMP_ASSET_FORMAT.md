# LSBM version 1 — private bump asset interchange

The format is independent of Jo Engine. All integers are big-endian;
no host struct layout is serialized. Files are canonical, with no padding
or trailing bytes. The 32-byte header is:

| Offset | Type | Meaning |
|---:|---|---|
| 0 | 4 bytes | ASCII LSBM |
| 4 | u16 | Version 1 |
| 6 | u16 | Header size 32 |
| 8 | u16 | Width 8..504, multiple of 8 |
| 10 | u16 | Height 1..255 |
| 12 | u16 | Capacity 64 or 128 |
| 14 | u16 | Opaque entry count 1..capacity-1 |
| 16 | u16 | Normal/color convention 1 |
| 18 | u16 | Entry stride 10 |
| 20 | u32 | Table offset 32 |
| 24 | u32 | Pattern offset 32 + 10*count |
| 28 | u32 | Pattern length width*height |

Each entry has RGB888 at bytes 0..2, reserved zero at byte 3 and signed
Q14 normal X/Y/Z at bytes 4..9. Normals must satisfy the lighting kernel's
unit-vector tolerance. Convention 1 uses byte-domain RGB lighting,
X toward B, Y toward D (image right/down), Z outward. Index zero is
transparent; index n refers to record n-1. Pattern rows are top to bottom,
one byte per pixel. At least one opaque texel is required; no index can
exceed count. There is no runtime PNG or compression support.

```sh
python3 -m pip install Pillow
python3 tools/bump/convert.py --albedo brick.png --height brick_h.png \
  --strength 4 --edge wrap --entries 63 --output brick.lsbm --report brick.json
python3 tools/bump/convert.py --albedo metal.png --normal metal_n.png \
  --normal-y up --entries 127 --output metal.lsbm
```

Inputs must be same-size PNGs; alpha below 128 is transparent by default.
Height uses central differences and explicit clamp/wrap edges, normalized
with positive Z. Normal RGB input uses 128 as exact neutral, 255 as
+127, and clamps byte 0 to -127. Green-up sources are inverted to the
runtime's down convention. Zero decoded normals on opaque pixels fail.
A deterministic weighted median-split quantizes unique RGB/normal tuples
jointly, with a histogram, stable ordering and normalized centroids.
Normal spans are scaled by 1/64 relative to RGB for axis choice. Cancellation
falls back to the most frequent tuple with lexicographic tie-break.
The report includes occupied entries, RGB RMS, weighted mean/p95/max normal
angle, source/output hashes, and settings. No quality superiority is claimed;
preview images, quality comparison, UV reorientation and import remain open.

The private C++ decoder preflights the complete file and copies into
caller-owned disjoint buffers. Invalid input or insufficient capacity leaves
outputs untouched. It does not allocate, retain pointers or upload to VRAM.
Host tests cover truncated/invalid input, seeded mutations, converter
determinism and Python-to-C++ interoperability. Fuzzing and console evidence
remain separate qualification steps. This is not a stable public SDK ABI.
