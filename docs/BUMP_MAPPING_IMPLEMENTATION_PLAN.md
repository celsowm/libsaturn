# Native palette-driven bump mapping and normal mapping

Status: proposed implementation plan (not an implemented feature).  
Target: LibSaturn main; public C API, C++ internals, offline Python tooling, SH-2 fixed-point runtime.  
Baseline inspected: LibSaturn `3e3e394db266417a4e1fd09478d86b4ba54c6a55`; Jo Engine `bbd557080358362f02e55990e2aa264cd6708883`. Recheck HEAD and repository contracts before coding.

## 1. Executive summary

Add dynamic tangent-space normal-map lighting to VDP1 textured quads by combining immutable indexed character patterns with independently relit VDP2 CRAM banks. A texel selects a quantized pair of albedo and tangent-space normal; the SH-2 evaluates lighting once per occupied palette entry, not once per texel. VDP1 performs its ordinary distorted-sprite rasterization and VDP2 resolves the resulting color codes. This preserves existing geometry, painter ordering and texture residency while producing relief and view-dependent highlights.

Jo Engine demonstrates the feasibility of this approach. Our objective is to implement an independently engineered, resource-safe version integrated into LibSaturn's HAL, texture ownership, scene compiler, frame publication, asset pipeline and test harness. Scaling beyond the demonstration is a measured goal, not a claim that the Saturn has programmable pixel shaders.

Deliver the simple single-CPU reference and a real demo before optimizing. Do not add a parallel scheduler, alternate scene renderer or second palette allocator merely for this feature.

## 2. References and existing foundations

