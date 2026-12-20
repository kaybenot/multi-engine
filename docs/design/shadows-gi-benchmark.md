# Measurements: sun shadows (and the withdrawn probe GI)

The baseline and the measurements after each stage of the work in [shadows-gi.md](shadows-gi.md).

## Method

- Program: `build\Release\bin\render_bench.exe` (source `packages/me.render.universal/tests/RenderBench.cpp`), Release, 1920×1080, vsync off, 2 frames in flight, a fixed clock of 1/60 s per frame. Method (p10, best run, alternating A/B) as in [rhi-benchmark.md](rhi-benchmark.md).
- Hardware: **NVIDIA GeForce RTX 3070** (8 GB, an upper-mid-range card from 2020), NVIDIA driver 616.92, Vulkan 1.3; Windows 11 Pro 10.0.26200. The card's clocks are not locked (see the open issues in `rhi.md`), so comparisons are made alternately A/B in one session.
- Scenes:
  - `simple`, `many`, `outdoor`, `vfx`: as in `rhi-benchmark.md` (a simple scene; 6000 objects + 400 lights; terrain + water + clouds + fog; VFX effects from MultiShowcase),
  - **`interior`** (new): a 10 × 8 × 3.5 m room with a window, a red wall, furniture and a lamp with a shadow; the sun shines in through the window, terrain up to ~150 m is visible through it; the camera is inside,
  - **`forest`** (new): 2500 trees (a trunk, 3 crown spheres, 6 thin 2 cm leaf "cards"), 4000 bushes; the camera at eye height; ~29,000 instances, 3.2 million triangles,
  - **`crowd`** (new): ~200 skinned characters (a capsule with 3 bones, walking in circles, swaying) in a square between 40 buildings, 12 lamps with shadows (4 spot, 8 point),
  - a **`<scene>_sun`** variant of each (except `vfx`): a **moving sun**, a full rotation in 60 s (azimuth 360°, elevation 15–65°, `--moving-sun 60`).
- MultiShowcase: the project's maps need a full ECS world and editor assets, and `render_bench` draws item lists without ECS; from MultiShowcase only the VFX effects are taken (as before), and the "interior / forest / crowd" scenes are synthetic, so they are repeatable and independent of the project.
- Baseline copy: `build\sgi-baseline\bin` + `shaders` (commit 56ce550 + the new benchmark scenes).
- Commands:

```bat
render_bench.exe --runs 5 --frames 400 --vfx <MultiShowcase>\Library\Imported --moving-sun 60 --out <folder>
render_bench.exe --runs 3 --frames 300 --cascades N --no-images          :: cost of cascades
render_bench.exe --runs 3 --frames 300 --tier=compat --moving-sun 60     :: Compat on the same card
render_bench.exe --runs 3 --frames 300 --rhi=webgpu --scene new          :: WebGPU (Dawn, D3D12)
powershell -File scripts\render-bench-ab.ps1 -Baseline build\sgi-baseline -Rounds 6 -BenchArgs "--moving-sun 60"
```

New `render_bench` switches: `--scene base|new|all|<name>`, `--moving-sun [s]`, `--cascades N`, `--no-fit`, `--staggered`, `--contact`, `--sun-step <°>`, `--crowd-static`, `--no-shadow-cache`. The second output table (`(shadows)`) is per-frame averages: cascades drawn / kept from earlier frames, atlas tiles drawn / from the cache, shadow draw calls and triangles.

## Baseline (stage 0)

### Full (Vulkan 1.3)

`--runs 5 --frames 400 --moving-sun 60`, best run (median) and p10 (ms):

| scene | CPU | GPU | CPU p10 | GPU p10 | passes | draw calls | instances | triangles |
|---|---|---|---|---|---|---|---|---|
| simple | 0.161 | 0.786 | 0.142 | 0.762 | 28 | 1 | 5 | 60 |
| many | 3.245 | 6.917 | 2.889 | 5.918 | 31 | 49 | 6001 | 8 687 584 |
| outdoor | 0.441 | 2.848 | 0.400 | 2.829 | 45 | 5 | 300 | 62 992 |
| vfx | 0.470 | 1.388 | 0.435 | 1.372 | 32 | 16 | 12 | 144 |
| interior | 0.230 | 1.349 | 0.205 | 1.329 | 31 | 1 | 78 | 936 |
| forest | 6.377 | 3.670 | 5.960 | 3.473 | 31 | 2 | 28 981 | 3 152 308 |
| crowd | 0.748 | 2.218 | 0.702 | 2.197 | 33 | 201 | 241 | 480 492 |
| simple_sun | 0.160 | 0.796 | 0.140 | 0.777 | 28 | 1 | 5 | 60 |
| many_sun | 3.159 | 7.014 | 2.885 | 5.971 | 31 | 49 | 6001 | 8 687 584 |
| outdoor_sun | 0.430 | 2.822 | 0.400 | 2.800 | 45 | 5 | 300 | 62 992 |
| interior_sun | 0.253 | 1.438 | 0.223 | 1.326 | 31 | 1 | 78 | 936 |
| forest_sun | 6.508 | 3.809 | 6.238 | 3.678 | 31 | 2 | 28 981 | 3 152 308 |
| crowd_sun | 0.826 | 2.472 | 0.744 | 2.238 | 33 | 201 | 241 | 480 492 |

