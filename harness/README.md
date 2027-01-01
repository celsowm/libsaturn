# libsaturn integration harness (GPL-3.0 — separate from the rest of this repo)

For exact per-field composited RGB changes, including a HUD-excluding crop,
see [video observations](../docs/COMPOSITED_VIDEO_OBSERVATIONS.md).

## License boundary — read this first

**Everything under `harness/` is licensed GPL-3.0** (see `harness/LICENSE`),
**not** the MIT license that covers the rest of this repository (see the root
`LICENSE`). This directory exists specifically to link against
[Ymir](https://github.com/StrikerX3/Ymir), a GPL-3.0 Sega Saturn emulator
core, to drive end-to-end assertions against built ROMs.

Rules that keep the two licenses from mixing:

1. **Nothing under `harness/` is compiled into `libsaturn.a`.** The root
   `Makefile` recursively discovers implementation files under `src/` — `harness/` is
   invisible to it by construction.
2. **Nothing under `harness/` may `#include` a libsaturn header or link
   `libsaturn.a`.** The harness treats built `.iso` files as opaque black
   boxes — input to the emulator, nothing more. If you find yourself wanting
   to reuse a libsaturn type or constant here, duplicate the value instead of
   including the header.
3. **Ymir's source is never vendored into this repo.** `CMakeLists.txt`
   pulls it via `FetchContent` at build time, pinned to a specific commit
   (see that file for the pin and the reason it's not tracking `main`).
   The patches are applied with `git apply`, which matches context
   lines byte-exactly: patch files must stay LF on disk. The root
   `.gitattributes` pins `*.patch` to `text eol=lf` for every checkout —
   with `core.autocrlf=true` on Windows the patches would otherwise be
   smudged to CRLF, `git apply` would fail with "patch does not apply",
   and `git status` would still show the files as clean (the clean filter
   strips the CRs again).
4. Code under `examples/`, `src/`, and `include/` must never depend on
   anything in `harness/`.

If you're only building/using the Saturn library or examples, you can ignore
this directory entirely — it has no effect on that build.

## What this is

A headless probe that boots a real Saturn BIOS inside Ymir's emulator core,
runs it for `--boot-frames` frames of hardware init, then **injects the
example's `.app.bin` directly into work RAM and jumps to it** — the ISO is still
loaded (for its IP.BIN header, which supplies the load address) but the BIOS
is never relied on to read the program off the emulated disc. It then runs
for `--frames` more frames and dumps VDP1/VDP2 registers, requested VRAM
ranges, and the VDP1 framebuffer to JSON. Python `unittest` assertions run
against that JSON.

**Why direct injection instead of a real disc boot.** A full investigation
(see git history / project memory around 2026-08-01) found that Ymir's CD
block does not currently complete a BIOS disc boot for these images: the BIOS
gets through disc authentication and CD read-filter setup once, then stalls
indefinitely in its own CD driver loop (observed spinning at a fixed PC for
900+ frames, ~2.7 minutes of emulated time, never reaching our code). A local
patch to Ymir's `CDBlock::OnDiscLoaded()` — mirroring real hardware's
autonomous TOC recognition on disc insertion — measurably improved things
(the BIOS got further before stalling) but did not finish the boot, and
fixing it further would mean permanently maintaining a patched Ymir fork
instead of tracking upstream via plain `FetchContent`, which this harness
deliberately avoids.

The disc/CD-boot path itself is **not validated by this harness** as a
result: this repository's automated acceptance path is the modified Ymir
direct-injection flow. What this harness validates is everything downstream
of the program actually running:
register setup, VRAM contents, VDP1/VDP2 state — which is what it was built
for. `harness/tests/test_rbg0_ground.py`'s `setUpClass` enforces this
boundary itself: it fails immediately (before any other assertion) if
`pc_after_run` isn't inside the injected program's address range, so a run
where injection silently didn't take can never read as a pass.

## POSIX workflow

`./harness/run-harness.sh` builds an example when needed, configures/builds the
pinned Ymir probe when it is missing, and runs a headless capture. Pass a
caller-owned 512 KiB BIOS with `--bios`; probe-specific options follow `--`:

```sh
./harness/run-harness.sh skybridge_3d --bios /path/to/saturn-bios.bin \
    --frames 120 --out harness/build/skybridge/probe.json -- \
    --screenshot 119:harness/build/skybridge/frame119.png
```

`LIBSATURN_YMIR_BUILD_DIR` selects the CMake build directory. The PowerShell
wrapper remains available for Windows workflows.

**Design bias: assert on registers and VRAM contents first.**
An emulator is not hardware truth, and VDP2 rotation (the area this harness
was built for) is exactly the kind of under-tested corner where Ymir's own
rendering could be wrong. Assertions are derived from the Sega hardware
manuals in `docs/sega_saturn_hardware/`, which hold regardless of Ymir's
accuracy. Golden-image comparison is still deliberately out of scope.

Screenshots are supported: `VDP::SetSoftwareRenderCallback` hands over the
software renderer's composited output buffer (VDP1 sprites over VDP2 layers),
so `--screenshot FRAME:PATH` writes the real picture as a PNG. Use them to
*look* at a run -- they catch whole classes of problem that register
assertions cannot, such as a leftover VDP2 colour offset that renders
everything at a tenth of its intended brightness.

For compositing effects whose whole point is the output (colour calculation,
blur, special priority, shadows), the VDP2 tests additionally assert a small
number of **representative pixels recomputed from the manual's tables and the
palette values** in Python. This is not golden-image comparison: the expected
value is derived independently for each asserted pixel, a tolerance absorbs
5-to-8-bit rounding, and the same test still asserts the registers/VRAM that
drive the effect. A pixel check is never the only evidence for a feature.

### Deterministic captures and register-write evidence

`--screenshot-when ADDR:VALUE[+DELAY]:PATH` captures `DELAY` frames after the
big-endian 32-bit word at the guest bus address `ADDR` first reaches `VALUE`.
Point it at the example's frame counter instead of hard-coding an emulated
frame number: the scene's own clock then decides when the shot is taken.
`--dump-mem ADDR:BYTES:PATH` exports any bus range at the end of the run;
tests use it to prove the probe's side-effect-free reads agree with the Work
RAM dump.

`--dump-vram BASE_WORD:WORD_COUNT` exports a VDP2 VRAM word range under
`vdp2.vram_ranges` in `probe.json`; the dynamic-tile-stream test uses it to
recompute the active ring's CRC directly from Ymir. The wrapper form is
`Invoke-ExampleTest -DumpVram 'BASE_WORD:WORD_COUNT'` (repeatable).

`--watch-write ADDR:LEN[:FROM_FRAME]` records the first writes into a bus
range on both SH-2s (PC, address, value, size and emulated frame) and exports
them under `watch_writes` in `probe.json`. The address is matched after the
probe masks it to the 27-bit bus address, so an SH-2 uncached alias such as
VDP2's CCCTL at `0x25F800EC` is watched as `0x05F800EC`. Use it to prove that a register is
written by the intended code path, not merely that its final value happens to
match -- for example, that CCCTL is written when a colour-calculation mode is
applied.

The wrappers expose these through `scripts/run-example-tests.ps1`:
`-ScreenshotWhen`, `-ScreenshotWhenSymbol`, `-DumpMem`, `-DumpMemSymbol` and
`-WatchWrite`. The `...Symbol` forms take `SYMBOL:OFFSET:...:PATH` and resolve
the telemetry struct from `build/<example>.map` after the build, so no link
address is hard-coded in PowerShell.

For quickly looking at a capture, `tools/inspect_capture.py` (in the project
root, not this GPL directory) prints sampled pixels, horizontal spans and
colour bounding boxes from a PNG, selected VDP2 registers from `probe.json`,
and big-endian telemetry structs from a Work RAM dump plus the linker map:

```powershell
python tools/inspect_capture.py pixels harness/build/example/char.png --span 100:0:40:2
python tools/inspect_capture.py registers harness/build/example/probe.json --keys sfprmd,sfccmd
python tools/inspect_capture.py struct --dump harness/build/example/wram.bin `
    --map build/example.map --symbol _g_example --count 12
```

### The one non-instrumentation Ymir patch

At the pinned commit, the SSE2 path of `Color888GradationMasked` applies the
mask with `color2` instead of `mask`:

```cpp
// pinned source (wrong)
_mm_or_si128(_mm_and_si128(color2_x4, blend2_x4), _mm_andnot_si128(mask_x4, color2_x4));
// ymir_gradation_sse_fix.patch
_mm_or_si128(_mm_and_si128(mask_x4, blend2_x4), _mm_andnot_si128(mask_x4, color2_x4));
```

With the typo, a non-AVX2 build ANDs the source pixel into the blurred result:
the 248/8 checker that should blur to 188/68 becomes 184/0. The AVX2 path, the
scalar path and a standalone reference all produce 188/68, so this is an
emulator correctness fix, not a tuning change. Blur acceptance is evidenced on
this patched pinned Ymir and is still emulator evidence, not hardware
certification.

### Frame pacing

For a startup-initialization regression, `--wram-low-fill 0xA5` fills all 1 MiB
of Low WRAM after BIOS setup and before the first injected application
instruction. It leaves High WRAM/BIOS vectors intact. `boot.low_wram_fill_applied`
and `boot.low_wram_fill_byte` record the experiment; default behavior is unchanged.
Only injection mode accepts this option. It never writes a running game's state.
The library CRT explicitly clears its linked `.wram_l` interval before `main`,
so ordinary zero-initialized globals there must work with a nonzero fill too.
Memory outside the linked interval retains the chosen pattern. This checks
startup initialization; it is not a CD-boot or hardware-performance test.

The probe runs one emulated frame per `RunFrame()`, and a libsaturn program
paced by `sat_wait_vblank` advances one program frame per emulated frame. If a
run seems to make no progress, measure that ratio before suspecting the
harness: a program frame that costs dozens of emulated frames means the guest
is spinning somewhere, and `--profile-pc` plus `tools/pcprof.py` will say
where. This is not hypothetical -- it was how a null VDP2 register pointer,
which made every frame burn the full VBlank poll timeout and run ~85x slow,
was finally identified.

## Layout

```
harness/
  LICENSE          GPL-3.0 (verbatim, from gnu.org)
  README.md        this file
  CMakeLists.txt    FetchContents Ymir (pinned commit), applies debug metrics, builds the probe app
  ymir_harness_debug.patch  atomic pinned-core diagnostics (CPU steps, VDP, watches)
  ymir_gradation_sse_fix.patch   correctness fix for the SSE2 blur mask blend
  src/cpu_profile.hpp  bounded emulator-independent CPU accounting
  src/probe_main.cpp  links ymir-core; boots an ISO, dumps state to JSON
  src/png_writer.hpp  dependency-free PNG writer for --screenshot
  scripts/*.pad       input timelines for --pad-script
  tests/*.py        unittest assertions over the emitted JSON
  run-harness.sh     POSIX wrapper for the native Ymir probe
  run-harness.ps1    Windows wrapper matching build-example.ps1 conventions
```

## Bounded SH-2 diagnostic profiles

The existing probe can collect both CPUs without the GUI or `ymir-dbg`.
Headless video rendering runs synchronously so a screenshot/VRAM inspection
cannot race a renderer thread or capture an older field depending on host
tracing speed. `boot.synchronous_video_readback` records this correction;
it changes host execution/readback ownership, not the guest VDP clock.
`--sh2-cache on|off` explicitly selects **emulated cache behavior**, separately
from each guest CPU's CCR. The default remains `off` for compatibility. Every
boot report records the actual setting and the two final CCR values. New
performance comparisons must specify the setting; old cache-off observations
must not silently become cache-on baselines.

```sh
probe --iso example.iso --bin example.app.bin --bios /private/saturn.bin \
  --frames 1200 --sh2-cache on --debug-profile /private/run/debug \
  --trace-from 900 --trace-frames 30 --trace-capacity 262144 \
  --snapshot-pc 0x06004000 --out /private/run/probe.json
```

Use `.app.bin` for injection, not the raw-sector CD `.bin`. For a retail CUE,
omit `--bin` and use `--boot-mode bios`; media user data supplies the IP header
for ISO, raw BIN/CUE and other supported loaders. An optical boot is not
established merely by observing the conventional `0x06004000` entry checkpoint.
Inspect execution and screenshots past the BIOS. `--pad-script` already connects
P1; do not also replace P1's report callback with `--port-device 1:pad` or
`--device-script`.

For multi-chunk SMPC tests, `--port-device 1:test-tap --port-device 2:test-tap`
injects fixed report bytes for two six-device adapters. This is a synthetic
INTBACK stream, not an electrical model of a multitap. The harness patch also
uses IREG0 bit-7 transitions for CONTINUE, as described by the SMPC manual.
`harness/tests/test_input_multitap_probe.py` checks a captured input demo when
`LIBSATURN_INPUT_TAP_DUMP` and `LIBSATURN_INPUT_MAP` are set.

The trace window uses zero-based **program** frame indices, excluding the
pre-injection BIOS setup. Each CPU's histogram, event stream and PC snapshots,
and the shared frame log, have an independent capacity (default 65,536;
maximum 1,048,576). A full buffer increments dropped counts, sets `truncated`
and exits nonzero **after writing the evidence**. A smaller window or larger
capacity is required before claiming a complete profile. Collection is opt-in;
tracing can slow the host, so confirm cadence without these options too.

The prefix produces:

- `.pc.csv`: exact-PC instruction counts and summed interpreter execution-step
  costs, separately for Master and Slave. Addresses are decimal and retain
  cached/uncached aliases. This is exclusive PC attribution, not a reconstructed
  inclusive call profiler.
- `.events.csv`: calls, returns, interrupts, DIVU starts and DMAC starts. Call
  and return events occur before their instruction/delay slot completes;
  cumulative instruction/cycle columns identify that boundary. Interrupt targets
  are vector numbers; DMA PC/target columns hold source/destination addresses.
- `.snapshots.csv`: pre-instruction PC/PR/SR/GBR/VBR/MACH/MACL/CCR and R0–R15 at
  each exact `--snapshot-pc` match, for either CPU, followed by eight instruction
  words obtained through the side-effect-free instruction peek interface.
  These preserve code for disassembly even when a later overlay replaces it.
  At most 64 PCs can be selected.
- `.frames.csv`: cumulative CPU costs, PCs, CCRs and VDP registers per sampled
  field, plus draw begins/ends, framebuffer swaps and completed draw generations
  first observed in an active display field. These VDP counters include BIOS
  activity; compare endpoint differences. Automatic drawing can execute the
  same command list again: completed generations are **not** distinct pixels
  or application-submission counts. Last begin/end/swap timestamps use the
  scheduler clock, not CPU instruction cost.
- `.json`: schema version, pinned Ymir revision, configuration, totals and drops.

Step costs come from Ymir's interpreter return values, including modeled access
costs. Interrupt entry is accounted separately from instructions. Sleep/standby
time and separately advanced DMA are excluded. `--profile-cycles` retains its
old format: it measures elapsed scheduler time per field, usually fixed, and
must **not** be treated as a CPU function profile. None of these measurements
certifies physical Saturn timing or fills gaps in Ymir's timing model.

`ctest --test-dir harness/build-macos --output-on-failure` checks bounded
accounting and real interpreter hooks without a BIOS. The latter executes a
known call/return program with delay slots, verifies register results and every
returned step cost, isolates Master/Slave costs, and checks NMI entry with
cache emulation off/on. CLI tests reject malformed windows/capacities/addresses.
The previous three overlapping core patches are consolidated into
`ymir_harness_debug.patch`, allowing clean and already-patched configuration.

## Building and running

```powershell
cmake -S harness -B harness/build   # first run also fetches + builds Ymir
cmake --build harness/build
.\harness\run-harness.ps1 vdp2_rbg0_ground
python -m unittest discover harness/tests
```

A Sega Saturn BIOS/IPL image is required and is **not** committed here (same
policy as the rest of the repo's emulator tooling — see `emulators/README.md`
and `run-example.ps1 -BiosProfile`). Point `run-harness.ps1` at one with
`-Bios <path>` or the `LIBSATURN_BIOS` environment variable. It's still
required even though the disc boot is bypassed — the probe needs it to reach
a stable hardware-init state before injection, and it's what real Saturn
software would run under.

`-BootFrames` (default 90) controls how many frames of BIOS-only execution
run before injection; `-Frames` (default 60) controls how many frames run
afterward, with our code in control.

For deterministic before/after measurements, the wrapper can pass through
`-ProfilePc`, `-ProfileCycles`, `-ProfileInstructions` and
`-ProfileTransfers`. The last option writes CSV columns for VDP1 VRAM, VDP2
VRAM and VDP2 CRAM words submitted in each frame. The counters are supplied by
the pinned-Ymir patch at the central VDP memory-write boundary; they are not
pixel-difference estimates. `-ProfileInstructions` enables Ymir's SH-2 debug
tracer and counts executed master/slave instructions, while the cycle profile
reports the fixed emulated system-clock budget for context.

The `dual_sh2` example has one additional direct-injection compatibility step.
Ymir's current `SSHON` implementation resets the Slave from the generic SH-2
reset vector and does not emulate the Saturn BIOS's vector-`0x94` Slave handoff.
`run-harness.ps1` resolves `_saturn_slave_entry` from the build map and places
that address in Ymir's emulated IPL reset vector before the example issues
`SSHON`. The guest image and its real SMPC/FRT/mailbox path are unchanged; this
shim only makes the second-CPU bootstrap reachable in the direct-injection
harness. `harness/tests/test_dual_sh2.py` asserts that both instruction
counters are non-zero in the same run.

### Skybridge parallel validation

Run `run-skybridge-parallel-validation.ps1 -Bios <your-BIOS-path>` to execute
the matched 360-gameplay-sample MASTER/SLAVE/AUTO benchmark, validation-only
forced gem-split profiles, and isolated real-executor fault injections. The
route and per-frame artifacts are under `scripts/` and
`build/skybridge_parallel_validation/`, respectively. The generated report
checks structured gameplay/pose/merge parity, confirms actual per-type task
dispatch and gem partitioning, and summarizes guest frame timers alongside
Ymir instruction/cycle observations. Timer quantization and emulator-vs-hardware
limits are included in the report; these measurements alone do not assert FPS
or speedup. See
[`docs/SKYBRIDGE_PARALLEL_INTEGRATION.md`](../docs/SKYBRIDGE_PARALLEL_INTEGRATION.md)
for the validation scope and interpretation, and
[`docs/PARALLEL_RUNTIME_BENCHMARKS.md`](../docs/PARALLEL_RUNTIME_BENCHMARKS.md)
for the recorded 360-frame measurements and the current Ymir Slave-FRT limit.

### Pad polarity

Ymir reports pad state active-low: `peripheral_report.hpp` documents the field
as "Button states (1=released, 0=pressed)" and the `Button` enum's `Default` is
`All`. `Button::None` therefore means *every button held*. `probe_main.cpp`
converts through `pad_report()`, so `--pad-script` and `--pad-button` take
buttons in the obvious sense: `LEFT` means left is down and nothing else is.

This was inverted before 2026-09-13, which silently held START (restarting any
example that watches for it) on every scripted run. To check the conversion,
run `examples/input_debug` under a script whose current line is `NONE` and
confirm every HELD bit reads 0.

### Screenshots and frame rate

`scripts/ymir_shots.py` wraps the probe for everyday checks: it runs a built
example (or any disc, with `--cue`, `--bin` and `--map`), plays a pad script,
saves the screenshots with a contact sheet and prints the frame rate.

    python3 harness/scripts/ymir_shots.py vf3_fight --ram-cart 4m \
        --pad harness/scripts/vf3_fight_win.pad --shots 500 800-1000:100 --out /tmp/shots

## Backup RAM / save persistence

The probe can attach a real file-backed 32 KiB internal Backup RAM image with
`--backup-ram <path>`. The PowerShell wrapper exposes the same option as
`-BackupRam`. Ymir maps the image write-through, so writes made by the guest
survive after `probe.exe` exits and can be observed by a fresh emulator
process.

When a Backup RAM image is attached, `probe.json` contains a
`backup_memory` object with:

- header validity, byte/block capacity and used blocks;
- the logical BUP directory (filename, comment, language, date and block use);
- exported payload size, FNV-1a hash and the first 64 payload bytes for each
  record.

That data is an emulator-side observation used to prove persistence; guest code
still reaches storage through the Saturn Boot ROM BUP library. The harness does
not bypass LibSaturn's save implementation to create `LIBSAT_DEMO`.

For the end-to-end two-process acceptance test:

```powershell
.\harness\run-save-persistence.ps1 -Bios .\bios\saturn_bios_us.bin
```

The script deletes its test Backup RAM image, launches
`examples/save_backup_demo` once, exits the emulator, then launches a second
fresh probe against the same image. The Python assertion requires the guest's
versioned `LIBSAT_DEMO` record to contain boot count 1 after the first process
and boot count 2 after the second. A same-process write/read check alone is not
accepted as persistence proof.

`run-harness.ps1 save_backup_demo` automatically uses
`harness/build/save_backup_demo.bup` when `-BackupRam` is omitted, which is
convenient for manual restart testing. Delete that file to simulate a new
formatted Ymir Backup RAM image.

## Backup Memory cartridge inspection (read-only fixture)

The probe accepts `--backup-cart <existing-path>` (PowerShell:
`-BackupCart <existing-path>`) **in addition to** `--backup-ram`. This is
an initial read-only diagnostic for the persistent Backup Memory cartridge,
**not** support for cartridge writes in the LibSaturn save API.

The cartridge image must already exist and have a Ymir-supported size (start
with an isolated 512 KiB test image). Ymir loads it via `LoadFrom` with
`copyOnWrite=true`, then attaches a `BackupMemoryCartridge` before guest
execution. The probe never calls `CreateFrom` on this path and never
resizes/formats an existing image. Guest writes, if any, remain private to
the emulated process and cannot change the supplied file.

The `backup_cartridge` JSON object is independent of the internal
`backup_memory` object. It reports image metadata, file names, raw-memory
hashes before/after guest execution, and whether the guest changed its private
copy. **A cartridge-visible file in Ymir JSON does not prove the guest used
LibSaturn's cartridge save API.** That requires a separate BIOS-backed guest
write/verify/read acceptance test, after the BUP device selector and internal
persistence test are validated.

Use an isolated copy of a cart image, never an image containing valued saves.
No proprietary BIOS or personal backup image belongs in Git.

## Audio / SCSP regressions

For audio work, read [`docs/SCSP_AUDIO_STREAMING_GUIDE.md`](../docs/SCSP_AUDIO_STREAMING_GUIDE.md)
before adding assertions. The probe still does not capture final DAC samples, so
do not treat a successful screenshot as evidence that PCM playback is correct.

The probe now exports LibSaturn's reserved stream slots (28-31) under
`scsp.stream_slots`. It records slot activity, SA/LSA/LEA, current sample,
PCM width, loop mode, OCT/FNS, TL, DISDL/DIPAN and hashes of both 4096-sample
Sound RAM halves for the continuous S16 streaming layout.

Use `--scsp-trace` directly or `-ScspTrace` through `run-harness.ps1` to
capture the same state every program frame under `scsp.trace`.
`cd_streaming_jukebox` enables this trace automatically. Its acceptance test
compares consecutive Sound RAM hashes and fails if a refill rewrites both halves
or rewrites the half currently containing `curr_sample`.

That test intentionally uses Ymir's hardware state through
`saturn.SCSP.GetProbe().GetSlots()` plus `SCSP::DumpWRAM()`, rather than
inferring audio correctness from VDP state.



## Volatile DRAM expansion cartridge

The RAM-expansion mode is independent of the persistent Backup Memory cartridge.
Run the same demo with three configurations:

```powershell
.\harness\run-harness.ps1 ram_cart_demo -Bios .\bios\saturn_bios_us.bin -RamCart 4m -Frames 60
.\harness\run-harness.ps1 ram_cart_demo -Bios .\bios\saturn_bios_us.bin -RamCart 1m -Frames 60
.\harness\run-harness.ps1 ram_cart_demo -Bios .\bios\saturn_bios_us.bin -RamCart none -Frames 60
```

The JSON `ram_cartridge.bank_edge_verified` becomes true when the demo's eight-byte
pattern spans both physical banks correctly. You cannot use `-BackupCart` and
`-RamCart 4m/1m` at the same time, but internal `-BackupRam` remains independent.
Provide your own legally obtained Saturn BIOS image.


### Three-mode RAM expansion acceptance

Run `harness/run-ram-cart-acceptance.ps1 -Bios <your-BIOS-path>`.
It runs `ram_cart_demo` with none, 1 MiB, and 4 MiB configurations,
and checks the headless Ymir JSON for both detected capacity and successful
writes/reads over the boundary between DRAM0 and DRAM1.
The test requires a user-supplied BIOS and is intentionally not run in CI.

### Cached-texture / dynamic-face visual acceptance (opt in)

The mixed scene has a reproducible headless-Ymir screenshot and depth-occlusion
regression. Using your own BIOS and the pinned probe on Windows:

```powershell
.\\harness\\run-scene-cache-occlusion.ps1 -Bios .\\bios\\saturn_bios_us.bin
```

The script captures four **composited** 320x224 frames at guest frames 55
(actor behind the near wall), 105 (actor in front), 145 (camera A toggled)
and 175 (zoom B toggled). A Pillow-based assertion excludes yellow/cyan
checkerboard and white HUD pixels, then verifies that the in-front actor has
more visible red pixels than the actor behind the cached wall. It also checks
that both camera and zoom rebakes change the output. Original PNGs and
`probe.json` remain under `harness/build/scene_cache_occlusion/` for human
inspection. The harness's BIOS requirement and direct-injection limitation
still apply: this suite cannot certify cartridge timing or real hardware.
A missing BIOS/capture is *skipped*, never reported as visual validation.

## Optical disc boot versus injection

`run-harness.ps1` retains `-BootMode injection` by default. `-BootMode bios`
starts at the BIOS reset path and forbids application injection, forced PC and
the synthetic Slave vector patch. Optional `-CdbRom` selects the pinned core's
LLE CD model using a local user-provided dump. It does not download firmware.
`-DiscImage` and `-ApplicationBinary` can select an immutable package rather
than mutable example exports. BIOS traces include per-field PC/SR/VBR/R15,
HIRQ/CR1–CR4, validated marker values and the first observed application
instructions. Missing observations remain UNKNOWN.

Use `run-optical-tester.ps1` for guest-record assertions and
`run-optical-bios.ps1` for Mednafen BIOS screenshots and controller actions.
Mednafen captures require visual review; the runner does not auto-label a
screenshot as PASS. The current Ymir HLE full-BIOS run does not reach the optical
tester; its injection-based CD tests do pass. These are separate results.
See [execution evidence](../docs/NATIVE_SATURN_BOOT_EXECUTION.md).

## VDP2 hardware signoff bundle

`harness/prepare-vdp2-signoff.ps1` builds the Phase B M6 bundle: E01-E12 by
default plus E13 as a marked supplemental disc (`-CoreOnly` for the strict
twelve). It validates every `.bin`/`.cue` pair, checks the strict IP/ISO boot
header, writes `manifest.json` and `SHA256SUMS.txt`, and supports
`-CompareTo` for a clean-rebuild hash check. `harness/verify-vdp2-signoff.ps1`
verifies an existing bundle without building. `harness/dry-run-vdp2-signoff.ps1`
BIOS-boots every disc in Mednafen and captures one frame.

These are emulator/build checks, not hardware evidence. Ymir's probe cannot
complete a BIOS disc boot for these images; its evidence is direct injection
plus `run-acceptance-sweep.ps1`. The physical session protocol is
`docs/VDP2_HARDWARE_SESSION.md`.

## Known DIVU timing limit

The pinned Ymir core computes DIVU results immediately and does not model the
SH7604's 39-cycle normal-operation latency or result-register access waiting.
The probe labels this as `division_timing_model: immediate-result-no-busy-wait`
in ordinary and CPU-profile JSON. Functional quotient checks can pass while
this timing behavior remains incomplete.

The procedural `examples/division_latency_probe` demonstrates the limitation:
early NOP gaps cost elapsed time in Ymir, while a native-disc Mednafen run
shows the plateau expected when those NOPs overlap the division. Reproduction,
raw FRT medians and the source/manual comparison are recorded in
`docs/RENDERER_PIPELINE_STUDY.md` and `harness/studies/divu-latency/results.json`.
Ymir profiling remains useful for observed instructions, call sites, register
values and workload comparisons, but it cannot qualify a division-overlap
optimization or certify physical-hardware cadence with this model.
