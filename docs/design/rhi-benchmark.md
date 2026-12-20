# Renderer measurements (RHI)

The baseline and the measurements after each stage of the RHI work ([rhi.md](rhi.md)).

## Method

- Program: `build\Release\bin\render_bench.exe` (source `packages/me.render.universal/tests/RenderBench.cpp`), Release, 1920×1080, vsync off, real frames (2 frames in flight).
- Scenes (fixed camera, a fixed clock of 1/60 s per frame):
  - **simple**: ground and 4 solids, sun with shadows, physical sky, auto exposure, ACES, bloom, TAA,
  - **many**: 6000 objects of 49 meshes (49 draw calls with instancing), 400 point and spot lights (24 with shadows), GTAO,
  - **outdoor**: 1025² terrain (1 km), ocean, volumetric clouds (quality 2), volumetric fog, GTAO, SSR, 300 objects,
  - **vfx**: 11 compiled effects of the MultiShowcase project (`Library/Imported/*.vfxc`) on the ground, at dusk.
- CPU: the time of `SceneRenderer::render()` (building the graph + recording all passes), the median of the measured frames.
- GPU: timestamps of the graph's passes; "GPU frame" is the median of the sum of the frame's passes.
- Next to the medians: the **10th percentile** (p10) of the run's CPU and GPU frame times. It is the cost of a frame when nothing interferes (other programs, lower card clocks); between runs it is several times more stable than the median (e.g. the simple scene: GPU p10 0.835 ± 0.001 ms over 8 runs, median 0.78–3.4 ms). A/B comparisons use p10.
- Image: after the measurement each scene renders a fixed sequence of 90 frames from the same moment (effects from the start, no TAA history) and saves the last frame (`<scene>.ppm`). `--compare <folder>` compares them with reference images: a mean difference per channel ≤ 1.5 (0..255) and ≤ 1% of pixels with a difference > 24. Two runs of the same version: difference 0 (VFX: 0.04% of pixels, particle order from the GPU).
- 120 warm-up frames, 400 measured frames, 5 runs alternately (simple, many, outdoor, vfx, simple, ...). A scene's result is its best run; all runs are listed next to it (spread).
- Command:

```bat
render_bench.exe --runs 5 --frames 400 --vfx <MultiShowcase>\Library\Imported --out <folder>
```

### Measurement noise on this machine

The card changes its clocks with load: in light scenes the driver drops from P0 (1725 MHz) to P3 (855 MHz), so all passes of the same scene can be 2–3× slower at once (checked with `nvidia-smi` during a measurement). CPU time also fluctuates (other programs on the desktop). Therefore:

1. the baseline is kept as a copy of the binaries (`build\rhi-baseline\bin` + `shaders`, with the `--shaders` option),
2. after each stage the old and new versions are measured **alternately in one session** (A, B, A, B, ...), and the best runs and the spread are compared,
3. the ±2% GPU / ±3% CPU goal can only be checked reliably with locked card clocks (an open issue in `rhi.md`).

## Baseline (before stage 1, commit bc946cb)

GPU: NVIDIA GeForce RTX 3070, NVIDIA driver 616.92, Vulkan 1.4.351. Windows 11 Pro 10.0.26200.

| scene | CPU recording (ms) | GPU frame (ms) | CPU runs | GPU runs | passes | draw calls | instances | triangles |
|---|---|---|---|---|---|---|---|---|
| simple | 0.153 | 0.876 | 0.153 / 0.206 / 0.249 / 0.241 / 0.245 | 0.876 / 3.409 / 1.289 / 1.150 / 1.641 | 28 | 1 | 5 | 60 |
| many | 2.807 | 5.956 | 2.932 / 2.807 / 3.142 / 3.197 / 3.070 | 5.974 / 5.956 / 6.966 / 7.004 / 7.019 | 31 | 49 | 6001 | 8687584 |
| outdoor | 0.545 | 3.654 | 0.545 / 0.552 / 0.598 / 0.608 / 0.590 | 5.390 / 4.019 / 4.191 / 3.654 / 4.238 | 45 | 5 | 300 | 62992 |
| vfx | 0.588 | 2.140 | 0.588 / 0.606 / 0.612 / 0.629 / 0.603 | 2.610 / 2.140 / 2.322 / 2.454 / 2.164 | 32 | 16 | 12 | 144 |

GPU times of the passes (median, best run):

<details><summary>simple: GPU per pass (median, best run)</summary>