Shadows (per-frame average):

| scene | cascades | atlas tiles drawn | tiles from cache | shadow draw calls | shadow triangles |
|---|---|---|---|---|---|
| simple | 4 | 0 | 0 | 4 | 216 |
| many | 4 | 0 | 58 | 148 | 13 022 766 |
| outdoor | 4 | 0 | 0 | 12 | 179 064 |
| interior | 4 | 0 | 6 | 4 | 3 084 |
| forest | 4 | 0 | 0 | 8 | 4 024 912 |
| crowd | 4 | **44** | 8 | 1224 | 2 825 136 |

The moving-sun variants have the same numbers (± a few % of triangles: different casters in the cascades). **The moving sun does not change the cost** (shadows are drawn every frame anyway), but `crowd` shows that a character within a lamp's range invalidates its tiles: 44 of 52 tiles every frame.

GPU time of the passes related to shadows and screen-space effects (median, best run, ms):

| scene | Shadows | Depth Prepass | GTAO + blur | Opaque | Skinning |
|---|---|---|---|---|---|
| simple | 0.044 | — | — | 0.138 | — |
| many | 2.915 | 1.113 | 0.184 | 1.897 | — |
| outdoor | 0.147 | 0.042 | 0.170 | 0.807 | — |
| interior | 0.133 | 0.068 | 0.251 | 0.280 | — |
| forest | 1.475 | 0.549 | 0.217 | 0.616 | — |
| crowd | 0.607 | 0.118 | 0.207 | 0.554 | 0.044 |

### Cost of cascades (Full)

`--cascades N --runs 3 --frames 300`; GPU time of the "Shadows" pass (with an atlas that in these scenes is cached or empty, except `crowd`) and the frame's CPU p10 (ms):

| scene | GPU 1 casc. | 2 | 3 | 4 | CPU p10 1 casc. | 2 | 3 | 4 |
|---|---|---|---|---|---|---|---|---|
| many | 1.839 | 2.008 | 2.673 | 3.052 | 2.633 | 2.741 | 2.905 | 2.762 |
| outdoor | 0.061 | 0.100 | 0.135 | 0.156 | 0.396 | 0.405 | 0.431 | 0.426 |
| interior | 0.016 | 0.067 | 0.071 | 0.140 | 0.214 | 0.217 | 0.217 | 0.214 |
| forest | 0.927 | 1.082 | 1.214 | 1.511 | 4.799 | 5.980 | 5.465 | 5.595 |
| crowd | 0.349 | 0.459 | 0.569 | 0.637 | 0.656 | 0.688 | 0.703 | 0.732 |

- Cascade 0 is the most expensive (close to the camera, the most casters per texel): `many` 1.84 ms of 3.05; each further cascade +0.1…0.7 ms GPU.
- CPU per cascade (sphere culling + recording): in `forest` (29,000 instances) ~0.2–0.3 ms per cascade (run noise ±0.5 ms), in the other scenes within the noise.
- Conclusion for cascade scheduling: with 4 cascades, every frame draws cascade 0 + one of the three farther ones, i.e. on average ~1/3 of the cost of cascades 1–3 (in `many` ~0.8 ms less GPU, in `forest` ~0.4 ms).

### Local light atlas with moving characters (`crowd`)

Without depth fitting, `--runs 3 --frames 300`:

| variant | Shadows GPU | CPU p10 | tiles drawn / from cache | shadow draw calls |
|---|---|---|---|---|
| characters cast shadows (default) | 0.605 | 0.679 | 44 / 8 | 1225 |
| characters without shadows (`--crowd-static`) | 0.133 | 0.439 | 0 / 52 | 4 |
| characters without shadows, no cache (`--crowd-static --no-shadow-cache`) | 0.237 | 0.474 | 52 / 0 | 56 |

