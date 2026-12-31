# SH-2 math performance plan against Yaul

Target a lower median elapsed time for every public operation in the
[math benchmark](../examples/math_bench/README.md). Keep the current Q16.16
results and use the optimized paths by default. The first milestone is
eight wins and a tie. The final target is nine wins in one executable.

## First implementation

The paired sine and cosine lookup now uses one 16-byte row per angle
index. The table occupies 4 KiB. The SH-2 code lives in
`include/saturn/detail/sincos_sh2.h` and stays inline at the call site.
The same paired table took 577 ticks with C interpolation and 673 ticks
with a separate assembly function. The inline sequence took 513 ticks
and retained the maximum error of 5.8062 raw units.

The small-divisor checks now run in a cold function. The common path
took 545 ticks. The multiply loops both use DMULS.L, two accumulator
reads and XTRCT. The portable multiplication expression remains in use.

The comparison used LibSaturn `70402049` with these changes, the pinned
Yaul revision below and Ymir `5c571f68`. Each layout used five separate
180-field runs. The second layout added `-falign-functions=32` to the
example and reversed the initial library order. The two ELF SHA-256
hashes were
`258065dfd642b45bd23f00820805014bda943dcaf2b59b81ed5eaeefa75257ca`
and `fdf0f359bd280ecee748117a49c9b47a49fb1fe6d5f57dd072d43c94a52129a5`.

| Operation | LibSaturn ticks | Yaul ticks | Result |
| --- | ---: | ---: | --- |
| Multiply | 241 | 241 | Tie |
| Divide | 545 | 513 | Yaul |
| Square root [0, 16384) | 2,661–2,662 | 4,638–4,639 | LibSaturn |
| Square root [0, 32768) | 2,667 | 4,611 | LibSaturn |
| Dot product | 433 | 449 | LibSaturn |
| Length | 3,078 | 5,098–5,099 | LibSaturn |
| Normalize | 4,838–4,839 | 6,170–6,171 | LibSaturn |
| Sine and cosine | 513 | 528–529 | LibSaturn |
| Affine composition | 4,962 | 6,066–6,067 | LibSaturn |

The host math suites passed. A separate Ymir run checked all 65,536
angles against the original interpolation, including optional outputs.
All 786,570 division cases passed. The checks covered both signs of
every divisor magnitude from 1 through 65,536, dividends at and one
unit either side of the quotient boundary when representable, and a
12 by 12 grid of signed extremes, zero and values around ±1.

The affine median increased by 32 ticks from the original 4,930.
The next comparison should measure the original code under both layouts
to isolate the effect of code placement. The larger table also needs a
mixed workload measurement before release.

## Checked Q16.16 division

The inline sequence in `include/saturn/detail/divu_sh2.h` uses one
base register for DVSR, DVDNTH and DVDNTL. The common path retains the
unsigned range check. The generated loop still loads the bias and the
input array endpoint on each iteration. Inlining the small-divisor
function increased the median to 546 ticks.

Three runs per layout with the same pinned Yaul and Ymir revisions
produced the following medians in every run.

| Layout | LibSaturn division | Yaul division | LibSaturn square root [0, 16384) |
| --- | ---: | ---: | ---: |
| Default | 529 | 512 | 2,677 |
| 32-byte function alignment, reversed order | 528 | 513 | 2,661 |

The square root median rose by 15 ticks in the default layout and
matched the earlier result in the aligned layout. The division gap
is 15–17 ticks. The ELF SHA-256 hashes in table order were
`9f7ba952827b46e3e1bc89e253ba7514bace563f9f1ba1f1fba534a597560cc7`
and `bc5e6f550640a9623d8b0d24afc3855db0298ab918337e48aa4eb398fa873a4e`.

For a quotient outside the safe range, the SH-2 first divides the raw
integers and reads the quotient and remainder. With `a = q*b + r`,
the wrapped result is `(q << 16) + trunc(r*65536/b)` in unsigned
32-bit arithmetic. Since `abs(r) < abs(b)`, the second quotient fits
in 16 magnitude bits. The special case `INT32_MIN / -1` wraps to zero
after scaling. This avoids a hardware overflow and the software
64-bit division. See [SH7604 section 10](sega_saturn_hardware/manuals/sh7604/14-section-10-division-unit.md).

Two additional Ymir workloads used the same 2,048 calls and seven
trials. Each ran the previous and current paths in one executable.
The integer reference and all 256 outputs agreed for both versions.

| Raw input range | Previous ticks | Current ticks |
| --- | ---: | ---: |
| Dividend [-32768, 32767], divisor [1, 65536] | 1,249 | 1,201 |
| Signed 32-bit dividend, divisor [2, 257] | 6,540 | 1,566 |

The second workload exercised the overflow path. Ymir models the
divider result immediately. The extra DIVU operation has a hardware
latency of 39 cycles, so the measured ratio applies to Ymir.

The Ymir verification covered 1,310,870 divisions. It repeated the
786,570 boundary cases above and tested four extreme dividends
(`INT32_MIN`, `INT32_MIN + 1`, `INT32_MAX - 1`, `INT32_MAX`) with
every divisor from -65,537 through 65,537.