```
    Shadows                        0.049 ms
    Sky View                       0.013 ms
    Sky Cubemap                    0.033 ms
    Sky Harmonics                  0.011 ms
    Aerial Perspective             0.005 ms
    Opaque                         0.157 ms
    Camera Motion                  0.040 ms
    Sky                            0.017 ms
    Aerial Perspective (apply)     0.029 ms
    TAA Resolve                    0.226 ms
    Exposure Histogram Clear       0.002 ms
    Exposure Histogram             0.021 ms
    Exposure                       0.004 ms
    Exposure Readback              0.004 ms
    Bloom Prefilter                0.067 ms
    Bloom Down                     0.018 ms
    Bloom Up                       0.129 ms
    Uber Post                      0.052 ms
```
</details>

<details><summary>many: GPU per pass (median, best run)</summary>

```
    Shadows                        2.535 ms
    Sky View                       0.012 ms
    Sky Cubemap                    0.030 ms
    Sky Harmonics                  0.010 ms
    Aerial Perspective             0.011 ms
    Depth Prepass                  0.916 ms
    GTAO                           0.099 ms
    GTAO Blur                      0.087 ms
    Opaque                         1.672 ms
    Camera Motion                  0.043 ms
    Sky                            0.020 ms
    Aerial Perspective (apply)     0.027 ms
    TAA Resolve                    0.206 ms
    Exposure Histogram Clear       0.002 ms
    Exposure Histogram             0.029 ms
    Exposure                       0.003 ms
    Exposure Readback              0.004 ms
    Bloom Prefilter                0.060 ms
    Bloom Down                     0.012 ms
    Bloom Up                       0.123 ms
    Uber Post                      0.051 ms
```
</details>

<details><summary>outdoor: GPU per pass (median, best run)</summary>

```
    Shadows                        0.165 ms
    Sky View                       0.014 ms
    Sky Cubemap                    0.034 ms
    Sky Harmonics                  0.011 ms
    Aerial Perspective             0.013 ms
    Cloud Shadows                  0.040 ms
    Cloud Ambient                  0.048 ms
    Clouds                         0.343 ms
    Fog Inject                     0.116 ms
    Fog Integrate                  0.045 ms
    Water Spectrum                 0.059 ms
    Water Waves                    0.007 ms
    Water Slopes                   0.002 ms
    Depth Prepass                  0.047 ms
    GTAO                           0.093 ms
    GTAO Blur                      0.110 ms
    SSR                            0.155 ms
    Opaque                         0.897 ms
    Camera Motion                  0.043 ms
    Sky                            0.029 ms
    Clouds (apply)                 0.034 ms
    Water Background               0.065 ms
    Water                          0.261 ms
    Aerial Perspective (apply)     0.031 ms
    Fog                            0.052 ms
    SSR History                    0.036 ms
    TAA Resolve                    0.229 ms
    Exposure Histogram Clear       0.002 ms
    Exposure Histogram             0.025 ms
    Exposure                       0.004 ms
    Exposure Readback              0.005 ms
    Bloom Prefilter                0.068 ms
    Bloom Down                     0.018 ms
    Bloom Up                       0.135 ms
    Uber Post                      0.054 ms
```
</details>

<details><summary>vfx: GPU per pass (median, best run)</summary>

```
    VFX Simulation                 0.107 ms
    Shadows                        0.087 ms
    Sky View                       0.018 ms
    Sky Cubemap                    0.045 ms
    Sky Harmonics                  0.014 ms
    Aerial Perspective             0.017 ms
    VFX Lights & Sort              0.605 ms
    Opaque                         0.240 ms
    Camera Motion                  0.055 ms
    Sky                            0.037 ms
    Aerial Perspective (apply)     0.040 ms
    VFX Depth                      0.033 ms
    Transparent                    0.042 ms
    TAA Resolve                    0.297 ms
    Exposure Histogram Clear       0.003 ms
    Exposure Histogram             0.025 ms
    Exposure                       0.005 ms
    Exposure Readback              0.006 ms
    Bloom Prefilter                0.091 ms
    Bloom Down                     0.025 ms
    Bloom Up                       0.178 ms
    Uber Post                      0.071 ms
```
</details>