Static casters in all 52 tiles (ground, buildings) cost 0.104 ms GPU and 0.035 ms CPU per frame; the characters 0.47 ms GPU and 0.24 ms CPU. Splitting a tile into a static and a dynamic part (§3.4 of the design) would save at most ~0.09 ms GPU / 0.03 ms CPU, while adding a depth copy per tile (a full-screen triangle, costing about as much as it saves) and a second atlas (+64 MB). **Decision: no splitting** (recorded in the open issues of `shadows-gi.md` together with what would make it pay off).

### Compat (Vulkan, the same card, `--tier=compat`)

`--runs 3 --frames 300 --moving-sun 60` (at most 2 cascades, no GTAO / SSR / prepass):

| scene | CPU | GPU | CPU p10 | GPU p10 | shadow triangles |
|---|---|---|---|---|---|
| simple | 0.141 | 0.773 | 0.132 | 0.748 | 120 |
| many | 2.785 | 4.820 | 2.519 | 4.669 | 9 352 782 |
| outdoor | 0.391 | 2.152 | 0.368 | 2.122 | 131 900 |
| interior | 0.215 | 1.258 | 0.189 | 1.237 | 1 776 |
| forest | 5.278 | 2.359 | 4.997 | 2.342 | 3 180 660 |
| crowd | 0.710 | 1.836 | 0.656 | 1.818 | 2 267 892 |
| simple_sun | 0.143 | 0.775 | 0.131 | 0.748 | 120 |
| many_sun | 2.607 | 4.772 | 2.468 | 4.513 | 9 376 149 |
| outdoor_sun | 0.398 | 2.085 | 0.370 | 2.069 | 142 687 |
| interior_sun | 0.204 | 1.246 | 0.190 | 1.224 | 1 689 |
| forest_sun | 5.209 | 2.500 | 4.935 | 2.440 | 3 454 542 |
| crowd_sun | 0.692 | 1.852 | 0.648 | 1.832 | 2 260 998 |

### WebGPU (Dawn, D3D12, the same card)

`--runs 3 --frames 300 --rhi=webgpu --scene new`:

| scene | CPU | GPU | CPU p10 | GPU p10 |
|---|---|---|---|---|
| interior | 0.449 | 1.901 | 0.408 | 1.835 |
| forest | 5.941 | 2.753 | 5.634 | 2.359 |
| crowd | 1.402 | 3.080 | 1.336 | 2.818 |

A note on measuring with validation: with `--validation` the `crowd` scene costs ~10 ms of CPU (the validation layer at ~1500 draw calls), so measure only without validation.

## Stage 1: sharper sun shadows

A = baseline (`build\sgi-baseline`), B = stage 1; `scripts\render-bench-ab.ps1 -Rounds 4 -Frames 300 -BenchArgs "--moving-sun 60 --no-images" -BArgs "<B switches>"`, p10, best of 4 runs, A and B alternately in one session.

### Without the new features (`--no-fit`; every-frame schedule, no contact shadows)

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.136 | 0.141 | +3.7% | 0.772 | 0.792 | +2.6% |
| many | 2.867 | 2.978 | +3.9% | 5.926 | 5.998 | +1.2% |
| outdoor | 0.408 | 0.416 | +2.0% | 2.799 | 2.850 | +1.8% |
| vfx | 0.443 | 0.445 | +0.5% | 1.367 | 1.387 | +1.5% |
| interior | 0.210 | 0.211 | +0.5% | 1.319 | 1.336 | +1.3% |
| forest | 5.562 | 5.571 | +0.2% | 3.470 | 3.503 | +1.0% |
| crowd | 0.694 | 0.709 | +2.2% | 2.185 | 2.213 | +1.3% |
| simple_sun | 0.138 | 0.141 | +2.2% | 0.766 | 0.777 | +1.4% |
| many_sun | 2.828 | 2.827 | +0.0% | 5.960 | 5.940 | -0.3% |
| outdoor_sun | 0.405 | 0.409 | +1.0% | 2.772 | 2.848 | +2.7% |
| interior_sun | 0.214 | 0.213 | -0.5% | 1.307 | 1.314 | +0.5% |
| forest_sun | 5.577 | 5.628 | +0.9% | 3.696 | 3.660 | -1.0% |
| crowd_sun | 0.701 | 0.697 | -0.6% | 2.184 | 2.203 | +0.9% |

