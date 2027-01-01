#!/usr/bin/env python3
"""Build and run the SH-2 Slave cache/private-RAM microbenchmark on Ymir.

Compares 4 KiB cache + external buffer, 2 KiB cache + external buffer, and
2 KiB cache + on-chip 2 KiB RAM on the Slave, with quiet and busy Master
passes and a repeat after restoring the original 4 KiB mode.  Prints median
FRT ticks and net ns/step (one access and its arithmetic); saves raw telemetry and analysis JSON.

Ymir does not model instruction-fetch miss penalties or bus arbitration, so
use the raw measurements from this script as a screening/control check; the
physical Saturn/SAROO A/B is the verdict for the private-RAM experiment.
"""
import argparse
import hashlib
import json
import os
import shutil
import statistics
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cube_pipeline import ROOT, make_program, symbols, validate_panic  # noqa: E402

PASSES = ('quiet', 'busy', 'restore')
MODES = ('4K_EXT', '2K_EXT', '2K_PRIV')
KERNELS = ('OVH16', 'LOAD16', 'STORE16', 'MIX16',
           'OVH32', 'LOAD32', 'STORE32', 'MIX32', 'CODE')
HEADER_WORDS = 19
TRIALS = 5
REPEATS = 8
DATA_BYTES = 2016
DATA_WORDS = DATA_BYTES // 2
DATA_LONGS = DATA_BYTES // 4
CODE_INSTRUCTIONS = 1280


def expected_checksums():
    init_word = lambda i: (0x1234 + i * 7) & 0xFFFF
    init_long = lambda i: ((init_word(2 * i) << 16) | init_word(2 * i + 1)) & 0xFFFFFFFF
    sum_init_words = sum(init_word(i) for i in range(DATA_WORDS)) & 0xFFFFFFFF
    sum_init_longs = sum(init_long(i) for i in range(DATA_LONGS)) & 0xFFFFFFFF
    sum_store16 = sum((0xA500 + i) & 0xFFFF for i in range(DATA_WORDS)) & 0xFFFFFFFF
    sum_store32 = sum((0x5A000000 + i) & 0xFFFFFFFF for i in range(DATA_LONGS)) & 0xFFFFFFFF
    sum_mix16 = sum((init_word(i) ^ 0x5A5A) & 0xFFFF for i in range(DATA_WORDS)) & 0xFFFFFFFF
    sum_mix32 = sum((init_long(i) + 0x01010101) & 0xFFFFFFFF for i in range(DATA_LONGS)) & 0xFFFFFFFF
    return [
        (REPEATS * DATA_WORDS) & 0xFFFFFFFF,
        (REPEATS * sum_init_words) & 0xFFFFFFFF,
        (REPEATS * sum_store16) & 0xFFFFFFFF,
        (sum_init_words + (REPEATS - 1) * sum_mix16) & 0xFFFFFFFF,
        (REPEATS * DATA_LONGS) & 0xFFFFFFFF,
        (REPEATS * sum_init_longs) & 0xFFFFFFFF,
        (REPEATS * sum_store32) & 0xFFFFFFFF,
        (sum_init_longs + (REPEATS - 1) * sum_mix32) & 0xFFFFFFFF,
        (REPEATS * CODE_INSTRUCTIONS) & 0xFFFFFFFF,
    ]