The last-frame images of each scene (`simple.ppm`, `many.ppm`, `outdoor.ppm`, `vfx.ppm`) are in `build\bench-baseline\` and serve as the reference images for the image tests in stage 2.

## Stage 1: Vulkan 1.2 with extensions (A = baseline, B = stage 1)

`scripts\render-bench-ab.ps1 -Rounds 4`, A and B alternately in one session, p10 (best of 4 runs). Stage 1 does not change the code run in the frame (only device selection and enabled features), so the differences are noise.

Vulkan 1.3 (B on the same device as A):

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.132 | 0.128 | -3.0% | 0.835 | 0.835 | +0.0% |
| many | 2.654 | 2.578 | -2.9% | 5.843 | 5.843 | +0.0% |
| outdoor | 0.486 | 0.479 | -1.4% | 4.072 | 4.123 | +1.3% |
| vfx | 0.512 | 0.503 | -1.8% | 1.508 | 1.970 | (VFX noise, A runs: 1.51–2.34) |

The 1.2 path (B with `ME_VULKAN_MAX_API=1.2`: dynamic rendering and synchronization2 from the KHR extensions):

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.132 | 0.133 | +0.8% | 0.837 | 0.836 | -0.1% |
| many | 2.666 | 2.660 | -0.2% | 5.814 | 5.938 | +2.1% (A runs: 5.81–5.97) |
| outdoor | 0.487 | 0.488 | +0.2% | 4.420 | 4.400 | -0.5% |
| vfx | 0.498 | 0.505 | +1.4% | 2.128 | 2.156 | +1.3% |

Images (`--compare` with the baseline images): on 1.3 and on 1.2 all scenes "same", mean difference 0.000 (VFX 0.04–0.08, 0.03–0.10% of pixels: particle order).

## Stage 2: the RHI layer, the whole renderer on RHI (A = baseline, B = stage 2)

`scripts\render-bench-ab.ps1 -Rounds 6`, p10, best of 6 runs. CPU in B is recording the command list (`SceneRenderer::render`) **plus** translating it into `vkCmd*` in the backend (`Device::lastTranslateMs()`, when the frame is submitted): together, what `render()` alone cost in A. The translation also includes the empty UI pass (ImGui), which A did not measure.

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.128 | 0.130 | +1.6% | 0.784 | 0.784 | +0.0% |
| many | 2.637 | 2.644 | +0.3% | 5.807 | 5.832 | +0.4% |
| outdoor | 0.485 | 0.487 | +0.4% | 2.991 | 3.063 | +2.4% (A runs: 2.99–4.84) |
| vfx | 0.506 | 0.520 | +2.8% | 1.360 | 1.405 | +3.3% (A runs: 1.36–5.48) |

- CPU within ±3%. VFX (+2.8%) is closest to the limit: particle simulation is many small commands (dispatches, barriers, push constants), so the cost of recording into the list is most visible here. It stays under observation in the following stages.
- GPU: the commands sent to the GPU are the same (the same `vkCmd*` in the same order, identical images), so the differences are noise; in the "outdoor" and "vfx" scenes the runs of A alone differ 1.6–4×.
- Images (`--compare`): simple, many, outdoor: difference 0.000; vfx 0.079 (0.08% of pixels, particle order).
- The first stage 2 measurement measured only the list recording and showed −50…−75% CPU; that was an unfair comparison (translation outside the measurement), hence the added `lastTranslateMs()`.

## Stage 3: the Compat tier (A = baseline, B = stage 3)

### Full

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx <MultiShowcase>\Library\Imported`, p10, best of 6 runs.

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.126 | 0.128 | +1.6% | 0.805 | 0.799 | -0.7% |
| many | 2.561 | 2.614 | +2.1% | 5.905 | 5.947 | +0.7% |
| outdoor | 0.387 | 0.388 | +0.3% | 2.852 | 2.873 | +0.7% |
| vfx | 0.404 | 0.415 | +2.7% | 1.373 | 1.373 | +0.0% |

- Everything within ±3% CPU and ±2% GPU. The Full path did not change in stage 3 (the same shaders: `ME_TIER_COMPAT=0`; limits and VFX bindings 16 / 17 only on Compat), so the CPU differences are run spread (many B: 2.61–2.79).
- Images: stage 3 and the baseline with the same number of measured frames: simple 0.000, many 0.000, outdoor 0.006, vfx 0.010 (0.01% of pixels, particle order). Note: the final `render_bench` image depends on `--frames` (the scene state after the measurement, e.g. exposure adaptation, affects the image sequence), so images are compared only between runs with the same `--frames`. The MultiShowcase effects were recompiled by the editor in this stage (a new shader library), hence different images than those saved in `build\img-stage2`.

### Compat on the same card

