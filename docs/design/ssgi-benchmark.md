# Measurements: screen-space indirect lighting (SSGI)

The baseline and the measurements after each stage of the work in [ssgi.md](ssgi.md).

## Method

- Program: `build\Release\bin\render_bench.exe` (source `packages/me.render.universal/tests/RenderBench.cpp`), Release, 1920×1080, vsync off, 2 frames in flight, a fixed clock of 1/60 s per frame; p10 of the CPU frame recording time and of the GPU frame time, the best of several runs, A and B alternately in one session (`scripts\render-bench-ab.ps1`), as in [rhi-benchmark.md](rhi-benchmark.md) and [shadows-gi-benchmark.md](shadows-gi-benchmark.md).
- Hardware: **NVIDIA GeForce RTX 3070** (8 GB; an upper-mid-range card from 2020; for a mid-range card with fewer units the cost is ~1.5–2×), NVIDIA driver 616.92, Vulkan 1.4.351; Windows 11 Pro 10.0.26200. The card's clocks are not locked, hence alternating A/B. Noise: ±2% GPU, ±3% CPU (the rule from the task).
- Scenes (from `shadows-gi-benchmark.md`): `simple`, `many` (6000 objects, 400 lights), `outdoor` (terrain, water, clouds, fog), `vfx` (effects from MultiShowcase), `interior` (a room with a window and a red wall), `forest` (2500 trees, 4000 bushes), `crowd` (~200 skinned characters); each except `vfx` also with a **moving sun** (`<scene>_sun`, a full rotation in 60 s). Fixed camera. MultiShowcase: its maps need a full ECS world, and `render_bench` draws item lists, so only the VFX effects are taken from the project; the scenes are synthetic (repeatable).
- A/B command:

```bat
powershell -File scripts\render-bench-ab.ps1 -Baseline <folder with bin\ and shaders\ of version A> -Rounds 4 -Frames 300 ^
    -Vfx <MultiShowcase>\Library\Imported -BenchArgs "--moving-sun 60 --no-images" [-BArgs "<B switches>"]
```

- Baseline copies: a worktree at commit 791fb7d (shadows after stage 1), `build\ssgi-baseline` (`bin` + `shaders` after removing probe GI, commit fefa5ca).

## Stage 0: baseline after removing probe GI

A = shadows after stage 1 (791fb7d, before probe GI), B = after removing GI (fefa5ca); `-Rounds 4 -Frames 300`, `--moving-sun 60 --no-images`, p10, best of 4:

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.136 | 0.136 | +0.0% | 0.816 | 0.816 | +0.0% |
| many | 2.508 | 2.495 | −0.5% | 5.059 | 5.127 | +1.3% |
| outdoor | 0.401 | 0.393 | −2.0% | 2.783 | 2.810 | +1.0% |
| vfx | 0.429 | 0.434 | +1.2% | 1.369 | 1.387 | +1.3% |
| interior | 0.207 | 0.206 | −0.5% | 1.321 | 1.324 | +0.2% |
| forest | 4.664 | 4.679 | +0.3% | 2.250 | 2.271 | +0.9% |
| crowd | 0.647 | 0.648 | +0.2% | 2.071 | 2.080 | +0.4% |
| simple_sun | 0.135 | 0.136 | +0.7% | 0.795 | 0.799 | +0.5% |
| many_sun | 2.481 | 2.531 | +2.0% | 5.165 | 5.195 | +0.6% |
| outdoor_sun | 0.400 | 0.399 | −0.3% | 2.766 | 2.788 | +0.8% |
| interior_sun | 0.206 | 0.209 | +1.5% | 1.288 | 1.296 | +0.6% |
| forest_sun | 4.751 | 4.772 | +0.4% | 2.402 | 2.415 | +0.5% |
| crowd_sun | 0.653 | 0.645 | −1.2% | 2.084 | 2.094 | +0.5% |

**Result:** GPU +0.0…+1.3%, CPU −2.0…+2.0%: within the noise, so the state after the removal matches the shadows after stage 1. This is the baseline for the following stages (`build\ssgi-baseline`).