### Stage 1 defaults: depth fitting + staggered cascades (`--staggered`)

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.138 | 0.148 | +7.2% | 0.775 | 0.794 | +2.5% |
| many | 2.816 | 2.789 | -1.0% | 6.191 | 5.386 | -13.0% |
| outdoor | 0.410 | 0.406 | -1.0% | 2.913 | 2.913 | +0.0% |
| vfx | 0.438 | 0.453 | +3.4% | 1.399 | 1.414 | +1.1% |
| interior | 0.204 | 0.219 | +7.4% | 1.358 | 1.313 | -3.3% |
| forest | 5.591 | 4.984 | -10.9% | 3.514 | 2.292 | -34.8% |
| crowd | 0.687 | 0.690 | +0.4% | 2.260 | 2.144 | -5.1% |
| simple_sun | 0.136 | 0.145 | +6.6% | 0.773 | 0.803 | +3.9% |
| many_sun | 2.860 | 2.689 | -6.0% | 6.112 | 5.434 | -11.1% |
| outdoor_sun | 0.409 | 0.404 | -1.2% | 2.865 | 2.868 | +0.1% |
| interior_sun | 0.214 | 0.211 | -1.4% | 1.341 | 1.321 | -1.5% |
| forest_sun | 5.690 | 4.944 | -13.1% | 3.710 | 2.450 | -34.0% |
| crowd_sun | 0.702 | 0.659 | -6.1% | 2.239 | 2.134 | -4.7% |

### Contact shadows (`--no-fit --contact`, 12 steps, full resolution)

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.136 | 0.146 | +7.4% | 0.807 | 0.981 | +21.6% |
| many | 2.853 | 2.772 | -2.8% | 6.242 | 6.342 | +1.6% |
| outdoor | 0.412 | 0.413 | +0.2% | 2.911 | 2.995 | +2.9% |
| vfx | 0.438 | 0.444 | +1.4% | 1.416 | 1.564 | +10.5% |
| interior | 0.209 | 0.211 | +1.0% | 1.373 | 1.515 | +10.3% |
| forest | 5.661 | 5.661 | +0.0% | 3.541 | 3.693 | +4.3% |
| crowd | 0.698 | 0.696 | -0.3% | 2.250 | 2.399 | +6.6% |
| simple_sun | 0.137 | 0.143 | +4.4% | 0.774 | 0.974 | +25.8% |
| many_sun | 2.720 | 2.755 | +1.3% | 6.207 | 6.315 | +1.7% |
| outdoor_sun | 0.407 | 0.409 | +0.5% | 2.878 | 2.929 | +1.8% |
| interior_sun | 0.209 | 0.214 | +2.4% | 1.351 | 1.476 | +9.3% |
| forest_sun | 5.646 | 5.529 | -2.1% | 3.717 | 3.844 | +3.4% |
| crowd_sun | 0.702 | 0.702 | +0.0% | 2.243 | 2.402 | +7.1% |

Note: the "without the new features" runs were measured before the default of `cascadeUpdate` changed to *Staggered* (it was *Every frame* then), which is exactly the path without the new features.

Conclusions:

- **Without the new features**: GPU −1.0…+2.7%, CPU −0.6…+3.9%. Two results just above the threshold (simple GPU +2.6%, outdoor_sun +2.7%; simple / many CPU +3.7 / +3.9%), while the `_sun` variants of the same scenes are within limits (−0.3…+1.4% GPU, 0.0…+2.2% CPU): within the spread of the A runs (e.g. many: CPU A 2.79–3.17 ms). The path without the new features runs the same passes; the shader gained a check whether the point fits in the cascade map (a few instructions) and binding 20.
- **Depth fitting alone** (without the schedule, an intermediate measurement): sharper but **more expensive**: `many` +41% GPU (25 million instead of 13 million shadow triangles), because cascades that used to cover empty space in front of the camera start covering dense geometry where the pixels are. That is why fitting is on by default **together** with staggered cascades.
- **Fitting + staggered cascades (default)**: GPU `forest` −35%, `many` −11…−13%, `crowd` −5%, `interior` −1.5…−3%, `outdoor` ±0; in the simplest scene +2.5…+3.9% (the depth range pass: ~0.026 ms). CPU: `forest` −11…−13% (less culling per frame), small scenes +7% (+10 µs: three extra graph passes and the dynamic-programming split).
- **Contact shadows**: +0.10…0.20 ms GPU (`simple` +0.17 ms together with the prepass this scene did not have before), within the 0.3 ms budget. Full resolution stays (half resolution is not needed at this cost).
- Moving sun: the same costs as a static one (the `_sun` variants).