def decode(raw):
    if len(raw) < HEADER_WORDS * 4 or len(raw) % 4:
        raise ValueError('invalid telemetry size')
    words = struct.unpack(f'>{len(raw) // 4}I', raw)
    h = list(words[:HEADER_WORDS])
    (magic, version, frequency, repeats, trials, data_bytes, passes, modes, kernels,
     done, errors, unsupported, master_errors, responses,
     master_busy_iters, master_quiet_iters, code_instructions,
     ccr_original, ccr_final) = h
    if (magic, version) != (0x50524231, 1):
        raise ValueError(f'invalid telemetry magic/version: {magic:#x}/{version}')
    if (repeats, trials, data_bytes, passes, modes, kernels, code_instructions) != (
            REPEATS, TRIALS, DATA_BYTES, len(PASSES), len(MODES), len(KERNELS), CODE_INSTRUCTIONS):
        raise ValueError('benchmark geometry does not match the decoder')
    expected_words = HEADER_WORDS + passes * modes * 3 + passes * modes * kernels * (1 + trials)
    if len(words) != expected_words:
        raise ValueError(f'invalid telemetry word count: {len(words)} != {expected_words}')
    if not frequency:
        raise ValueError('missing FRT frequency')
    if done != 1 or errors or unsupported or master_errors or responses != passes:
        raise ValueError(f'incomplete/failed run: done={done} errors={errors} '
                         f'unsupported={unsupported} master_errors={master_errors} responses={responses}')
    if ccr_original != 1 or ccr_final != 1:
        raise ValueError(f'cache mode was not restored: original={ccr_original:#x} final={ccr_final:#x}')
    if master_busy_iters == 0 or master_quiet_iters == 0:
        raise ValueError('quiet/busy Master passes were not both exercised')
    at = HEADER_WORDS

    def take(n):
        nonlocal at
        out = words[at:at + n]
        at += n
        return out

    ccr_readback = [take(modes) for _ in range(passes)]
    guard_errors = [take(modes) for _ in range(passes)]
    status = [take(modes) for _ in range(passes)]
    checksums = [[take(kernels) for _ in range(modes)] for _ in range(passes)]
    ticks = [[[take(trials) for _ in range(kernels)] for _ in range(modes)] for _ in range(passes)]
    if any(tuple(row) != (1, 9, 9) for row in ccr_readback):
        raise ValueError(f'unexpected CCR readbacks: {ccr_readback}')
    if any(any(row) for row in guard_errors):
        raise ValueError(f'guard corruption: {guard_errors}')
    if any(any(row) for row in status):
        raise ValueError(f'kernel failure flags: {status}')
    expected = expected_checksums()
    for p in range(passes):
        for m in range(modes):
            for k in range(kernels):
                if checksums[p][m][k] != expected[k]:
                    raise ValueError(f'checksum mismatch pass {p} mode {m} kernel {k}: '
                                     f'{checksums[p][m][k]:#x} != {expected[k]:#x}')
                if any(t == 0 or t >= 65536 for t in ticks[p][m][k]):
                    raise ValueError(f'invalid timer samples pass {p} mode {m} kernel {k}')
    return dict(frequency=frequency, repeats=repeats, trials=trials, data_bytes=data_bytes,
                passes=passes, modes=modes, kernels=kernels,
                master_busy_iters=master_busy_iters, master_quiet_iters=master_quiet_iters,
                code_instructions=code_instructions,
                ccr_original=ccr_original, ccr_final=ccr_final,
                ccr_readback=ccr_readback, guard_errors=guard_errors, status=status,
                checksums=checksums, ticks=ticks,
                scope='Slave SH-2 FRT/128 intervals on Ymir cache-on. Ymir does not model '
                      'instruction-fetch miss penalties or bus arbitration; private-RAM and '
                      'hardware cache-mode effects require SAROO/physical A/B.')


def analyze(decoded):
    freq = decoded['frequency']
    ticks = decoded['ticks']
    passes, modes, kernels = decoded['passes'], decoded['modes'], decoded['kernels']
    medians = [[[statistics.median(ticks[p][m][k]) for k in range(kernels)]
                for m in range(modes)] for p in range(passes)]
    net = [[[0.0] * kernels for _ in range(modes)] for _ in range(passes)]
    for p in range(passes):
        for m in range(modes):
            for k in range(kernels):
                base = medians[p][m][k]
                if k == 0:
                    base -= medians[p][m][0]
                elif k in (1, 2, 3):
                    base -= medians[p][m][0]
                elif k == 4:
                    base -= medians[p][m][4]
                elif k in (5, 6, 7):
                    base -= medians[p][m][4]
                net[p][m][k] = base
    ns = [[[None] * kernels for _ in range(modes)] for _ in range(passes)]
    for p in range(passes):
        for m in range(modes):
            for k in range(kernels):
                if k in (0, 4):
                    accesses = DATA_WORDS if k == 0 else DATA_LONGS
                elif k == 8:
                    accesses = CODE_INSTRUCTIONS
                else:
                    accesses = DATA_WORDS if k in (1, 2, 3) else DATA_LONGS
                ns[p][m][k] = net[p][m][k] * 1e9 / freq / (REPEATS * accesses)
    rows = []
    for p, pass_name in enumerate(PASSES):
        for m, mode_name in enumerate(MODES):
            for k, kernel_name in enumerate(KERNELS):
                rows.append(dict(pass_name=pass_name, mode=mode_name, kernel=kernel_name,
                                 median_ticks=medians[p][m][k], net_ticks=net[p][m][k],
                                 ns_per_step=ns[p][m][k]))
    return dict(medians=medians, net_ticks=net, ns_per_step=ns, rows=rows)