`render_bench --runs 3 --frames 400 --vfx ...`, p10 (ms), best of 3 runs. "Compat" = `--tier=compat` (a 1.3 card: dynamic rendering, synchronization2, Compat limits); "Compat 1.1" = `ME_VULKAN_MAX_API=1.1` (cached render passes, classic barriers, SPIR-V 1.3).

| scene | Full CPU | Full GPU | Compat CPU | Compat GPU | Compat 1.1 CPU | Compat 1.1 GPU | passes Full / Compat |
|---|---|---|---|---|---|---|---|
| simple | 0.131 | 0.791 | 0.126 | 0.760 | 0.126 | 0.768 | 28 / 28 |
| many | 2.650 | 5.971 | 2.441 | 4.380 | 2.491 | 4.382 | 31 / 28 |
| outdoor | 0.392 | 2.940 | 0.357 | 2.096 | 0.360 | 2.110 | 45 / 40 |
| vfx | 0.420 | 1.379 | 0.416 | 1.342 | 0.424 | 1.345 | 32 / 32 |

- Compat saves GPU where the expensive effects are: many −27% (no GTAO and no prepass, 2 cascades instead of 4), outdoor −29% (clouds quality 1, fog 16 px / 32 slices, no GTAO / SSR, water quality 1).
- The 1.1 path costs the same as Compat with dynamic rendering: GPU within 1%, CPU (with list translation) +0–2% (looking up the render pass and framebuffer in the cache for every pass).
- Correctness: `render_tests --gpu --validation` on `ME_VULKAN_MAX_API=1.1` and on the Khronos Profiles layer (`VP_LUNARG_desktop_baseline_2022`): 0 validation errors, the 1.1 path images without limits pixel-identical to Full (checked before the limits were added); with limits, the tests check that GTAO / SSR are off and there are 2 cascades. `render_tests --vfx` (15 effects, including Position: Mesh) on 1.1: 0 validation errors, the images differ from Full by ≤ 0.62% of pixels (particle order).

Test commands on the Profiles layer:

```bat
set VK_LAYER_PATH=%VULKAN_SDK%\Bin
set VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_profiles
set VK_KHRONOS_PROFILES_PROFILE_FILE=%VULKAN_SDK%\Config\VK_LAYER_KHRONOS_profiles\VP_LUNARG_desktop_baseline.json
set VK_KHRONOS_PROFILES_PROFILE_NAME=VP_LUNARG_desktop_baseline_2022
set VK_KHRONOS_PROFILES_SIMULATE_CAPABILITIES=SIMULATE_API_VERSION_BIT,SIMULATE_FEATURES_BIT,SIMULATE_PROPERTIES_BIT,SIMULATE_EXTENSIONS_BIT,SIMULATE_FORMATS_BIT
render_tests.exe --gpu out\p11 --validation
```

## Stage 4: the WebGPU backend (A = baseline, B = stage 4)