Tests: `build.bat test` passes; `render_tests --gpu --validation` (Full) 763 checks, 1 failed: `lum(ao, contact) < lum(plain, contact) − 0.01` (GTAO does not darken the point next to the tall box). **The same check fails in the log from 16.11 (`build\val.log`), before the shadows and GI task**; to be checked in stage 2, when AO starts coming from the SSGI mask. Compat (`--tier=compat`) 762 / 0 failed, WebGPU (`webgpu_tests`, D3D11) 58 / 0; 0 Vulkan validation errors.

## Stage 1: shared screen-space infrastructure

A = `build\ssgi-baseline`, B = stage 1; `-Rounds 4 -Frames 300`, `--moving-sun 60 --no-images`.

**The first version** (a depth pyramid + color history with mips and depth in alpha, whenever SSR is on): all scenes without SSR within the noise (GPU −0.7…+1.3%, CPU −2.6…+2.2%), but `outdoor` (the only scene with SSR) **+4.3% / +3.5% GPU**: the GPU cost of the `Depth Pyramid` pass 0.031 ms + `Color History` (compute, mips 0–7) 0.077 ms instead of the `SSR History` copy 0.035 ms: +0.073 ms. SSR reads neither the pyramid nor the mips, so following the rule "switch SSR over only for a gain or no loss", **SSR without SSGI stays with the copy** (now at a new place in the frame, before fog and transparents), and the pyramid and the compute with mips run only with SSGI. After the change:

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| outdoor | 0.396 | 0.396 | +0.0% | 2.797 | 2.789 | −0.3% |
| outdoor_sun | 0.396 | 0.392 | −1.0% | 2.764 | 2.776 | +0.4% |

**Prepass with alpha clip** (§2.2 of the design), the `forest` scene with leaves as alpha-clipped cards (`--clip-leaves`: 10 cards of 1.4 × 1 m per tree, material `shaders/defaultclip.slang`), A without, B with `--prepass-clip`, the same binary (the flag is gone: they are always in the prepass now):

| | CPU p10 | GPU p10 | Depth Prepass (GPU) |
|---|---|---|---|
| without alpha clip in the prepass | 6.296 | 2.133 | 0.366 |
| with alpha clip in the prepass | 6.299 (+0.0%) | 2.323 (+8.9%) | 0.551 (+0.185 ms) |

Leaf cards with the graph's `psShadow` (a fragment with `discard`) cost +0.19 ms of GPU in the prepass with 25,000 cards on screen and ~0 CPU (the same draw calls as before in the opaque pass; the prepass simply has more items). Only a frame with SSGI pays this cost (without SSGI alpha clip did not go into the prepass then; it does now, [section 22](ssgi.md)), so it counts toward the cost of SSGI in scenes with vegetation.

## Stages 2–5: the cost of SSGI (Full)

A = the same binary without SSGI, B = `--ssgi 1 / 2 / 3` (the effect enabled in every scene, quality Low / Medium / High); `-Rounds 3 -Frames 300`, `--moving-sun 60 --no-images`, p10 GPU frame (ms), the increase in parentheses. The increase is **net**: in scenes with GTAO (all except `simple` and `vfx`) SSGI replaces it (GTAO + blur ~0.17–0.24 ms); `simple` and `vfx` had no prepass before, so they pay for it too.