def run(args):
    out = args.out.resolve()
    if out.exists() and any(out.iterdir()):
        raise FileExistsError('use a fresh empty output directory')
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env['PATH'] = str(args.compiler_dir.resolve()) + os.pathsep + env.get('PATH', '')
    make = make_program()
    command = [make, 'all', 'EXAMPLE=private_ram_bench', 'PYTHON=' + sys.executable, '-j4']
    with (out / 'build.log').open('w') as log:
        subprocess.run(command, cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT,
                       check=True, timeout=args.timeout)
    for suffix in ('.elf', '.map', '.app.bin', '.iso', '.bin', '.cue'):
        shutil.copyfile(ROOT / 'build' / ('private_ram_bench' + suffix),
                        out / ('private_ram_bench' + suffix))
    syms = symbols(out / 'private_ram_bench.elf', args.compiler_dir / 'sh2eb-elf-nm')
    address, size = syms['g_private_ram_bench']
    panic_address, panic_size = syms['g_sat_last_panic']
    probe_command = [
        str(args.probe.resolve()), '--boot-mode', 'injection', '--boot-frames', '90',
        '--iso', str(out / 'private_ram_bench.cue'),
        '--bin', str(out / 'private_ram_bench.app.bin'),
        '--bios', str(args.bios.resolve()), '--frames', str(args.fields), '--sh2-cache', 'on',
        '--slave-reset-entry', hex(syms['saturn_slave_entry'][0]),
        '--dump-mem', f'{address:#x}:{size}:{out / "telemetry.bin"}',
        '--dump-mem', f'{panic_address:#x}:{panic_size}:{out / "native-panic.bin"}',
        '--screenshot', f'{args.fields - 1}:{out / "screen.png"}',
        '--out', str(out / 'ymir.json')]
    (out / 'command.json').write_text(json.dumps(probe_command, indent=2) + '\n')
    with (out / 'probe.log').open('w') as log:
        subprocess.run(probe_command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT,
                       check=True, timeout=args.timeout)
    validate_panic((out / 'native-panic.bin').read_bytes(), panic_size)
    decoded = decode((out / 'telemetry.bin').read_bytes())
    analysis = analyze(decoded)
    metadata = dict(
        fields=args.fields,
        checkout=subprocess.check_output(['git', 'describe', '--always', '--dirty'],
                                         cwd=ROOT, text=True).strip(),
        bios_sha256=hashlib.sha256(args.bios.read_bytes()).hexdigest(),
        probe_sha256=hashlib.sha256(args.probe.read_bytes()).hexdigest(),
        elf_sha256=hashlib.sha256((out / 'private_ram_bench.elf').read_bytes()).hexdigest())
    (out / 'capture.json').write_text(json.dumps(metadata, indent=2) + '\n')
    report = dict(**decoded, analysis=analysis, capture=metadata)
    (out / 'analysis.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f"Validated private-RAM benchmark: FRT {decoded['frequency']} Hz, "
          f"busy loops {decoded['master_busy_iters']}, quiet loops {decoded['master_quiet_iters']}")
    print(f"{'pass':8} {'kernel':8} {'4K_EXT':>8} {'2K_EXT':>8} {'2K_PRIV':>8}  "
          f"{'B/A':>6} {'C/B':>6}  (net ns/step: one access and its arithmetic)")
    for p, pass_name in enumerate(PASSES):
        for k, kernel_name in enumerate(KERNELS):
            a = analysis['ns_per_step'][p][0][k]
            b = analysis['ns_per_step'][p][1][k]
            c = analysis['ns_per_step'][p][2][k]
            if k in (0, 4):
                continue
            ba = b / a if a else 0.0
            cb = c / b if b else 0.0
            print(f'{pass_name:8} {kernel_name:8} {a:8.2f} {b:8.2f} {c:8.2f}  '
                  f'{ba:6.2f} {cb:6.2f}')
    print(f'Artifacts: {out}')
    return report


def main():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--bios', type=Path, required=True)
    p.add_argument('--fields', type=int, default=600)
    p.add_argument('--compiler-dir', type=Path, default=Path.home() / 'dev/saturn-tools/bin')
    p.add_argument('--probe', type=Path, default=ROOT / 'harness/build-macos/probe')
    p.add_argument('--timeout', type=int, default=300)
    a = p.parse_args()
    if a.fields <= 0 or a.timeout <= 0:
        p.error('require positive --fields and --timeout')
    run(a)


if __name__ == '__main__':
    main()