- [Jo Engine bump.h](https://github.com/johannes-fetz/joengine/blob/bbd557080358362f02e55990e2aa264cd6708883/jo_engine/jo/bump.h), [bump.c](https://github.com/johannes-fetz/joengine/blob/bbd557080358362f02e55990e2aa264cd6708883/jo_engine/bump.c), [offline converter](https://github.com/johannes-fetz/joengine/blob/bbd557080358362f02e55990e2aa264cd6708883/Compiler/COMMON/jo_bump.py), [sample](https://github.com/johannes-fetz/joengine/tree/bbd557080358362f02e55990e2aa264cd6708883/Samples/demo%20-%203D%20bump%20mapping). Study the technique and reproduce its observable semantics for an A/B comparison; do not copy implementation unless explicitly chosen and all applicable license notices retained.
- [VDP1 color modes](sega_saturn_hardware/hard/vdp1/hon/p06_36.md) and [VDP1 color-bank overview](sega_saturn_hardware/hard/vdp1/hon/p01_13.md). The checked-in Sega manuals are normative; cross-check VDP2 sprite type, color calculation, CRAM mode and sprite color offset against the corresponding VDP2 manual. Emulator behavior is evidence, not a substitute for hardware specification.
- [VDP1 API](../include/saturn/vdp1.h): native formats INDEXED8 and LUT4 today; the palette field has format-dependent semantics. Existing formats and numeric values must remain unchanged.
- [VDP2 allocator](../include/saturn/vdp2_alloc.h), [allocator implementation](../src/hal/vdp2/allocator.cpp), [VDP2 API](../include/saturn/vdp2.h): granular CRAM ranges, transactions, palette upload, usage counters; bank 0 reserved by current allocator.
- [Texture API](../include/saturn/texture.h): logical handles, retained source, update rules, lifetime and residency; no leaking native VRAM addresses into game-facing APIs.
- [Scene API](../include/saturn/scene.h), [scene faces](../include/saturn/scene3d_faces.h): common ordered face list, immutable compiled material prefixes, per-face Gouraud support and explicit near-plane fallback. No allocation or implicit texture upload during ordinary submission.
- [Model API](../include/saturn/model3d.h), tools/model_pipeline/: offline face texture baking with canonical A/B/C/D orientation.
- [Skybridge palette animation](../examples/skybridge_3d/background.c): small CRAM updates without rewriting image data.
- [LUT4 Gouraud demo](../examples/lut4_gouraud/README.md): alternative RGB-CLUT shading, not equivalent to independent CRAM normal-map lighting.
- [Character material contract](CHARACTER_RENDERING_3D.md): palette sharing and explicit refusal of unsupported INDEXED8 Gouraud arithmetic.
- Follow [AGENTS.md](../AGENTS.md), reuse existing POSIX/PowerShell wrappers, host tests and pinned Ymir harness. Inventory current dual-SH-2 task and DMA contracts before selecting concrete scheduler calls.

## 3. Requirements, scope and terminology

### Required MVP
- Modes 2 and 3 (64/128-color banks, one byte per texel), with a transparent index zero and 63/127 usable lighting entries.
- Static planar quads with one directional light, ambient, diffuse and optional Blinn-Phong specular; camera and object rotation change the perceived relief.
- One immutable indexed texture shared by multiple faces, with independently owned aligned CRAM ranges; support material flattening for comparisons.
- Fixed-point reference lighting, deterministic converter, checked asset loading, explicit creation/destruction and bounded per-frame work.
- Compatibility with normal opaque indexed and RGB faces in the same scene, subject to a validated VDP2 sprite profile.
- Real sample, automated host and emulator regressions, documentation and resource accounting.

### Subsequent scope
Indexed16 CRAM mode (not existing LUT4 RGB mode), palette sharing by lighting equivalence, importance-aware allocation, lighting LOD, point lights, Slave SH-2 tasks, offline model import and deforming geometry. These must not delay the MVP. No promise of arbitrary UV interpolation, depth buffering, parallax mapping, displacement, real self-shadowing, arbitrary modern PBR, or unrestricted full-resolution per-texel normals. Do not conflate the effect with VDP2 rotation backgrounds or Gouraud interpolation.

## 4. Hardware contract and resource limits

| VDP1 color mode | Texel storage | CRAM entries per bank | Opaque indices (index 0 reserved) | Byte alignment of CRAM bank |
|---|---:|---:|---:|---:|
| 2 | 8 bpp | 64 | 63 | 128 |
| 3 | 8 bpp | 128 | 127 | 256 |
| 4 (existing) | 8 bpp | 256 | 255 | 512 |
| 0 (future) | 4 bpp | 16 | 15 | 32 |

The CMDCOLR value for a color-bank texture contains the color-code base plus any explicitly supported sprite attribute bits; it is not the same as a logical 256-entry palette number or a LUT4 address. Derive masks from manuals, not from arithmetic on the old palette_override value. Assert alignment in color-code units and that all address bits survive the chosen VDP2 sprite type. Do not silently truncate a bank or overwrite priority/color calculation bits. Verify end-code disable or handling; maximum index, zero, flips and transparency must be tested explicitly. Confirm RGB555 packing and MSB meaning in CRAM for the selected profile.

With 2,048 usable color codes in the appropriate CRAM mode, theoretical maximum independent 64/128/256-entry banks is 32/16/8. With LibSaturn's bank 0 reserved, the allocator has at most 1,792 codes, or 28/14/7 such banks before other consumers, alignment/fragmentation and sprite-type limitations. For example reserving two additional 256-entry banks leaves 1,280 codes, at most 20 or 10 independently lit faces. Never advertise these maxima as guaranteed usable capacity; background/HUD, sprite code masks, color offsets, CRAM mode and actual fragmentation reduce them. Do not reserve bank 0 or switch CRAM modes implicitly.

For N unique 64-entry banks, nominal CRAM occupancy is 128*N bytes; for 128 it is 256*N. A 64x64 INDEXED64 or INDEXED128 texture costs 4096 VRAM bytes (before alignment), regardless of number of faces sharing it. A full 64-entry palette upload is 128 bytes per bank. At 60 Hz, 12 banks require 92,160 bytes/s of palette writes, excluding overhead; this is arithmetic, not a measured bus cost. At 320x224/352x224 validate 16-bit framebuffer paths first; high resolution, rotation framebuffer, sprite windows, additive and translucent modes are out of MVP unless separately qualified.

### Timing hazard
VDP2 looks up CRAM while displaying the VDP1 framebuffer. Two VDP1 command banks or two framebuffers do NOT by themselves protect CRAM. A bank cannot be reassigned while a displayed framebuffer still refers to it. Validate the existing VBlank/frame handoff, field timing and missed-frame behavior. Stage palettes in WRAM; publish only at a verified safe boundary coupled to the intended framebuffer. If atomic presentation cannot be guaranteed with one bank set, use alternating CRAM allocations where capacity permits, or deliberately retain the previous complete frame/palette pair. Do not assume that a VDP1 draw-end interrupt means it is safe to overwrite every visible color code. Measure safe-window transfer limits and account for PAL/NTSC, DMA and competing VDP2 updates. No tearing, half-updated banks or accidental relighting of the previous scene.

## 5. Architecture and layering

Proposed paths (adapt to existing layout after inventory):
- include/saturn/bump.h: high-level C API; include via saturn.h as appropriate.
- src/graphics/3d/lighting/: pure fixed-point lighting kernels, tangent basis and reference comparison; no direct register writes.
- src/graphics/3d/bump/: material parsing, resource ownership, per-instance bindings, bounded planning, staging and telemetry.
- Existing VDP1 HAL and graphics command compiler: new native bank modes and checked CMDCOLR encoding.
- Existing VDP2 allocator and frame publication: alignment, claims, safe palette writes, frame lifetime.
- tools/model_pipeline/ or tools/bump/: deterministic conversion and integration with canonical face baking.
- examples/bump_mapping_3d/, host tests and harness fixtures under existing conventions.

Data flow: albedo + height/normal source -> offline quantizer -> indexed pattern + albedo/normal table -> validated load and resident shared pattern -> visible face tangent/light/view transform -> bank assignment -> fixed-point palette staging -> existing command queue/compiled prefix -> synchronized presentation. All persistent allocation happens outside the steady-state frame. Caller-provided capacities or preallocated scratch are required; no per-face heap calls, hidden I/O or blocking worker waits inside the drawing hot path.

### 5.1 HAL changes
Audit all switches and comparisons involving SAT_VDP1_TEXTURE_INDEXED8, LUT4, format-dependent storage size, upload, native descriptor validation, texture regions, projected command prefixes, color calculation, sprite flags, distorted/scaled/normal drawing and tiled submission. Append distinct format constants (names provisional INDEXED64/INDEXED128). Both remain 8 bpp; no reuse of LUT4 semantics. Keep existing CMDCOLR packing unchanged for old formats. Add a single checked encoder accepting format, aligned color-code base and compatible attributes; use it in both general and fast command paths. Unit-test exact CMDPMOD and CMDCOLR words; unsupported flags return explicit errors, not a silent fallback to INDEXED8. Confirm precompiled material residency and immutable prefix contracts. Preserve old output byte-for-byte on existing scenes.

### 5.2 Palette ownership
Extend the existing allocator with an aligned reservation variant and matching transactional operation (names provisional). Alignment expressed in codes, power-of-two, constrained within one 256-code bank; honor existing bank 0 reservation. Invalid alignment/count, exhausted or fragmented space, duplicate/stale free and open transaction behavior must be tested. If current ownership metadata cannot distinguish overlapping stale ranges, use generation-tagged resource ownership at the higher layer; do not claim the bitmap alone prevents stale handles. Account for externally configured sprite profiles and existing background ranges. No separate raw CRAM allocator.

Stage a whole logical palette batch and preflight every range, source size, frame token and time budget before the first hardware transfer. Hardware failures after writes are not magically reversible; define dirty/pending state, recovery and refusal to publish partial pairs. Pin ranges until no queued, worker, drawing or displayed frame can reference them. Defer release by the proven framebuffer lifetime. Restore exact allocation state on pre-publication failures.

### 5.3 Pattern and material ownership
Separate immutable texel residency from CRAM palette residency. If existing texture handles bind one palette per owner, introduce an internal owned-pattern abstraction or extend existing manager to support multiple bindings; do not upload the same texels once per face. Preserve texture generations, region/refcount semantics and ordinary managed texture API. Each material owns or retains one pattern and its read-only entry table. Each instance owns its face basis data and references material handles; each frame owns bank assignments and staging. Destruction while referenced must return busy or defer through the documented ownership mechanism. No mutable global light parameters; lights belong to a frame/context.

## 6. Asset format and offline converter

Proposed versioned binary format LSBM v1 (name provisional, independent of JBM). All integer fields big-endian, explicit offsets, no host structure memcpy; exact byte layout to be frozen in a separate format specification before implementation. Recommended header: magic, version, header size, flags, width, height, bank capacity, entry count, normal convention, entry stride, table/pattern offsets, lengths, reserved fields. Entry record: RGB888 or explicitly defined linear RGB representation, signed Q1.14 nx/ny/nz, reserved bytes. Texels are one byte each, index 0 transparent, remaining values 1..entry_count. Enforce VDP1 width multiple of eight, 8..504, height 1..255, supported bank capacities, nonzero entries, exact lengths, offset bounds/nonoverlap, no overflow and no unsupported flags. Validate normals within tolerance and reject invalid or zero vectors. Zeroed reserved fields and canonical serialization ensure deterministic builds. Decide whether trailing bytes are rejected; prefer strict canonical files. A file-backed loader should wrap the same memory parser, with no retained dangling input pointers. Fuzz the parser under sanitizers.

Converter command proposal:
```sh
python3 tools/bump/convert.py --albedo stone.png --height stone_h.png \
  --strength 4 --entries 63 --output stone.lsbm --report stone.json
python3 tools/bump/convert.py --albedo metal.png --normal metal_n.png \
  --normal-y up --entries 127 --output metal.lsbm
```
- Require matching source dimensions or explicit deterministic resampling. Accept PNG initially; handle alpha by a documented cutout threshold; never cluster transparent pixels.
- Height input: finite differences with explicit edge mode (clamp/wrap), strength and texel spacing. Normal input: decode RGB to signed vector, explicit Y orientation, normalize, reject invalid input; glTF normal maps are non-color data. Document source image top-left versus canonical face orientation.
- Jointly quantize albedo and normals (not just colors); choose deterministic seed, initialization, stable tie breaking, weighted color/normal error and normalized cluster centroids. Evaluate a deterministic median-cut or k-means implementation against separate quantization; choose based on measured quality and reproducibility. Never claim one index can represent two independent normals.
- Record color-space assumptions (sRGB input, linear-light reference, final RGB555 quantization), explicit runtime-compatible transfer/LUT policy, color RMS, angular mean/p95/max, occupied entries, output bytes and source SHA-256. Generate preview for flat and multiple light directions. Avoid new heavyweight dependencies unless justified.
- Use procedural bricks, brushed metal and a smooth normal sphere/plane as reproducible fixtures. Test identical colors with opposing normals, different colors with equal normals, alpha borders, wrap seams, extreme normals, rectangular sizes and 63/127-entry limits.
- Phase 2 model pipeline: bake albedo and normals together using the same face UV transform, including mirrored UV handedness and atlas seams. For rotated or mirrored UVs, reorient the tangent normal components, not merely image pixels. Support glTF/Blender explicit material flags; report skipped or unsupported inputs. The Saturn runtime does not parse glTF, PNG or OBJ.
- Optional JBM import is a separate compatibility tool; do not make Jo Engine's format a dependency or distribute its assets without license verification.

## 7. Mathematical reference and fixed-point kernel

Canonical quad convention is A/B/C/D, with outward normal cross(D-A,B-A) in current model pipeline. Let T = normalize(B-A); N = normalize(cross(D-A,B-A)); B_t = normalize(cross(T,N)) under this chosen handedness. Verify sign against flat +Z texture normal and actual renderer winding. Orthogonalize nonorthogonal edges; reject degenerate faces or use explicit flat fallback. Do not divide by zero. Face center is the average of the four vertices, computed with widened intermediates. Precompute T/B_t/N and centers for rigid local meshes. Nonuniform scale needs a correct inverse-transpose normal transform and reorthogonalization or explicit refusal in MVP. For skinned/deforming quads, recompute basis from deformed geometry in a later phase.

Convert light and eye to object space once per rigid instance using existing transforms. For a directional light L points from surface toward light. V = normalize(eye - face_center), H = normalize(L+V). Project L and H into tangent space using dot products with T/B_t/N. Handle zero-length L, V or half vectors deterministically; disabled specular is preferable to undefined results.

For each palette entry with unit normal n and albedo a:
- d = max(dot(n,L_t),0)
- s = max(dot(n,H_t),0)^p
- g = clamp(k*L_t.z,0,1), a macro-surface terminator term preventing light leakage on the back side; k is configurable with documented default and reference comparison.
- output = saturate(a*(ambient + diffuse*g*d) + specular*g*s) per RGB channel; optional colored light in later revision.
- quantize to RGB555 using documented rounding. Keep transparent index zero unchanged.

Use Q1.14 normals and unit vectors, existing Q16.16 transforms, widened intermediates for multiply-accumulate, explicit rounding and saturation, no signed-overflow UB and no implementation-dependent negative shifts in portable reference. Establish error bounds with a double-precision oracle. Optimize with repeated squaring for power-of-two shininess (define exponent exactly), cached terms, branch reduction or lookup tables only after reference parity. Do not use runtime floating point or expensive per-entry normalization. Ambient-only and flat-normal cases may bypass unnecessary work, but must be numerically equivalent to the selected reference. Document color-space trade-off and compare to Jo Engine's byte-domain lighting when measuring equal workloads.

### Test vectors
Axis-aligned faces, 90/180-degree rotation, light parallel/opposite/grazing to normal, eye at face center, opposite light/view, mirrored face orientation, black/white/saturated albedo, maximum intensities, specular disabled, extreme coordinates, repeated frames, all entry counts. Verify invariants: output channels bounded, zero lighting remains zero, ambient-only independent of eye, flat-normal entries with same albedo equal, rotation covariance within tolerance, no specular behind macro surface. Target <=1 RGB555 step per channel versus reference for well-conditioned cases; record and explicitly approve any exceptions instead of widening tests arbitrarily.

## 8. Proposed C API and lifetimes

Names and signatures below are design sketches, not an existing ABI. Use project result codes, types, opaque/generation-tagged handles and allocator conventions; review API before freezing.
```c
/* Proposed, illustrative declarations. */
sat_result_t sat_bump_material_create(
    sat_bump_context_t *ctx, const sat_bump_asset_t *asset,
    sat_bump_material_t *out);
sat_result_t sat_bump_material_load_memory(
    sat_bump_context_t *ctx, const void *data, size_t size,
    sat_bump_material_t *out);
sat_result_t sat_bump_material_destroy(
    sat_bump_context_t *ctx, sat_bump_material_t material);
sat_result_t sat_bump_instance_create(
    sat_bump_context_t *ctx, const sat_bump_instance_desc_t *desc,
    sat_bump_instance_t *out);
sat_result_t sat_bump_instance_destroy(
    sat_bump_context_t *ctx, sat_bump_instance_t instance);
sat_result_t sat_bump_frame_begin(
    sat_bump_context_t *ctx, const sat_bump_frame_desc_t *desc);
sat_result_t sat_bump_frame_collect(
    sat_bump_context_t *ctx, sat_bump_instance_t instance,
    const sat_bump_pose_t *pose);
sat_result_t sat_bump_frame_prepare(sat_bump_context_t *ctx);
sat_result_t sat_bump_frame_submit(
    sat_bump_context_t *ctx, sat_scene_t *scene);
void sat_bump_frame_stats(
    const sat_bump_context_t *ctx, sat_bump_stats_t *out);
```
Use actual scene type from HEAD (do not introduce a conflicting sat_scene_t alias). Context creation receives maximum materials, instances, faces, banks, worker jobs, staging bytes and policy; provide size/alignment query or caller-owned storage following existing conventions. Frame descriptor holds light, camera, frame ID, scene/profile, budgets and fallback policy. Collection is non-owning only for documented lifetime, otherwise copies small descriptors to preallocated scratch. Explicit state machine: idle -> collecting -> prepared -> submitted -> pending presentation -> retired. Abort/reset returns resources without altering published frame; invalid call order fails. Material/instance destruction after collection is prevented until retire. Stats include fallback causes, bank pressure, cache hits, worker cycles, palette bytes, uploads, timings and frame generation.

Provide a low-level standalone palette-light function for tests and specialized callers; no register writes from this function. No requirement to use high-level bump context for raw new color-bank draws.

## 9. Scene integration, culling and compiled materials

Preserve common painter sorting and existing fast path for unaffected RGB/indexed materials. Use existing projected or world face submission, not a parallel renderer. Collect only actually visible eligible faces where the existing pipeline exposes visibility safely; do not reserve a bank per culled face. Precomputed face basis may survive culling; dynamic bank assignment occurs after visibility but before command compilation/emission. If visibility and emission are currently inseparable, introduce a bounded planning hook rather than duplicate transform/cull work.

An immutable projected material prefix contains CMDCOLR. Do not mutate a shared descriptor behind a cached program. Either compile a bounded per-bank binding table after allocation or extend the projected program with an explicitly validated dynamic color-code field at emission; document exact invalidation, generation and cost. Group reuse by stable material/lighting key rather than pointer equality. Maintain original source pattern address and dimensions across palette variants. Test mixed materials, same texture different banks, same bank multiple faces, near clipping and painter ordering. Preserve existing solid fallback for clipped distorted sprites; no incorrect UV remapping or hidden tessellation. Keep opaque indexed profile initially; reject conflicting Gouraud/half-luminance/transparency/color-calc and unsupported sprite attributes unless separately proven. Index zero cutout and face flips must behave identically in raw and compiled paths.

## 10. Scaling: sharing, cache, LOD and parallelism

### 10.1 Exact sharing first
A bank key contains material identity/generation, color-space/kernel version, entry count/format, light settings, tangent-space L/H (or exact output palette), terminator and relevant profile. Identical output palettes can share a bank even across objects. Hash for lookup, compare full key or full palette to defeat collisions. Keep assignment deterministic with stable face IDs and stable tie breaks. If bank contents already match, skip writes; if lighting is unchanged for 600 frames, expect zero redundant palette uploads after initialization. Cache CPU results independently from live CRAM residency. Do not evict visible/pending generations.

### 10.2 Approximate sharing and LOD (opt-in)
Quantize light/view directions into measured bins; compare RGB555 and image error against exact reference. Use screen-projected area, authored priority and distance, not distance alone. Example policy: hero exact 127 entries -> mid exact/shared 63 entries -> coarse shared quantized lighting -> flat material/Gouraud or authored baked texture. Changing 127 to 63 requires a separately quantized compatible pattern, never reinterpreting arbitrary high indices. Flat fallback must have correct ordinary palette/texture binding; do not read another face's palette. Add hysteresis and temporal stability to avoid flicker and palette churn. Track every downgrade reason (capacity, cycles, profile, invalid basis, missing variant, deadline). No silent black or missing surface on capacity pressure; explicit strict mode returns capacity before publication. Define deterministic priority and fallback ordering. Sweep budgets and quantify visual loss.

### 10.3 Dual SH-2
Only after single-core reference qualification, inventory existing worker task API and ownership rules. Master handles visibility, allocations, command publication and CRAM transfer. Slave processes disjoint ranges of immutable entry/light inputs into dedicated WRAM staging buffers, never CRAM, VDP1 commands or shared allocators. Use existing shared memory/cache coherency rules, alignment and mailbox/sequence fencing; publish completion only after writes visible. Chunk work to amortize dispatch; use a measured threshold below which master computes directly. No unbounded spin; deadline policy either computes before safe publication, applies documented fallback, or retains previous complete frame. Do not reuse worker scratch until confirmed completion. Reject stale generation results and ensure master fallback does not race with an active worker. Benchmark 1, 6, 12, 24 candidate faces and 63/127 entries under real concurrent render/audio workloads; report wall time, master/slave active cycles, dispatch overhead, stalls and bus contention. Parallel speedup is a hypothesis; retain single-core backend as oracle and fallback.

### 10.4 DMA
CPU writes are sufficient for first proof. Compare existing safe DMA mechanism against CPU copy for contiguous palette batches; avoid assuming SCU DMA availability or cheaper transfers at tiny sizes. Coalesce adjacent dirty ranges without overwriting intervening owned colors. Schedule with current VBlank budgets and audio/graphics transfers; do not invent a second DMA ownership model. Test skipped frames and overload. Implement only if measurement shows benefit.

## 11. Demo and qualification workload

Create examples/bump_mapping_3d with reproducible procedural assets and build registration. Use ordinary scene/camera APIs and real shared indexed textures. Show:
- Two identical planar brick surfaces side-by-side, one flat normal table and one relief, same albedo/lighting/geometry.
- A rotating six-face cube with independent banks; move light and camera separately; metallic sample highlights; bank 63/127 toggle with correct separate assets.
- Mixed ordinary textured/RGB geometry and background/HUD, multiple instances, culling and stress mode that intentionally exceeds capacity.
- Input toggles: pause/reset, flat/bump, move light, specular on/off, quality/LOD, master/parallel (when implemented). Fixed scripted camera/light path for automated capture.
- HUD: actual rendered frames vs display fields, visible faces, unique banks, occupied/free CRAM codes, pattern VRAM, staged and uploaded bytes, lighting cycles, palette publication time, frame misses, fallback counts and worker status.
- Build in both Make/CMake and installed SDK routes where current examples require it, provide README and reproducible conversion recipe. No screenshot-only demonstration; export command/register traces and counter dumps.

## 12. Verification strategy

| Layer | Required evidence |
|---|---|
| Host pure math | Float oracle, edge vectors, random seeded sweep, exact single/dual kernel parity, UBSan/ASan where supported |
| Asset tooling | Determinism, quantization errors, malformed inputs, binary round-trip, endian/length/stride validation, fuzz corpus |
| HAL | CMDPMOD modes 2/3, CMDCOLR masks, stride, max index/end code, flipped sprites, unsupported combinations, old command parity |
| CRAM | Alignment, fragmentation, exact rollback, exhaustion, coexistence with backgrounds, lifetime/stale generation, no bank 0 claims |
| Frame | No mid-display relighting, safe boundary, missed frame, skipped draw, abort, display generation and CRAM ownership consistency |
| Scene | Mixed materials and independent bindings, raw vs compiled output parity, culling, near-plane fallback, destruction and stale prefix refusal |
| Performance | CPU/CRAM timings and counters, stable no-change frame, pressure sweep, no regressions to existing demos |
| Emulators | Ymir register/RAM/CRAM/command snapshots and deterministic screenshots; Mednafen visual cross-check using BIOS boot; NTSC and PAL |
| Hardware | Real Saturn captures and measured safe publication window; mark pending until run, never call emulator-only evidence hardware validation |

Add small VDP1 bank-mode probe before the full demo: draw neighboring quads using one texture and distinct 64/128 banks at multiple alignments; inspect native command words and CRAM. Exercise zero and maximum indices, mask/profile boundaries, priority and color calc incompatibilities. Use sentinel colors adjacent to ranges to detect stray writes. Alternate palettes across many frames, capture before/after presentation and deliberately miss a frame. Compare reference-generated expected RGB555 values to actual indexed output. Check both emulators at matching native content resolution; normalize captures explicitly when Mednafen scales output. Do not require cross-emulator byte identity until sampling/rounding differences are understood. Prefer semantic pixel probes, same-emulator golden hashes and documented tolerances. Include actual hardware test checklist and report BIOS/region/configuration, emulator versions and toolchain.

Regression set includes lut4_gouraud, skybridge_3d, character/model demos, existing CRAM allocator/transaction and VDP1 command tests, projected/compiled scene cases, color calculation and high-res/tate refusal. Run existing repository test/build commands discovered from current CI. Per AGENTS.md execute build-example.sh, run-example.sh and harness/run-harness.sh on POSIX (PowerShell equivalents on Windows) with supported arguments discovered from scripts, not fabricated flags. Record exact commands, exit statuses and artifacts. CI should at least run deterministic host tests and available emulator smoke tests; missing BIOS/toolchain/hardware is a recorded blocker, not a passing result.

## 13. Performance and fair Jo Engine comparison

Pin both repositories, compiler versions/options, CPU clocks/region, resolution, geometry, texture sizes, bank sizes, light/view trajectories, shininess and color-space policy. Use same procedural source assets and equivalent occupied entry counts; compare default and matched quality separately. Jo Engine header reports approximately 1 ms for six polygons of 127 entries; this is an external documented estimate, not our independently measured baseline. Determine if it includes basis transforms, palette writes and scheduling; instrument boundaries rather than compare unrelated timers.

For 1/6/12 faces (and 24 candidates with explicit LOD) run 63 and 127 entries, static and animated lights, with/without specular and with/without ordinary scene load. Separate pure kernel, basis transform, cache/plan, worker overhead, CRAM upload, command emission, total CPU frame and displayed frame cadence. Report median, p95, p99, worst, warmup, sample count, actual display frames and missed deadlines; at least 600 measured frames per case when feasible, repeat runs. Distinguish emulator cycle counts from real wall time/hardware. Record peak WRAM/VRAM/CRAM and pattern reuse. Publish raw CSV/JSON and reproducible commands. Compare visual angular/color error, palette quantization quality and captures, not FPS alone.

Provisional targets, to confirm after baseline:
- Exact renderer correctness and no corruption are hard gates.
- Target 30 fps for the mixed demo and 60 fps for the small cube when hardware budget permits; report actual rates rather than asserting them.
- Aim for <=2 ms total bump preparation + transfer for six 127-entry faces on real NTSC hardware in the controlled scene; the eventual optimized path should match or improve the measured comparable Jo baseline if feasible. This is a target, not guaranteed.
- No redundant pattern uploads in steady state; no palette writes on unchanged exact cached inputs after warmup.
- Existing unrelated renderer paths must show identical command output and no material regression beyond measurement noise; investigate >3% median regression, do not hide it by changing workloads.
- No leaks, invalid bank reads, partial publication or deadline-induced corruption across at least 10,000 scripted frames in stress tests where harness permits.

## 14. Ordered implementation roadmap and merge gates

Each phase produces a small independently testable commit series. Do not merge incomplete advertised APIs or disable existing tests. Update this plan with evidence and actual paths as work proceeds.

| Phase | Work | Exit gate |
|---|---|---|
| P0 | Inventory HEAD, manuals, worker/frame/texture paths; baseline old tests and capture; define validated sprite profile and format spec | Written hardware contract, exact masks and baseline artifacts |
| P1 | Aligned CRAM allocator and transactions; raw modes 2/3; native probe | Host command/allocator tests, Ymir + Mednafen evidence; old formats unchanged |
| P2 | Converter, parser, pure lighting and basis math | Deterministic fixtures, malformed corpus, oracle and sanitizer tests |
| P3 | Shared pattern ownership, material/instance context, bounded frame staging and safe publication | No duplicate patterns, allocation failure rollback, lifetime and missed-frame tests |
| P4 | Scene binding, flat/bump demo, rigid transforms and opaque profile | Both emulators, mixed scenes, HUD and captures; public MVP docs |
| P5 | Exact palette cache/share, budget telemetry and stress fallback | Deterministic overload, no redundant uploads, no flicker/corruption |
| P6 | Approximate sharing/LOD with offline variants | Quality/performance sweep, hysteresis and deterministic degradation |
| P7 | Slave SH-2 and optional DMA optimization | Parity, measured benefit, bounded deadline and competing workload tests |
| P8 | Blender/glTF integration and optional extra bank mode | Orientation/UV fixtures and full regression; independent format negotiation |
| P9 | Hardware qualification and comparative report | Reproducible Jo A/B, real Saturn evidence or explicit pending status |

### First actionable patch checklist
1. Identify every native format switch and command compiler consumer, current palette allocator tests and publication boundaries.
2. Add test cases for expected mode-2/mode-3 CMDPMOD, aligned CMDCOLR and incompatible sprite profile; add aligned allocator tests before implementation.
3. Implement aligned reservations in existing transaction ledger and exact native bank encoding; keep high-level runtime disabled until validated.
4. Register bank-mode probe and run existing tests, build and both emulators. Save command/CRAM traces and screenshots.
5. Only after this gate, implement converter and reference kernel in parallel logical commits. No premature optimization or API proliferation.

## 15. Risks and decisions to resolve during P0

| Risk | Mitigation / decision |
|---|---|
| Sprite type cannot expose all desired color bits alongside priority/alpha | Explicit supported profile matrix, capacity based on actual masks; reject incompatible modes |
| Displayed framebuffer references newly overwritten CRAM | Frame-pair ownership, safe-window measurement, double allocations or retain frame; test missed deadlines |
| Palette starvation and fragmentation | Aligned existing allocator, exact sharing, explicit budget and stable fallback |
| Stale immutable command prefix | Per-bank binding or validated dynamic field; generation checks and pinning |
| Wrong tangent handedness/UV flips | Golden asymmetric normal map, canonical winding, transformed normal fixtures |
| Color quantization artifacts | Joint clustering, error report, offline variants, exact reference |
| Fixed-point overflow / degeneracy | Widened products, clamp, portable rounding, fuzz and oracle |
| Dual SH-2 bus stalls / coherency | Single-core baseline, disjoint staging, existing task contract, measured dispatch thresholds |
| Unsafe DMA or partial upload | Preflight, bounded safe-window batches, explicit dirty state and recovery |
| Hardware/emulator mismatch | Both emulators and real Saturn qualification; no fabricated signoff |
| Existing projects regress | Preserve old public constants, old paths and CI; opt-in feature and small commits |

## 16. Definition of done

MVP is complete only when a normal/height-map asset can be converted, loaded into a managed shared pattern, rendered in the normal scene with independently relit 64/128-color bank bindings, and safely presented as the camera/light moves; malformed data, unsupported profiles and exhausted resources are handled explicitly; flat/bump screenshots and CRAM/command evidence exist in Ymir and Mednafen; host tests and existing regression suite pass; APIs, limitations, ownership and performance are documented. Hardware qualification is a separate explicitly labeled milestone. Optimizations and import features are complete only when their own phase gates pass. Never mark performance superiority, hardware safety or multi-core speedup as achieved without comparable evidence.

Potential downstream consumers: Sonic X-Treme terrain and props, Tekken 3 stage surfaces, Skybridge and other 3D samples. Keep the library generic and opt-in; no game-specific branches or assets in the core.