## Stage 2: probe GI, history (code removed)

> **Withdrawn.** Probe GI was removed (see `shadows-gi.md` §4 and §9); the results below remain as a record of what it cost. The `--gi` switch no longer exists. Indirect lighting and its measurements: [ssgi.md](ssgi.md), [ssgi-benchmark.md](ssgi-benchmark.md).

### GI disabled (the path without the new features: `--no-fit --every-frame`), A/B against the baseline

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.127 | 0.133 | +4.7% | 0.774 | 0.785 | +1.4% |
| many | 2.681 | 2.772 | +3.4% | 5.931 | 5.994 | +1.1% |
| outdoor | 0.393 | 0.413 | +5.1% | 2.819 | 2.879 | +2.1% |
| vfx | 0.429 | 0.458 | +6.8% | 1.383 | 1.383 | +0.0% |
| interior | 0.201 | 0.211 | +5.0% | 1.326 | 1.347 | +1.6% |
| forest | 5.308 | 5.352 | +0.8% | 3.479 | 3.149 | -9.5% |
| crowd | 0.673 | 0.708 | +5.2% | 2.191 | 2.226 | +1.6% |
| simple_sun | 0.134 | 0.132 | -1.5% | 0.772 | 0.787 | +1.9% |
| many_sun | 2.614 | 2.715 | +3.9% | 5.883 | 6.050 | +2.8% |
| outdoor_sun | 0.393 | 0.400 | +1.8% | 2.790 | 2.810 | +0.7% |
| interior_sun | 0.204 | 0.203 | -0.5% | 1.315 | 1.323 | +0.6% |
| forest_sun | 5.409 | 5.367 | -0.8% | 3.663 | 3.336 | -8.9% |
| crowd_sun | 0.701 | 0.682 | -2.7% | 2.194 | 2.213 | +0.9% |

GPU −9.5…+2.8% (faster in `forest` because the cascades in this A run had higher clocks: A's p10 across runs 3.48–3.66), CPU up to +5–7% in small scenes (+10–30 µs: bindings 20–23 in the frame set, a larger `FrameData`); after stage 2, disabled GI adds no passes (a `record` call with empty inputs).

### GI enabled, high quality (after the fixes from the user test), `--gi`, p10, best of 2 runs (ms)

| scene | CPU p10 without GI | GPU p10 without GI | CPU p10 with GI | GPU p10 with GI | GPU cost |
|---|---|---|---|---|---|
| simple | 0.151 | 0.801 | 0.202 | 1.597 | +0.80 |
| many | 2.860 | 5.332 | 3.085 | 6.475 | +1.14 |
| outdoor | 0.432 | 2.964 | 0.476 | 3.470 | +0.51 |
| interior | 0.243 | 1.304 | 0.274 | 2.283 | +0.98 |
| forest | 4.968 | 2.110 | 5.324 | 3.281 | +1.17 |
| crowd | 0.713 | 2.138 | 0.754 | 3.284 | +1.15 |

GI passes (median, ms): voxelization 0.13 (`many`) – 0.35 (`forest`) – 0.31 (`interior`; floors and walls are large triangles), distances 3 × 0.01, probe state 0.01, tracing 0.12–0.24, history 0.04, blending 0.11; the rest is probe sampling in materials (opaque pass +0.3…0.8 ms). All scenes within the 1.5 ms budget. CPU: +0.03…0.36 ms (the level's instance list and its upload; `forest`: 29 thousand items).

Before the fixes from the user test (a 16 × 8 × 16 grid, ×2 spacing, voxelizing all triangles) voxelization cost up to 2.6 ms (`many`: dense spheres on the coarse levels), and the first shader version (one thread per triangle) ~3 ms in scenes with large triangles; hence groups that share the work of triangles, and boxes from bounds.

Image and motion test (`render_tests --gpu`): Full / Compat / WebGPU: corner of the room with a window 0.26 / 0.25 / 0.25 (without GI 0.99), floor next to the red wall r/g 1.20 / 0.98 / 0.98 (without GI 0.82), closed room 0.008 / 0.02 / 0.02, the largest luminance jump when walking 3 m 0.014 / 0.021 / 0.021 (without GI 0.0015). Compat and WebGPU: low quality (spacing 1.5 / 4.5 m) gives weaker color bleeding.
