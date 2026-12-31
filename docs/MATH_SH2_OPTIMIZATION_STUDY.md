# SH-2 math optimization study

The strongest candidate is a shared integer root for Q16.16 square roots,
vector lengths and normalization. The prototype beat Yaul on all three,
including the small-vector workload. Affine composition also won with a
change in rounding. The SDK now uses the revised root for Q16.16 square
roots, 3D lengths and normalization, and MAC.L for affine composition.

## Integrated interpolated trigonometry

The public binary-angle functions inline the shared sine table lookup.
The linked SH-2 executable contains one 2 KiB table of 256 values and
their differences. The compiler uses SHLR8 and EXTS.W for the scaled
delta. The host and Ymir checks matched the original interpolation on
all 65,536 angles, including the wrap from the final sample to the first.

For 2,048 paired calls, the median fell from 1,522 to 657 ticks. Yaul
took 528 ticks. The maximum error stayed at 5.806 raw Q16.16 units
for LibSaturn and 395.717 for Yaul. The comparison uses the same seven
trials and 256 input angles as the original study.

## Integrated inline division and dot product

The public header now inlines both operations. In the Ymir benchmark,
2,048 divisions took 545 ticks, down from 1,267. Yaul took 513 ticks.
The dot product took 433 ticks, down from 673 and ahead of Yaul at 449.
All outputs matched the integer references.

The division test covered 139,433 cases, including zero, signed limits
and values near the quotient boundary for every positive divisor up to
one. A separate check covered 16,384 dot products, including self-products
and both states of SR.S. With saturation enabled the public implementation
uses unsigned wide accumulation to preserve the caller's processor state.

## Integrated affine composition

In the same Ymir benchmark, 2,048 affine compositions took a median of
4,930 ticks with the new SH-2 kernel, 6,259 ticks with the previous
LibSaturn implementation and 6,067 ticks with Yaul. The maximum error
fell from 1.9762 to 0.9998 raw Q16.16 units. The RMS error fell from
0.7659 to 0.4100. The timed inputs were Z rotations with translations.

A separate SH-2 check compared 20,480 products against a wide integer
reference. It included 4,096 pairs of general 3x4 matrices with fractional
and full-range coefficients, disjoint output, both single-input aliases,
in-place squaring and affine 4x4 multiplication. The test also verified
that the caller's SR.S bit survived the operation in both states.

## Integrated root

The public SDK was measured against the same Yaul revision after replacing
the prototype's generated constants with a compile-time integer table. The
linked SH-2 table occupies 512 bytes. These medians use the same 2,048 calls
per trial and seven trials as the original study.

| Operation | LibSaturn ticks | Yaul ticks |
| --- | ---: | ---: |
| Square root [0, 16384) | 2,677 | 4,640 |
| Square root [0, 32768) | 2,667 | 4,611 |
| Length, components in [-64, 64) | 3,126 | 5,099 |
| Normalize, components in [-64, 64) | 4,839 | 6,171 |
| Square root [0, 1) | 2,648 | 4,584 |
| Length, components in [-1, 1) | 3,073 | 5,050 |
| Normalize, components in [-1, 1) | 4,983 | 6,122 |

Both root ranges matched the integer reference for every LibSaturn sample.
The vector errors matched the prototype. The host checks cover all 65,536
Q16.16 inputs in [0, 1), powers of two and adjacent values, perfect squares
and the upper bound of the divider path.

## Prototype results

The [benchmark](../examples/math_bench/README.md) supplied the inputs and
timer. Each entry is the median FRT tick count for 2,048 calls over seven
trials on Ymir. The prototype and Yaul ran in the same executable with SH-2
GCC 13.2.0 at `-O2`. The Yaul revision was `e509124d99ac36bda2ea4149b817cecd19068277`.
The baseline is the earlier LibSaturn run. The last column measures the
prototype's time reduction relative to Yaul.

| Operation | Baseline | Prototype | Yaul | Reduction |
| --- | ---: | ---: | ---: | ---: |
| Multiply | 241 | 241 | 241 | 0% |
| Divide | 1,267 | 577 | 513 | −12.5% |
| Square root [0, 16384) | 6,795 | 2,710 | 4,639 | 41.6% |
| Square root [0, 32768) | 6,837 | 2,684 | 4,611 | 41.8% |
| Dot product | 673 | 465 | 449 | −3.6% |
| Length | 7,343 | 3,078 | 5,099 | 39.6% |
| Normalize | 9,742 | 4,679 | 6,171 | 24.2% |
| Sine and cosine | 1,520 | 641 | 529 | −21.2% |
| Affine composition | 6,259 | 4,914 | 6,066 | 19.0% |