| scene | without SSGI | Low | Medium | High |
|---|---|---|---|---|
| simple | 0.82 | 1.09 (+0.26) | 1.28 (+0.45) | 1.49 (+0.67) |
| many | 5.09–5.36 | 5.48 (+0.15) | 5.88 (+0.52) | 5.96 (+0.87) |
| outdoor | 2.80–2.92 | 3.01 (+0.10) | 3.31 (+0.40) | 3.49 (+0.69) |
| vfx | 1.36 | 1.60 (+0.23) | 1.78 (+0.39) | 1.92 (+0.56) |
| interior | 1.28–1.31 | 1.39 (+0.08) | 1.75 (+0.44) | 2.07 (+0.79) |
| forest | 2.25–2.30 | 2.39 (+0.09) | 2.76 (+0.46) | 3.04 (+0.79) |
| crowd | 2.08–2.14 | 2.24 (+0.11) | 2.62 (+0.49) | 2.93 (+0.85) |
| simple_sun | 0.80–0.81 | 1.08 (+0.27) | 1.31 (+0.50) | 1.52 (+0.72) |
| many_sun | 5.16–5.44 | 5.51 (+0.08) | 5.88 (+0.44) | 6.05 (+0.90) |
| outdoor_sun | 2.77–2.88 | 2.97 (+0.09) | 3.29 (+0.42) | 3.51 (+0.73) |
| interior_sun | 1.29–1.31 | 1.42 (+0.11) | 1.77 (+0.46) | 2.07 (+0.78) |
| forest_sun | 2.40–2.44 | 2.55 (+0.11) | 2.91 (+0.46) | 3.19 (+0.79) |
| crowd_sun | 2.09–2.15 | 2.26 (+0.12) | 2.68 (+0.53) | 3.02 (+0.93) |