### Full (Vulkan)

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx <MultiShowcase>\Library\Imported`, p10, best of 6 runs.

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.128 | 0.129 | +0.8% | 0.800 | 0.799 | -0.1% |
| many | 2.614 | 2.631 | +0.7% | 5.880 | 5.918 | +0.6% |
| outdoor | 0.389 | 0.387 | -0.5% | 2.853 | 2.872 | +0.7% |
| vfx | 0.400 | 0.417 | +4.2% | 1.366 | 1.376 | +0.7% |

- GPU within ±2%, CPU within ±3% except the vfx scene. In addition, 6 A/B pairs of the vfx scene alone: A 0.400–0.409 ms, B 0.413–0.430 ms (best +3.2%). The B values are the same as in the stage 3 measurement (0.415–0.422 ms), and the Full path did not change in this stage (`AppWindow` calls the backend twice per frame, the Full shaders are the same). The deviation from the baseline is the command-list recording overhead from stage 2 with hundreds of small simulation commands (+2.8% there), higher today because A came out faster. A borderline case: to be rechecked with locked clocks (an open issue in `rhi.md`).
- Stage 4 images against stage 3 (the same number of frames): simple 0.000, many 0.000, outdoor 0.006, vfx 0.005 (particle order).

### WebGPU against Vulkan Compat

`render_bench --runs 3 --frames 400 --vfx <the 15 effects of vfx_graph_tests>`, p10 (ms), best of 3 runs. The vfx scene here uses the test effects (they have WGSL variants), so it is not compared with the Full table. D3D11 in Dawn has no timestamp queries (GPU: none).

| scene | Vulkan Compat CPU | GPU | WebGPU D3D12 CPU | GPU | WebGPU D3D11 CPU | WebGPU Vulkan CPU | GPU |
|---|---|---|---|---|---|---|---|
| simple | 0.127 | 0.810 | 0.342 | 1.114 | 0.221 | 0.272 | 0.786 |
| many | 2.433 | 4.532 | 2.727 | 6.029 | 2.543 | 2.642 | 4.850 |
| outdoor | 0.360 | 2.093 | 0.681 | 3.604 | 0.520 | 0.598 | 2.753 |
| vfx | 0.438 | 1.296 | 1.471 | 2.359 | 1.027 | 2.589 | 1.966 |

- WebGPU costs more CPU (translation to WebGPU + validation in Dawn on every command) and GPU (D3D12: shaders through FXC, copies of indirect arguments, the push block as a uniform). The most with VFX: hundreds of small dispatches, each indirect one of which ends the compute pass (an open issue in `rhi.md`).
- Correctness: `render_tests --gpu --vfx` on D3D12, D3D11, Vulkan through Dawn and WARP: 755–757 checks, 0 failed, 0 WebGPU errors; D3D12 images against Vulkan Compat: mean difference ≤ 0.31 (0..255), at most 0.23% of pixels with a difference > 8 (water).

## Stage 5: backend choice (A = baseline, B = stage 5)

Stage 5 changes only startup (`AppWindow::init`, WebGPU adapter selection), not the frame loop. The measurement checks that Full did not change.

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx <MultiShowcase>\Library\Imported`, p10, best of 6 runs.

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.128 | 0.129 | +0.8% | 0.799 | 0.798 | -0.1% |
| many | 2.631 | 2.623 | -0.3% | 5.926 | 5.974 | +0.8% |
| outdoor | 0.392 | 0.392 | +0.0% | 2.877 | 2.877 | +0.0% |
| vfx | 0.404 | 0.414 | +2.5% | 1.373 | 1.380 | +0.5% |

- All scenes within ±2% GPU / ±3% CPU (vfx: B 0.414–0.424 ms, as in stages 3 and 4).

### Game package

A copy of the MultiShowcase project, built by the editor (Debug):

| | files | Dawn | `.wgsl` |
|---|---|---|---|
| without the `me.graphics.webgpu` package | unchanged | none | 0 |
| with the package | + `webgpu_dawn.dll` (10 838 016 B), `me.graphics.webgpu.dll` | present | 75 |

- `dumpbin /dependents` on all 236 .exe / .dll files of the build with the package: none imports `vulkan-1.dll`.
- A client with `SDL_VULKAN_LIBRARY=me-no-vulkan-here.dll` (SDL does not find Vulkan, as without the Vulkan Runtime): `graphics: WebGPU (D3D12) on NVIDIA GeForce RTX 3070, tier Compat (...); chosen by: fallback: Vulkan: cannot open a window for it (...): no Vulkan driver on this computer`; the game menu and the scene draw (234 FPS in Debug).
- `graphics.api = webgpu` in the player's `prefs.json`: WebGPU D3D12, "chosen by: the player's setting"; a second client with `--rhi=vulkan` at the same time: Vulkan 1.3 Full. `fullTier: false` in the Rendering settings: Vulkan, Compat tier ("Project Settings > Rendering > Full tier off").

## Stage 6: the renderer in the browser

A trial of `packages/me.graphics.webgpu/web` (`build.bat web`, Emscripten 7.0.0, emdawnwebgpu v20261113.214538, `-O3`, `-sASYNCIFY`) in Chromium 156 on the same card (RTX 3070), a 1280×720 canvas, `?bench` (frames without waiting for the refresh), the mean of 30 frames after warm-up. Compat tier.

| scene | frame | CPU `SceneRenderer::render` | CPU translation | GPU |
|---|---|---|---|---|
| simple | 1.93 ms | 0.09 ms | 0.26 ms | 0.67 ms |
| many | 6.98 ms | 3.95 ms | 0.38 ms | 4.50 ms |

- Not directly comparable with the desktop tables (a different resolution, a mean instead of p10, a different compiler and environment). Order of magnitude: recording the many scene in wasm takes about 1.5× longer than natively on WebGPU D3D12 (2.73 ms p10 at 1920×1080, stage 4).
- 0 WebGPU errors in both scenes. Size: wasm 3.0 MB (1.05 MB gzip), js 232 KB, shaders 0.5 MB.
- Desktop after the stage 6 changes (`init()` with tier limits, a fallback timestamp query): `render_tests --gpu` on Vulkan Compat and WebGPU D3D12: 706 checks, 0 failed; Vulkan Full: 707, only the known GTAO test (`rhi.md`, open issues). The Full path is unchanged (the limits apply only on Compat).

