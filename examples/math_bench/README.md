# SH-2 math benchmark

Run from the repository root with the usual SH-2 toolchain and Ymir probe.
The default build measures LibSaturn alone. For a comparison, pass a checkout
of [libyaul](https://github.com/yaul-org/libyaul) or
[Jo Engine](https://github.com/johannes-fetz/joengine) at the revision under
test. Only this example compiles the external math sources.

```sh
python3 harness/scripts/math_bench.py --out build/math_bench.json
python3 harness/scripts/math_bench.py --yaul-source /path/to/libyaul --out build/comparison.json
python3 harness/scripts/math_bench.py --jo-source /path/to/joengine --out build/jo.json
python3 harness/scripts/math_bench.py --jo-source /path/to/joengine --jo-mat4 --out build/jo-mat4.json
python3 harness/scripts/math_bench.py --jo-source /path/to/joengine --divisor 3 --out build/jo-div3.json
```

Each trial runs 2,048 public API calls per operation across 256 deterministic
inputs repeated eight times. After one warm-up pass, seven trials alternate
library order. The reported median includes loop overhead and the two FRT
reads. Both libraries use contiguous input and output arrays. Matrix layout
conversion and reference calculations run outside the timed regions.

The vectors have components in [-64, 64). The default division test uses
positive divisors in [1, 33). With `--divisor`, both libraries receive the
same nonzero signed 16-bit integer as a Q16.16 constant. The report records
that integer and the multiplication test uses the same input values.
The matrix test composes two Z rotations with translations. Sine and cosine
use the same 16-bit binary angles. The host checks each output against an
integer reference for multiplication, division, square root and dot product.
For the remaining operations it measures absolute error against a real-valued
reference in units of 1/65536. The JSON includes all seven samples and the
maximum and RMS errors for each operation.

## Jo Engine comparison

The optional adapter builds Jo Engine's `jo_engine/math.c` and
`jo_engine/tools.c` with the example. It uses the Saturn versions of
the public fixed-point operations, including `jo_sincos_angle` for
16-bit binary angles. The benchmark inputs satisfy the preconditions
of `jo_fixed_div` for a nonzero divisor and a representable quotient.

Jo Engine uses a column-major 4×4 matrix for `jo_matrix_mul`.
The default LibSaturn call uses a compact row-major 3×4 matrix.
The `--jo-mat4` option calls `sat_mat4_multiply` with the same affine
inputs, including the homogeneous row. Both runs compare the 12
components of the affine transformation. Conversion runs outside the
timed loops. The report records the matrix shapes.

The baseline used LibSaturn `e554c529`, Jo Engine 2026.15
[`3b3e89b9`](https://github.com/johannes-fetz/joengine/tree/3b3e89b97135cee3b14579a6dd17407c3a0360c0/jo_engine),
SH-2 GCC 13.2.0 at `-O2` and Ymir `5c571f68`. Each layout ran four
times for 180 fields. The second layout aligned example functions to
32 bytes and reversed the starting library. The ranges below cover
the medians of the seven trials in each run. The error columns show
the maximum absolute error in units of 1/65536.

| Operation | LibSaturn ticks | Jo ticks | LibSaturn error | Jo error |
| --- | ---: | ---: | ---: | ---: |
| Multiply | 240–242 | 240–242 | 0 | 0 |
| Divide | 529 | 449 | 0 | 0 |
| Square root [0, 16384) | 2,661–2,676 | 1,795–1,797 | 0 | 0 |
| Square root [0, 32768) | 2,667 | 1,724–1,725 | 0 | 0 |
| Dot product | 433 | 368–369 | 0 | 0 |
| Length | 3,078 | 2,918 | 0.9979 | 127.5170 |
| Normalize | 4,838–4,839 | 4,342–4,343 | 0.5156 | 1.7275 |
| Sine and cosine | 513 | 646 | 5.8062 | 50.2183 |
| Affine composition | 4,962 | 7,923 | 0.9998 | 0.9998 |

The paired median for multiplication changed sign with alignment.
Both libraries returned 260 for the vector (260, 0, 0). One additional
4×4 run per layout took 5,906–5,907 ticks for LibSaturn and 7,924
for Jo. LibSaturn detects the affine row and uses its affine kernel.

Jo uses one Newton step after interpolating a root estimate. The
LibSaturn baseline used two. Jo scales the squared length down to 32 bits
before applying the integer root and scales the result back up.
Its Saturn trigonometry rounds angles to 4,096 steps per turn.
LibSaturn interpolates between adjacent samples. Jo's dot product
assumes saturation is clear and LibSaturn checks the SH-2 status
register. These details affect both speed and accuracy.

### Interpolated root

With the same inputs, revisions of the comparison tools and two layouts,
LibSaturn won six operations in all eight runs. Jo won division and dot
product. Multiplication tied. The ranges are medians in FRT ticks per
2,048 calls. Both libraries retained their baseline maximum and RMS errors.

| Operation | LibSaturn ticks | Jo ticks |
| --- | ---: | ---: |
| Multiply | 241 | 241 |
| Divide | 529 | 449 |
| Square root [0, 16384) | 1,542–1,557 | 1,796 |
| Square root [0, 32768) | 1,571 | 1,725 |
| Dot product | 433 | 369 |
| Length | 2,348 | 2,918 |
| Normalize | 4,108 | 4,342 |
| Sine and cosine | 513 | 646 |
| Affine composition | 4,962–4,963 | 7,923–7,924 |

LibSaturn now uses a 768-byte table of packed endpoints and slopes.
The upper eight bits of the normalized input select the interval and the
next eight interpolate within it. One Newton step uses the full radicand.
The scalar path corrects the result before rescaling. The vector path
checks against the full 64-bit sum and can correct by more than one unit.
Using a power-of-two multiplier for rescaling lets GCC emit DMULU.L
instead of calling a variable-shift routine.

The host checks covered both sides of every positive Q16.16 root
transition and 19,814,464 wide integer cases. A separate Ymir run checked
512 scalar roots, 256 lengths and 256 normalizations against integer
references, including zero, tiny vectors and signed limits. These timings
describe Ymir with its DIVU model.

### Division by a known integer

With the same Jo Engine revision, GCC and Ymir, each row below is the
median of seven trials of 2,048 calls. Both libraries matched the integer
reference on all 256 inputs per row. The same signed dividends were used
across rows.

| Divisor | LibSaturn ticks | Jo ticks |
| --- | ---: | ---: |
| Variable | 529 | 449 |
| 2 | 193 | 417 |
| 3 | 225 | 417 |
| -3 | 241 | 417 |
| 224 | 305 | 417 |
| 320 | 305 | 417 |

For an integer divisor `d`, the Q16.16 quotient of raw `a` by
`d * 65536` is simply `a / d` truncated toward zero. GCC uses shifts
or a reciprocal multiply for the small constants. For 224 and 320 it
called a software shift routine, so LibSaturn uses the 32-bit DVDNT
register for larger integer constants. The [SH7604 manual](../../docs/sega_saturn_hardware/manuals/sh7604/14-section-10-division-unit.md)
specifies 39 cycles for both DIVU widths. The smaller setup cost is
measured here on Ymir.

For variable divisors, both libraries use the same seven instructions
to set up and read the divider. An isolated comparison with the raw
LibSaturn sequence took 449 ticks for each library. The public call
checks the quotient range and handles zero and overflow. Writing DVSR
before the range check lets both paths reuse the divisor and keeps the
register address outside the measured loop.

### Unchecked division and dot product arrays

`sat_fx16_div_unchecked` drops the zero and range checks. Its caller
guarantees a nonzero divisor and a representable quotient, as with the
other two libraries. `sat_vec3_dot` now assumes SR.S is clear and
`sat_vec3_dot_array` handles contiguous pairs in one loop. The comparison
libraries use their ordinary scalar calls in the `div_unchecked` and
`dot_array` rows. The LibSaturn vectors use separate arrays, as the other
libraries already did. Inside one structure GCC derived one pointer from
the other on every iteration, about one cycle per call.

| Operation | LibSaturn ticks | Jo ticks | Yaul ticks |
| --- | ---: | ---: | ---: |
| Checked divide | 529 | 449 | 513 |
| Unchecked divide | 433 | 449 | 513 |
| Dot product | 369 | 369 | 449 |
| Dot product array | 304–305 | 401 | 449 |

These timings describe Ymir, which completes a division immediately. The
hardware takes 39 cycles from the DVDNTL write.

## First Yaul comparison

Ymir at `e4a0e079`, SH-2 GCC 13.2.0 with `-O2`, libyaul develop at
`e509124d99ac36bda2ea4149b817cecd19068277` and the LibSaturn math changes
in this working tree. The FRT calibration reported 210,540 ticks per second.
These timings describe this emulator run.

| Operation | LibSaturn ticks | Yaul ticks | LibSaturn max error | Yaul max error |
| --- | ---: | ---: | ---: | ---: |
| Multiply | 241 | 241 | 0 | 0 |
| Divide | 1,267 | 513 | 0 | 0 |
| Square root [0, 16384) | 6,795 | 4,639 | 0 | 0 |
| Square root [0, 32768) | 6,837 | 4,611 | 0 | 1,884,913 |
| 3D dot product | 673 | 449 | 0 | 0 |
| 3D length | 7,343 | 5,099 | 0.998 | 0.998 |
| 3D normalization | 9,742 | 6,171 | 0.516 | 62.701 |
| Sine and cosine | 1,520 | 529 | 5.806 | 395.717 |
| Affine composition | 6,259 | 6,067 | 1.976 | 1.000 |

The wider root test produced 100 mismatches out of 256 Yaul inputs. All
occurred above 16,384. For an additional untimed vector (260, 0, 0),
LibSaturn returned 260 and Yaul returned 45.431259. The latter squares
the vector into a Q16.16 intermediate before taking the root.

The disassembly shows that the LibSaturn division checks the quotient range
and the dot product saves and restores the SH-2 status register. The Yaul
division writes the DIVU registers directly and its dot product assumes
the saturation bit is clear. These differences affect the measured call cost.