Both root rows use the same operation. Yaul had 100 incorrect results out
of 256 in the wider range. The prototype kept the exact integer floor and
returned 260 for the length of (260, 0, 0). For the normal vector workload,
maximum component error was 0.516 Q16.16 units in the last place for the
prototype and 62.701 for Yaul. The respective sine and cosine errors were
5.806 and 395.717.

## Small inputs

The second workload used components in [-1, 1) and roots in [0, 1).
The first version fell back to the current integer root whenever the high
word was below 64. The revised version also uses bits 16 through 47 to seed
the estimate for smaller inputs.

| Operation | First version | Revised version | Yaul |
| --- | ---: | ---: | ---: |
| Square root | 3,520 | 2,665 | 4,584 |
| Length | 5,493 | 3,025 | 5,050 |
| Normalize | 7,418 | 4,998 | 6,122 |

## Implementation order

### 1. Share the root estimate across three operations

Use a 512-byte read-only table of 256 unsigned 16-bit seeds. Entry `i`
is the nearest integer to `4096 * sqrt(i + 0.5)`. For the unsigned
radicand `n`, take `h = n >> 32`. If `h < 64`, use `n >> 16` and
reduce the initial scale by eight bits. Keep the existing restoring root
for `n < 2^22` and `n >= 0x30000000 << 32`. The upper bound leaves
headroom for both signed DIVU quotients.

Shift `h` right by pairs of bits until it is in [64, 255]. For each pair,
increase the seed scale by one bit. The initial scale is four bits for the
high word and minus four bits for the smaller input. Apply the scale to the
seed and run two integer Newton steps with the SH-2 divider.

```cpp
for (int step = 0; step < 2; ++step)
    x = (x + div_s64_s32(n, x)) >> 1;
while (uint64_t(x) * x > n) --x;
while (uint64_t(x + 1) * (x + 1) <= n) ++x;
```

The final comparisons enforce the exact floor. Keep the wide sum of squares
and the existing reciprocal normalization. Limit the first integration to
callers that can use the DIVU, since this root now consumes the divider.

### 2. Accumulate the affine product once per component

Transpose the right-hand 3×4 matrix into four contiguous triples on the
stack. Use three `MAC.L` instructions per result and extract bits 16 through
47 once. Add the parent translation to the fourth column. The measured
prototype checked for nulls, output aliasing and SR.S. The integrated
kernel saves and restores SR once per matrix. In-place products use a
temporary result and the same kernel.

This changes the rounding of the matrix product. The maximum error fell
from 1.976 to 1.000 raw units on the benchmark's Z rotations. A single
rounding rule across all affine paths keeps in-place composition consistent.

### 3. Move the common scalar paths to the header

For division, an absolute divisor above 65536 raw units guarantees a safe
signed quotient for every Q16.16 dividend. The inline path writes the high
and low halves of the scaled dividend directly to DIVU. For smaller divisors
the integrated version checks the quotient bound using 32-bit magnitudes
and uses a wide software division only when needed.

For dot products, test SR.S once and use the inline accumulator when clear.
The fallback handles saturation and the public wrapper checks null inputs.
Batch transforms can amortize the status check across multiple dot products.

### 4. Keep interpolation and remove the signed shift helper

The SH-2 compiler emitted a library call for each signed shift by eight.
The interpolated delta fits in a signed 16-bit value after scaling. A
logical shift followed by sign extension produces the same floor. With the
existing 1 KiB table this took 769 ticks. Storing a value and its next
delta together in a 2 KiB table reduced it to 641 ticks. The measured
inline call had two valid output pointers.

## Validation

The final root passed 131,265 integer floor checks, including the full
Q16.16 input interval [0, 1), powers of two and adjacent values. Length
and normalization matched the current SDK on 8,192 vectors. The inline
division matched 8,313 cases including signed limits and zero divisors.
Dot products matched on 8,192 vector pairs and self-products. All 65,536
binary angles produced the same sine and cosine as the current SDK.
The measurements describe emulated SH-2 execution. Hardware timings and
the impact on a complete game frame remain open.