## Stage 7: the full set

### Full (Vulkan): the main criterion (A = baseline, B = stage 7)

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx <MultiShowcase>\Library\Imported`, p10, best of 6 runs (the run was repeated: during the first one the browser trial was running in the background and the card's clocks jumped, e.g. vfx GPU 1.8–5.2 ms within one version).

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.132 | 0.129 | -2.3% | 0.835 | 0.829 | -0.7% |
| many | 2.634 | 2.598 | -1.4% | 5.853 | 5.838 | -0.3% |
| outdoor | 0.400 | 0.399 | -0.3% | 2.878 | 2.881 | +0.1% |
| vfx | 0.401 | 0.418 | +4.2% | 1.374 | 1.381 | +0.5% |

- GPU within ±2% in all scenes. CPU within ±3% except the vfx scene: +4.2% here, +2.5% in stage 5, +4.2% in stage 4 (B values 0.414–0.424 ms since stage 3, A 0.400–0.409 ms). This is the RHI command-list recording overhead with hundreds of small particle simulation commands (stage 2), not a change from stages 4–7; the borderline case is described in the open issues of `rhi.md`.

### All combinations

`render_bench --runs 3 --frames 400 --vfx <the MultiShowcase effects recompiled with a WGSL variant>` with `--tier=compat`, `ME_VULKAN_MAX_API=1.1`, `--rhi=webgpu`, `--rhi=webgpu-d3d11`; p10 (ms), best of 3 runs, 1920×1080, RTX 3070. The vfx scene here has the same 11 effects as the Full table. D3D11 in Dawn has no timestamp queries (GPU: none).

| scene | Vulkan Compat CPU | GPU | Vulkan Compat 1.1 CPU | GPU | WebGPU D3D12 CPU | GPU | WebGPU D3D11 CPU |
|---|---|---|---|---|---|---|---|
| simple | 0.128 | 0.812 | 0.136 | 0.812 | 0.347 | 1.114 | 0.248 |
| many | 2.444 | 4.426 | 2.528 | 4.450 | 2.708 | 6.029 | 2.559 |
| outdoor | 0.455 | 2.331 | 0.457 | 2.300 | 0.713 | 3.408 | 0.556 |
| vfx | 0.509 | 1.791 | 0.525 | 1.804 | 1.307 | 2.228 | 0.986 |

### Image tests

`render_bench --compare`: the mean difference per channel (0..255) and the share of pixels differing by more than 24; threshold: ≤ 1.5 and ≤ 1%.

| comparison | simple | many | outdoor | vfx |
|---|---|---|---|---|
| Vulkan Full (stage 7) against the baseline | 0.000 / 0% | 0.020 / 0% | 0.027 / 0% | 0.251 / 0.345% |
| Vulkan Compat 1.1 against Vulkan Compat | 0.000 / 0% | 0.002 / 0% | 0.005 / 0% | 0.058 / 0.053% |
| WebGPU D3D12 against Vulkan Compat | 0.034 / 0.004% | 0.175 / 0.002% | 0.049 / 0.002% | 0.951 / 0.912% |
| WebGPU D3D11 against Vulkan Compat | 0.034 / 0.004% | 0.175 / 0.002% | 0.049 / 0.002% | 0.282 / 0.290% |

All within tolerance (VFX: particle order from the GPU). Besides that, `render_tests --gpu` (with images and pixel checks): Vulkan Full 707 checks (1 failed: the known GTAO test from the baseline), Vulkan Compat 706 / 0, WebGPU D3D12 706 / 0, WebGPU D3D11 706 / 0; `--vfx` on all WebGPU adapters in stage 4.

### Play mode: two clients on different APIs

A build of a MultiShowcase copy (with the WebGPU package, without the me.auth login, so the clients get in without clicking), a dedicated server and two clients with `--connect 127.0.0.1:7777`: one `--rhi=vulkan` (Vulkan 1.3, Full), the other `--rhi=webgpu-d3d11` (WebGPU D3D11, Compat). Both entered the game on the same map and see each other (the other player's name above the character); both images match. The editor also started the clients (Build Settings → Client graphics: each with its own `--rhi` flag).