## Baseline and targets

The baseline comes from `build/math_bench_trig.json`, a single Ymir run
with Yaul `e509124d99ac36bda2ea4149b817cecd19068277`. Each number is the
median FRT tick count for 2,048 calls over seven trials. The
[optimization study](MATH_SH2_OPTIMIZATION_STUDY.md) reports 545 ticks
for division in an earlier build. The later run measured 561 ticks.

| Operation | LibSaturn | Yaul | Target at this baseline |
| --- | ---: | ---: | ---: |
| Sine and cosine | 657 | 528 | ≤ 520 |
| Division | 561 | 513 | ≤ 505 |
| Multiply | 241 | 240 | ≤ 237 |
| Dot product | 433 | 449 | Keep lead |
| Square root [0, 16384) | 2,693 | 4,639 | Keep lead |
| Square root [0, 32768) | 2,667 | 4,611 | Keep lead |
| Length | 3,126 | 5,098 | Keep lead |
| Normalize | 4,839 | 6,171 | Keep lead |
| Affine composition | 4,930 | 6,067 | Keep lead |

## 1. Establish a repeatable comparison

Rebuild the current branch and the pinned Yaul sources with SH-2 GCC
13.2.0 at `-O2`. Record both revisions, the ELF hash, compiler flags, Ymir
revision and raw trial samples. Use the existing warm-up and alternating
order. Keep the original inputs and public calls. Save the initial results
before changing any kernel.

Inspect the linked loops with `sh2eb-elf-objdump -dr`. Compare the number
of loads, address calculations, branches, delay slots and register spills.
Repeat with reversed initial library order and different function alignment
to expose layout effects. Compare each candidate with the unchanged SDK
under the same conditions.

## 2. Reduce the cost of paired trigonometry

The gap is 129 ticks. Start with the two valid output pointers in
`sat_sincos16`. Inspect how GCC shares the angle split and computes the
two addresses. Try a single inline SH-2 sequence that loads both samples,
uses signed 16-bit multiplies for the deltas and fraction, and schedules
the value loads around the two MACL reads. Retain the existing SHLR8 and
EXTS.W scaling. Check the generated code for redundant extensions.

If address calculation still dominates, test a 512-byte extension of the
existing table with its first 64 entries. This allows the cosine lookup at
a fixed 512-byte offset even across the wrap. Compare the 2 KiB and 2.5 KiB
layouts with warm and cold cache and with mixed math calls. Keep the smaller
layout if the extension fails to improve the mixed workload.

Compare every sine and cosine bit for all 65,536 angles against the current
SDK. Cover both optional outputs, single outputs and the wrap. Preserve the
benchmark maximum error of 5.8062 raw units and the shared 8-bit lookup.

## 3. Shorten the checked division path

The integrated gap is 48 ticks. Inspect the common path for divisors with
magnitude above one. Try a single unsigned range comparison with an
out-of-line rare path. Schedule the dividend split and DIVU address setup
around the branch. Compare GCC output with a short inline SH-2 sequence
using SWAP.W followed by EXTS.W for the high word and SHLL16 for the low
word. Check whether GCC already emits this sequence.

Preserve zero handling, truncation toward zero, wrapping and the software
fallback. Repeat the 139,433 reference cases and cover both divisor signs,
the boundaries at ±1 and the signed quotient limits. Time small divisors
separately. The current timed inputs only exercise positive divisors at
or above one.

The SH7604 manual specifies 39 cycles from the DVDNTL write. Test useful
independent work between the write and the quotient read in real callers
only when the same core owns DIVU throughout. Check for interrupt handlers
and nested math calls that use the divider. Measure this separately from
the scalar comparison on Mednafen and, when available, a physical Saturn.

## 4. Resolve the multiplication tie

The seven samples overlap at 240–241 ticks. Inspect DMULS.L, the MACH and
MACL reads, XTRCT and the result store. If GCC emits extra moves, compare
an inline sequence with explicit register constraints. Verify negative
products, fractional boundaries and 32-bit wrapping. If both loops already
use the same instructions, keep the portable expression and record a tie
unless a repeatable improvement appears in the public call.

## 5. Qualify the combined SDK

Run the full comparison after each change and again with all changes
combined. Use five independent runs per layout, seven paired trials per
run. Count a win only when the median paired difference favors LibSaturn
by at least three ticks in every run and the lead survives both layouts.
Report smaller or unstable differences as ties. Reject regressions in
the other six operations relative to the fresh SDK baseline beyond the
observed run variation.

Check the existing integer references, vector errors, affine alias cases,
SR.S preservation and the length of (260, 0, 0). Report timing and
correctness separately for the wide root range, where Yaul previously
failed 100 of 256 inputs.

Finally, profile a fixed Saturn League workload and the same Tekken 3
match used in the SDK comparison. Compare CPU time in actual callers,
submissions per second and late swaps with identical game settings.
Record emulator results separately from physical console measurements.