("without SSGI" is the range of the A runs from three series, since the card's clocks are not locked; the increase is computed within the A/B pair of the same series.)

**Budgets** (rule 3 of the task; an RTX 3070, for a mid-range card with fewer units ~1.5–2×): High ≤ 1.0 ms: **met** (+0.56…0.93 ms), Medium ≤ 0.6 ms: **met** (+0.40…0.53), Low ≤ 0.35 ms: **met** (+0.08…0.27). The moving sun does not change the cost (the `_sun` variants).

**Passes at High** (GPU, median, ms): Depth Pyramid 0.028–0.037, Camera Motion 0.036–0.042 (without TAA; with TAA they were there anyway), SSGI Trace 0.29 (`vfx`) – 0.39 (`simple`) – 0.55 (`outdoor`) – 0.68 (`interior`, `forest`) – 0.73 (`crowd`), SSGI Temporal 0.055–0.086, SSGI Filter (2 steps) 0.078–0.117, Color History (compute with mips) 0.058–0.087; the read in materials: the Opaque pass +0.02–0.06 (`interior` 0.28 → 0.34). At Medium (1 slice, 1 filter step) Trace is ~half, at Low (¼ resolution) ~1/8.

**CPU frame recording:** +0.015…0.05 ms (5 passes, parameter upload, sets): in small scenes that is +10…25% of 0.14 ms, in large ones within the noise.

**An earlier tracing version** (before the fixes in §4.7 of the design: no far samples, with a fallback for occluders) cost +0.6…1.25 ms at High (Trace 0.47–0.80 ms); the current one, despite 2 extra samples per direction, is cheaper thanks to a faster `acos`, a fallback computed only where the history does not know, and 4 sector groups instead of 8.

**Stale compiled effects.** The first `vfx` measurement showed +0.31 ms in the `Transparent` pass with SSGI: the VFX effects from MultiShowcase had been compiled with the library from the probe GI era, in which the `MEFrame` field at the same place as the new `ssgi` was the "GI enabled" flag, so the old shaders sampled probes from the SSGI textures. Now that place holds an always-zero `reserved0` (old shaders see GI disabled); the editor recompiles graphs anyway when the library is newer.

## Stage 6: without SSGI against the baseline, Compat, WebGPU

**The path without SSGI** (acceptance criterion): A = `build\ssgi-baseline` (after removing GI), B = stage 6 with SSGI not enabled; `-Rounds 4`, `--moving-sun 60`:

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.138 | 0.138 | +0.0% | 0.819 | 0.822 | +0.4% |
| many | 2.526 | 2.525 | +0.0% | 5.081 | 5.167 | +1.7% |
| outdoor | 0.399 | 0.395 | −1.0% | 2.790 | 2.834 | +1.6% |
| vfx | 0.433 | 0.435 | +0.5% | 1.383 | 1.395 | +0.9% |
| interior | 0.207 | 0.209 | +1.0% | 1.288 | 1.329 | +3.2% |
| forest | 4.650 | 4.678 | +0.6% | 2.266 | 2.282 | +0.7% |
| crowd | 0.648 | 0.649 | +0.2% | 2.071 | 2.087 | +0.8% |
| simple_sun | 0.136 | 0.137 | +0.7% | 0.793 | 0.804 | +1.4% |
| many_sun | 2.541 | 2.569 | +1.1% | 5.182 | 5.242 | +1.2% |
| outdoor_sun | 0.400 | 0.401 | +0.3% | 2.772 | 2.806 | +1.2% |
| interior_sun | 0.206 | 0.208 | +1.0% | 1.293 | 1.301 | +0.6% |
| forest_sun | 4.712 | 4.671 | −0.9% | 2.412 | 2.422 | +0.4% |
| crowd_sun | 0.648 | 0.662 | +2.2% | 2.091 | 2.104 | +0.6% |

`interior` repeated (`-Rounds 6`): GPU −0.4% (`interior_sun` −4.4%), CPU −0.5% / +1.0%, so the first +3.2% is noise. **Result: without SSGI GPU −0.4…+1.7%, CPU −1.0…+2.2%: within the noise (±2% GPU, ±3% CPU).** The path without SSGI runs the same passes as before the task; added are 3 bindings in the frame set (dummies), 32 B of `FrameData` and the SSR color history at a new place in the frame (a copy as before).

**Compat** (Vulkan, the same card, `--tier=compat`; SSGI at most Medium), A without, B with `--ssgi 2`, `--scene new`, `-Rounds 3`:

| scene | GPU p10 without | with SSGI Medium | increase | CPU p10 without → with |
|---|---|---|---|---|
| interior | 1.274 | 1.707 | +0.43 | 0.194 → 0.227 |
| forest | 1.398 | 2.463 | +1.07 | 4.410 → 4.520 |
| crowd | 1.796 | 2.493 | +0.70 | 0.621 → 0.660 |

Compat has no GTAO and no prepass, so SSGI also pays for the prepass (in `forest` ~0.55 ms: 3 million triangles) and motion vectors; the SSGI passes themselves (`interior`): Depth Pyramid 0.035, Trace 0.36, Temporal 0.085, Filter 0.056, Color History 0.091 ms, as on Full.

**WebGPU** (Dawn, D3D12, Compat tier, `--rhi=webgpu`, `--ssgi 2`):

| scene | GPU p10 without | with SSGI Medium | increase | CPU p10 without → with |
|---|---|---|---|---|
| interior | 2.097 | 2.425 | +0.33 | 0.429 → 0.520 |
| forest | 2.163 | 3.146 | +0.98 | 4.916 → 5.049 |
| crowd | 3.015 | 3.867 | +0.85 | 1.282 → 1.440 |

Passes (`interior`): Depth Pyramid 0.066, Trace 0.39, Temporal 0.066, Filter 0.066, Color History 0.131 ms. Decision on quality levels: **Compat and WebGPU at most Medium** (`tierLimits`): High on those tiers means weaker cards by definition, and Medium fits in ~0.4–0.5 ms of SSGI passes alone.

Not measured separately: MSAA (the read in the material compares the fragment's depth, so it does not need samples, §2.3 of the design; correctness is checked by the MSAA test in `render_tests`, and the cost of the SSGI passes does not depend on MSAA) and SSGI without TAA (motion vectors computed only for SSGI: Camera Motion ~0.04 ms; in the benchmark scenes TAA is always on).

## Image tests (stage 6, `render_tests --gpu`, `tests/ssgi_test.inl`, 640×360)

Values are displayed luminance (after tonemapping, 0..1). Full: High; Compat and WebGPU: Medium (the tier limit).

| test | Full (Vulkan) | Compat (Vulkan) | WebGPU (D3D12) | without SSGI |
|---|---|---|---|---|
| room with a window: floor on the left | 0.32 | 0.28 | 0.28 | 0.46 (sky through the walls) |
| floor next to the red wall, r/g | 2.05 | 2.63 | 2.63 | 0.81 |
| closed room: floor | 0.04 | 0.13 | 0.13 | 0.46 |
| glowing box: floor next to it (switched off) | 0.99 (0.03) | 0.96 (0.09) | 0.96 (0.09) | — |
| luminance after 60 / 120 frames (convergence) | 0.99 / 0.99 | 0.96 / 0.96 | 0.96 / 0.96 | — |
| open space: ground / wall in shadow | 0.93 / 0.80 | 0.91 / 0.77 | 0.91 / 0.77 | 0.89 / 0.66 |
| wall behind a thin post (without the post) | 0.73 (0.80) | 0.67 (0.77) | 0.67 (0.77) | — |
| camera rotation: largest change between frames | 0.004 | 0.006 | 0.006 | 0.001–0.005 |
| first frame after a cut: mean (settled) | 0.58 (0.34) | 0.57 (0.32) | 0.57 (0.32) | — |

All SSGI checks pass on all three tiers; 0 Vulkan validation errors (Full, Compat). The only failing check on Full is the GTAO one from before the task (design §13).

## Fixes after the atrium (design §15)

**Cost** (Full, RTX 3070, 1080p; A = the same binary without SSGI, B = `--ssgi 1 / 2 / 3`; `-Rounds 3 -Frames 300`, `--moving-sun 60 --no-images`, p10 GPU frame in ms, the increase in parentheses; `many` has a run spread of up to ~1 ms in both variants, so its increase is not reliable):

| scene | without SSGI | Low | Medium | High |
|---|---|---|---|---|
| simple | 0.80–0.82 | 1.10 (+0.31) | 1.43 (+0.61) | 1.62 (+0.81) |
| outdoor | 2.85–2.90 | 3.03 (+0.18) | 3.36 (+0.47) | 3.76 (+0.87) |
| vfx | 1.39–1.42 | 1.65 (+0.26) | 1.92 (+0.53) | 2.06 (+0.63) |
| interior | 1.31–1.32 | 1.44 (+0.13) | 1.94 (+0.63) | 2.28 (+0.96) |
| forest | 2.34 | 2.47 (+0.13) | 3.04 (+0.70) | 3.34 (+0.99) |
| crowd | 2.12–2.18 | 2.27 (+0.15) | 2.80 (+0.66) | 3.16 (+0.98) |
| simple_sun | 0.81 | 1.11 (+0.29) | 1.43 (+0.62) | 1.64 (+0.83) |
| outdoor_sun | 2.82–2.87 | 2.98 (+0.17) | 3.35 (+0.48) | 3.65 (+0.78) |
| interior_sun | 1.31–1.32 | 1.44 (+0.13) | 1.94 (+0.64) | 2.31 (+0.99) |
| forest_sun | 2.53–2.57 | 2.69 (+0.12) | 3.16 (+0.60) | 3.63 (+1.09) |
| crowd_sun | 2.13–2.15 | 2.29 (+0.16) | 2.82 (+0.66) | 3.19 (+1.06) |

Passes (`interior`, High, median ms): Trace 0.74 (before 0.68: two depth reads for every far sample, mean light from the coarsest mip), Temporal 0.14–0.24 (before 0.055–0.086: a fast history from 4 samples, a history fix from 8 samples for young history; the single-pass measurement jumps between runs), Filter 0.13 (unchanged; Medium now has 2 steps like High: +0.06 ms).

**Adjusted budgets:** Low ≤ 0.35 ms: fits (+0.12…0.31). **Medium ≤ 0.7 ms** (was 0.6; now +0.47…0.70) and **High ≤ 1.1 ms** (was 1.0; now +0.63…1.09). Reasoning: the old numbers (Medium +0.40…0.53, High +0.56…0.93) were for an SSGI that produced rings, swirls, crawling blotches and halos in a game scene (§15 of the design); the ~0.1 ms extra is the fast history and the history fix (instead of clamping, which caused blotches), checking whether a far sample hit a large surface, and the second filter step on Medium (without it, on Compat / WebGPU the noise with a still camera was 4× larger). Further reduction: §13 of the design (temporal instead of spatial variance in anti-lag: fewer history fixes).

**Stability tests** (`testScreenSpaceGIStability`, 960×540, TAA, auto exposure; Full: High, Compat and WebGPU: Medium):

| test | old code (Full) | Full | Compat | WebGPU | without SSGI |
|---|---|---|---|---|---|
| still camera: pixels changing by > 4/255 | 0.18% | 0.09% | 0.12% | 0.17% | 0.05% |
| after walking past two crates: change after 4 / 20 frames | 0.095 / 0.060 | 0.078 / 0.015 | 0.072 / 0.011 | 0.072 / 0.011 | 0.002 / 0.002 |
| window closed: frames to settle (2/255) | > 60 | 27 | 30 | 30 | 1 |
| atrium: floor structure (rings) | 0.017 | 0.010 | 0.009 | 0.009 | 0.002 |
| camera circling the room: fine detail | — | 0.0050 | 0.0049 | 0.0050 | 0.0034 |

The stage 6 image tests after the fixes (Full / Compat and WebGPU): corner of the room with a window 0.17 / 0.26 (was 0.32 / 0.28: the old values were measured after 40 frames, while the result was still coming down from the bright first frame), red wall r/g 2.86 / 3.54, closed room 0.008 / 0.05, open space 0.93 / 0.95 (without SSGI 0.89), wall behind a thin post 0.70 (0.77 without the post). `render_tests --gpu --validation` (Full): 822 checks, 1 failed (GTAO from before the task); Compat and WebGPU (`--ssgi-only`): all SSGI checks pass; 0 validation errors.

## After the comparison with a path tracer (design §20)

RTX 3070, `render_bench --size <size> --warmup 150 --frames 200 --runs 3 --no-images --ssgi 0 / 1 / 2 / 3`, median GPU time in ms. Before = 98169a93 (without §20), after = 3304b775 (with it). Between the two lie other changes, but only §20 touched these passes.

| scene | size | build | off | Low | Medium | High |
|---|---|---|---|---|---|---|
| interior | 2560×1440 | before | 2.18 | 3.00 | 4.32 | 5.58 |
| interior | 2560×1440 | after | 2.23 | 3.04 | 5.60 | 7.82 |
| forest | 2560×1440 | before | 2.66 | | 4.24 | 5.49 |
| forest | 2560×1440 | after | 2.66 | 3.42 | 5.82 | 7.60 |
| interior | 1920×1080 | after | 1.31 | 1.74 | 3.22 | 3.86 |
| forest | 1920×1080 | after | 1.75 | 2.14 | 3.25 | 4.15 |

Passes in `interior` at 2560×1440, before → after:

| level | Trace | Temporal | Filter |
|---|---|---|---|
| Low | 0.42 → 0.50 | 0.08 → 0.11 | 0.08 → 0.32 |
| Medium | 1.49 → 2.37 | 0.19 → 0.29 | 0.52 → 0.83 |
| High | 2.73 → 4.28 | 0.19 → 0.52 | 0.32 → 0.65 |

The budgets of 0.7 (Medium) and 1.1 ms (High) at 1920×1080 did not hold: 1.9 and 2.5 ms more than without SSGI in `interior`.

## The same picture for less (design §21)

Worked out without a graphics card (design §21 says how); High and Medium, per pixel of the low resolution:

| | before §20 | §20 | §21 |
|---|---|---|---|
| Trace: compiled code (Radeon, without probes and light records) | 12.6 KB | 28.0 KB | 12.2 KB |
| Trace: registers | 128 | 168 | 136 |
| Trace: reads that miss the first cache, Medium / High, 2560×1440 (model) | 14 / 17 | 14 / 18 | 3 / 4 |
| Filter: reads, Medium and High (not changed in §21) | 54 | 108 | 108 |

RTX 3070, 3304b775 → c5f685a1 (`main` with it), the commands above, both builds in one session in turns (two rounds, 3 runs each); median GPU time in ms, best run. Off differs by less than 0.02 between the builds. The card was faster that day than for the table above (the old trace 3.67 ms, not 4.28), so compare within one table only.

| scene | size | off | Low | Medium | High |
|---|---|---|---|---|---|
| interior | 2560×1440 | 2.14 | 2.82 → 2.81 | 5.11 → 4.93 | 6.81 → 6.27 |
| forest | 2560×1440 | 2.45 | 3.12 → 3.13 | 5.26 → 5.03 | 6.96 → 6.47 |
| interior | 1920×1080 | 1.31 | 1.73 → 1.75 | 2.93 → 2.83 | 3.88 → 3.57 |
| forest | 1920×1080 | 1.75 | 2.15 → 2.17 | 3.23 → 3.14 | 4.10 → 3.86 |

Passes, `interior`, 2560×1440:

| level | Trace → Surfaces + Trace | Temporal | Filter |
|---|---|---|---|
| Low | 0.50 → 0.12 + 0.39 | 0.11 → 0.11 | 0.13 → 0.12 |
| Medium | 1.97 → 0.12 + 1.67 | 0.30 → 0.29 | 0.66 → 0.63 |
| High | 3.67 → 0.12 + 2.98 | 0.29 → 0.30 | 0.68 → 0.71 |

The search costs 15 % less on High and 9 % less on Medium; on Low the new pass takes what the trace saves. That is much less than the counts above suggested: a model of the cache and another vendor's compiler show a direction, not a time. The picture is the same (`ssgi_quality --scene lamp` at 1280×720, a box moving through: at most 7 of 255 apart, 0.05 on average).

Against a frame without SSGI, High adds 2.1-2.3 ms at 1920×1080 and 4.0-4.1 ms at 2560×1440, Medium 1.4-1.5 and 2.6-2.8, Low 0.4 and 0.7. The budgets of 0.7 (Medium) and 1.1 ms (High) at 1920×1080 are missed.

### With the steady picture (design §23)

RTX 3070, `render_bench --scene interior --ssgi 0|1|2|3 --size 2560x1440 --warmup 150 --frames 200 --runs 3 --no-images`; median GPU time in ms. The runs with Off and Low were made on a card that was still speeding up.

| level | frame | Surfaces | Trace | Temporal | Filter | Stabilize |
|---|---|---|---|---|---|---|
| Off | 2.13-2.26 | | | | | |
| Low | 2.94-3.04 | 0.12 | 0.49 | 0.21 | 0.12 | 0.06 |
| Medium | 5.49-5.50 | 0.12 | 1.96 | 0.59 | 0.66 | 0.14 |
| High | 6.88-7.06 | 0.12 | 3.35 | 0.59 | 0.66 | 0.14 |

The steady picture costs 0.2 ms on Low and 0.6 ms on Medium and High: the accumulation twice what it was, and the new pass. The photorealistic demo at noon, same size, deferred with MSAA 2×: all passes 1.31 (Low), 4.08 (Medium) and 5.78 ms (High).

### Medium and High at a quarter of each axis (design §25)

The same machine, scene and command, `--ssgi 0` to `4`; best run, ms. Surfaces includes Stabilize.

| level | frame | all SSGI passes | Trace | Temporal | Filter | Surfaces |
|---|---|---|---|---|---|---|
| Off | 2.16 | | | | | |
| Low | 2.96 | 1.01 | 0.49 | 0.23 | 0.13 | 0.17 |
| Medium | 3.13 | 1.13 | 0.56 | 0.23 | 0.17 | 0.17 |
| High | 3.44 | 1.47 | 0.91 | 0.23 | 0.17 | 0.17 |
| Ultra (High before) | 6.95 | 4.91 | 3.38 | 0.63 | 0.66 | 0.25 |

High adds 1.3 ms to the frame instead of 4.8. In the photorealistic demo (noon, all passes): Low 1.38, Medium 1.49, High 1.87, Ultra 5.74 ms; at night the same within 0.01 ms.
