"""Run the SH-2 math benchmark and compare Work RAM with host references."""
import argparse
import json
import math
import os
from pathlib import Path
import statistics
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OPERATIONS = ("mul", "div", "sqrt", "sqrt_wide", "dot", "length", "normalize", "sincos", "affine",
              "div_unchecked", "dot_array")
ONE = 65536


def reference(a, b, root, wide, v, w, angle, left, right):
    """Use integer arithmetic for the exact Q16.16 operations and real
    values in raw units for the approximation error of the other kernels."""
    length = math.hypot(*v)
    radians = angle * math.tau / ONE
    affine = []
    for row in range(0, 12, 4):
        for col in range(4):
            value = sum(left[row + k] * right[4 * k + col] for k in range(3))
            affine.append(value / ONE + (left[row + 3] if col == 3 else 0))
    return (
        (a * b // ONE,), (math.trunc(a * ONE / b),),
        (math.isqrt(root * ONE),), (math.isqrt(wide * ONE),),
        (sum(x * y for x, y in zip(v, w)) // ONE,), (length,),
        tuple(x * ONE / length for x in v),
        (math.sin(radians) * ONE, math.cos(radians) * ONE), affine,
        (math.trunc(a * ONE / b),), (sum(x * y for x, y in zip(v, w)) // ONE,),
    )


def decode(data, comparison="libyaul"):
    done, count, repeats, trials, libraries, frequency = struct.unpack_from(">6I", data)
    if done != 1:
        raise ValueError("Benchmark did not finish. Increase --frames.")
    if libraries not in (1, 2) or not count or not trials or not repeats:
        raise ValueError("Invalid benchmark header")
    words = iter(struct.unpack_from(f">{(len(data) - 24) // 4}i", data, 24))

    def columns(widths):
        result = []
        for width in widths:
            result.append([tuple(next(words) for _ in range(width)) for _ in range(count)])
        return zip(*result)

    ticks = [[[next(words) for _ in range(trials)] for _ in OPERATIONS]
             for _ in range(libraries)]
    inputs = list(columns((1, 1, 1, 1, 3, 3, 1, 12, 12)))
    expected = [reference(a[0], b[0], root[0], wide[0], v, w, angle[0], left, right)
                for a, b, root, wide, v, w, angle, left, right in inputs]
    report = {"inputs": count, "repeats": repeats, "trials": trials, "frt_hz": frequency}
    names = ("libsaturn", comparison)[:libraries]
    for index, name in enumerate(names):
        actual = [(*scalars, sine + cosine, matrix, unchecked, dots)
                  for *scalars, sine, cosine, matrix, unchecked, dots in columns(
                      (1, 1, 1, 1, 1, 1, 3, 1, 1, 12, 1, 1))]
        results = {}
        for op, key in enumerate(OPERATIONS):
            samples = ticks[index][op]
            if min(samples) <= 0 or max(samples) >= 65536:
                raise ValueError(f"Invalid timer samples for {name} {key}")
            errors = []
            for observed, target in zip(actual, expected):
                errors.extend(abs(x - y) for x, y in zip(observed[op], target[op]))
            maximum = max(errors)
            if (key in ("mul", "div", "dot", "sqrt", "div_unchecked", "dot_array") or
                    (key == "sqrt_wide" and name != "libyaul")) and maximum:
                raise ValueError(f"{name} {key} disagrees with the integer reference")
            results[key] = {
                "ticks": samples, "median_ticks": statistics.median(samples),
                "different_components": sum(error != 0 for error in errors),
                "max_error_lsb": round(maximum, 4),
                "rms_error_lsb": round(math.sqrt(statistics.mean(x * x for x in errors)), 4),
            }
        report[name] = results
    report["length_260"] = {name: next(words) / ONE for name in names}
    if next(words, None) is not None:
        raise ValueError("Unexpected trailing data")
    return report


def run(args):
    env = os.environ.copy()
    if args.divisor is not None:
        env["MATH_BENCH_DIVISOR"] = str(args.divisor)
    if args.yaul_source:
        env["YAUL_SOURCE"] = str(args.yaul_source.resolve())
    if args.jo_source:
        env["JO_SOURCE"] = str(args.jo_source.resolve())
    if args.jo_mat4:
        env["JO_MAT4"] = "1"
    comparison = "joengine" if env.get("JO_SOURCE") else "libyaul"
    if env.get("LIBSATURN_TOOLCHAIN_ROOT"):
        env["PATH"] = str(Path(env["LIBSATURN_TOOLCHAIN_ROOT"]) / "bin") + os.pathsep + env["PATH"]
    subprocess.run(["./build-example.sh", "math_bench"], cwd=ROOT, env=env, check=True)
    symbols = subprocess.check_output(
        ["sh2eb-elf-nm", "-S", "build/examples/math_bench.elf"], cwd=ROOT, env=env, text=True)
    address, size, _, _ = next(line.split() for line in symbols.splitlines()
                               if line.endswith(" _g_math_bench"))
    with tempfile.TemporaryDirectory() as tmp:
        dump = Path(tmp) / "math.bin"
        subprocess.run(["./harness/run-harness.sh", "math_bench", "--frames", str(args.frames),
                        "--out", str(Path(tmp) / "ymir.json"), "--", "--dump-mem",
                        f"0x{address}:{int(size, 16)}:{dump}"], cwd=ROOT, env=env, check=True)
        report = decode(dump.read_bytes(), comparison)
    if "MATH_BENCH_DIVISOR" in env:
        report["constant_divisor"] = int(env["MATH_BENCH_DIVISOR"])
    if (env.get("YAUL_SOURCE") or env.get("JO_SOURCE")) and comparison not in report:
        raise ValueError(f"Requested {comparison} comparison was not built")
    if "joengine" in report:
        report["matrix_shape"] = {"libsaturn": "4x4" if env.get("JO_MAT4") == "1" else "3x4",
                                  "joengine": "4x4"}
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sources = parser.add_mutually_exclusive_group()
    sources.add_argument("--yaul-source", type=Path, help="libyaul repository root")
    sources.add_argument("--jo-source", type=Path, help="Jo Engine repository root")
    parser.add_argument("--jo-mat4", action="store_true", help="use 4x4 matrices for both libraries")
    parser.add_argument("--divisor", type=int, help="use a nonzero compile-time integer divisor")
    parser.add_argument("--frames", type=int, default=180)
    parser.add_argument("--out", type=Path, help="write results as JSON")
    args = parser.parse_args()
    if args.divisor is not None and (not args.divisor or not -32768 <= args.divisor <= 32767):
        parser.error("--divisor must be a nonzero signed 16-bit integer")
    if args.jo_mat4 and not args.jo_source:
        parser.error("--jo-mat4 requires --jo-source")
    report = run(args)
    if args.out:
        args.out.write_text(json.dumps(report, indent=2) + "\n")
    print(f"{report['inputs'] * report['repeats']} calls per trial, {report['trials']} trials")
    print(f"Length of (260, 0, 0) = {report['length_260']}")
    for name in ("libsaturn", "libyaul", "joengine"):
        if name in report:
            print(f"\n{name:13} Median ticks    Max LSB    RMS LSB")
            for key, row in report[name].items():
                print(f"{key:13} {row['median_ticks']:12} {row['max_error_lsb']:10.4f} "
                      f"{row['rms_error_lsb']:10.4f}")


if __name__ == "__main__":
    main()
