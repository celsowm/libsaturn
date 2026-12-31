# SH-2 math benchmark

Run from the repository root with the usual SH-2 toolchain and Ymir probe.
The default build measures LibSaturn alone. For a comparison, pass a checkout
of [libyaul](https://github.com/yaul-org/libyaul) at the revision under test.
Only this example compiles the external math sources.

```sh
python3 harness/scripts/math_bench.py --out build/math_bench.json
python3 harness/scripts/math_bench.py --yaul-source /path/to/libyaul --out build/comparison.json
```

Each trial runs 2,048 public API calls per operation across 256 deterministic
inputs repeated eight times. After one warm-up pass, seven trials alternate
library order. The reported median includes loop overhead and the two FRT
reads. Both libraries use contiguous input and output arrays. Matrix layout
conversion and reference calculations run outside the timed regions.

The vectors have components in [-64, 64) and the divisors are positive.
The matrix test composes two Z rotations with translations. Sine and cosine
use the same 16-bit binary angles. The host checks each output against an
integer reference for multiplication, division, square root and dot product.
For the remaining operations it measures absolute error against a real-valued
reference in units of 1/65536. The JSON includes all seven samples and the
maximum and RMS errors for each operation.

## First comparison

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
