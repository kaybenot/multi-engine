# Measurements: Frame Debugger, profiler, performance API

Measurements for the work in [profiler-frame-debugger.md](profiler-frame-debugger.md).

## Method

- Program: `build\Release\bin\render_bench.exe` (described in [rhi-benchmark.md](rhi-benchmark.md)): scenes simple, many, outdoor, vfx (effects from the MultiShowcase sample project: `--vfx <MultiShowcase>\Library\Imported`), interior, forest, crowd; 1920×1080, Release, vsync off, 2 frames in flight, a fixed camera and a fixed clock.
- CPU: the time of `SceneRenderer::render()` (building the graph + recording the passes). GPU: the sum of the passes' timestamps.
- Comparison: the best run and the 10th percentile (p10), because the GPU changes its clocks (the noise is described in [rhi-benchmark.md](rhi-benchmark.md)). The reference version is kept as a copy of the binaries in `build\prof-baseline` (`bin` + `shaders`), and after every stage both versions are measured alternately in one session.
- Goal: without recording and without capturing, ±3% CPU and ±2% GPU (p10); always-on statistics (stage 8): ≤ 0.05 ms of CPU per frame.

## Baseline (stage 0, commit 37db309)

GPU: NVIDIA GeForce RTX 3070, NVIDIA driver 616.92, Vulkan 1.3 (Full tier). Windows 11 Pro 10.0.26200. `render_bench --runs 3 --frames 300 --vfx ...`.

| scene | CPU recording (ms) | GPU frame (ms) | CPU runs | GPU runs | passes | draw calls | CPU p10 (ms) | GPU p10 (ms) |
|---|---|---|---|---|---|---|---|---|
| simple | 0.281 | 1.038 | 0.290 / 0.281 / 0.286 | 1.086 / 1.038 / 1.065 | 31 | 1 | 0.197 | 0.999 |
| many | 4.265 | 5.664 | 4.567 / 4.384 / 4.265 | 5.664 / 7.108 / 7.135 | 34 | 49 | 3.450 | 4.978 |
| outdoor | 0.657 | 2.974 | 0.772 / 0.657 / 0.663 | 2.974 / 3.581 / 3.438 | 49 | 5 | 0.559 | 2.939 |
| vfx | 0.765 | 1.652 | 0.876 / 0.765 / 0.824 | 1.652 / 1.868 / 1.712 | 35 | 16 | 0.539 | 1.581 |
| interior | 0.420 | 1.578 | 0.426 / 0.421 / 0.420 | 1.578 / 1.856 / 1.765 | 34 | 1 | 0.301 | 1.498 |
| forest | 6.299 | 2.669 | 6.299 / 6.567 / 6.590 | 2.669 / 3.060 / 2.964 | 34 | 2 | 5.099 | 2.275 |
| crowd | 0.994 | 2.353 | 1.274 / 0.994 / 1.016 | 2.353 / 2.723 / 2.695 | 36 | 201 | 0.876 | 2.325 |

The spread between runs (e.g. many GPU 5.66–7.14 ms) is larger than the ±2% goal, so A/B comparisons are done alternately and on p10.

## Stages 1–2: labels, names, metadata, capture (without a capture in the frame)

Three versions alternately in one session (A, B, C, A, B, C, A, B, C), 2 runs × 300 frames each, the best p10 of each version's 6 runs:

- **A**: the baseline (`build\prof-baseline`),
- **B**: the new version, the device as in a game (no `--debug-markers`, no `--frame-capture`): a label around every pass in the command list (the backend skips it), the RHI object registry (names, descriptions, reflection at creation), timing of every graph, `objectTag` checked at every draw,
- **C**: the new version with the editor's device settings: `VK_EXT_debug_utils` (labels and names in the driver) and `TransferSrc` on every texture and buffer.

| scene | CPU p10 A | CPU p10 B | Δ B | CPU p10 C | GPU p10 A | GPU p10 B | Δ B | GPU p10 C | Δ C |
|---|---|---|---|---|---|---|---|---|---|
| simple | 0.142 | 0.138 | −2.8% | 0.141 | 0.817 | 0.736 | −9.9% | 0.732 | −10.4% |
| many | 2.548 | 2.573 | +1.0% | 2.594 | 5.011 | 5.009 | 0.0% | 5.037 | +0.5% |
| outdoor | 0.531 | 0.451 | −15.1% | 0.517 | 2.942 | 2.881 | −2.1% | 2.892 | −1.7% |
| vfx | 0.552 | 0.477 | −13.6% | 0.536 | 1.359 | 1.318 | −3.0% | 1.294 | −4.8% |
| interior | 0.283 | 0.222 | −21.6% | 0.280 | 1.297 | 1.241 | −4.3% | 1.239 | −4.5% |
| forest | 4.751 | 4.757 | +0.1% | 4.610 | 2.261 | 2.201 | −2.7% | 2.203 | −2.6% |
| crowd | 0.780 | 0.809 | +3.7% | 0.816 | 2.320 | 2.275 | −1.9% | 2.258 | −2.7% |

Conclusion: without a capture the times are within this machine's noise (the spread of the same version between runs reaches 20%, e.g. A interior 0.283–0.359 ms). The only result above ±3% CPU is crowd (+3.7%, 29 µs): a scene with 2015 draw calls and 44 atlas tiles (a label per tile); to be checked in the final measurement (stage 10) with more runs. GPU: labels in the driver and `TransferSrc` (version C) do not change the GPU time.

The first version of the registry (a lock and a map on every `allocateSet` / `updateSet`, also for sets from per-frame pools) cost up to +10% CPU in scenes with many small passes (interior, vfx); the current one checks without a lock whether the pool is persistent or a capture is running (`DebugRegistry::recordsPool`), and an `updateSet` right after `allocateSet` does not touch the registry.

### Capture

`frame_capture_tests`, the simple scene with all effects (SSGI, SSR, GTAO, contact shadows, volumetric fog, DOF, motion blur), 640×360: 42 passes, 51 resources, 79 snapshots, 265.9 MB of GPU memory for snapshots (mostly shadow maps: 4 × 2048² cascades and a 4096² atlas in the state at the start of the frame, after each cascade and after the pass). The "Camera Output" snapshot after the last pass is byte-identical to the view's image. After the capture is released, the number of RHI objects returns to what it was before (textures 75 → 75, buffers 150 → 150).

## Stage 8: in-game statistics and charts

- **Always-on statistics**: `perf::frame()` with 32 metrics (the built-in ones and one test metric) costs **0.12 µs** per frame (`engine_tests`, the "performance" test, 2000 frames, Release); writing metrics through sources (`set` / `add`, a dozen or so atomic writes per frame) and one C# call (heap, GC) are below 1 µs. Budget: 50 µs.
- **Watched zones while nothing watches**: no extra sink (`profiling::sink()` stays `nullptr`, checked in the test), the zone's cost unchanged.
- **Charts**: the three charts of the full overlay (240 bars with thresholds, 3 × 240 stacked bars with a legend, a 240-point line) at 1080p: **0.089 ms of CPU** per frame for building the geometry (`chart_tests`, 300 frames). The GPU cost and the cost of the whole overlay in a game: measured in stage 10.


## Stage 10: final measurement

The same machine and method as the baseline (`render_bench`, scenes simple … crowd from MultiShowcase, 2 runs × 300 frames, **three alternating rounds** A / B / P / R / S, the median over the rounds of the p10 values). CPU = recording the frame in the renderer + translating the command list (and for P / R / S: `perf::frame()` + `SceneRenderer::reportPerformance`). Versions:

- **A**: the baseline (commit 37db309, `build/prof-baseline`),
- **B**: the current version, like a game without the profiler and without capture,
- **P**: B + statistics always on, as in the client (`--perf`),
- **R**: P + profiler recording (zones, counters, the GPU track with label groups; `--profile`),
- **S**: R + 1 kHz C++ sampling (`--sample`).

| scene | CPU A | CPU B | Δ B | CPU P | Δ P−B | CPU R | Δ R−B | CPU S | Δ S−B | GPU A | GPU B | Δ B | GPU R | Δ R−B |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| simple | 0.171 | 0.169 | −1.2% | 0.169 | +0 µs | 0.177 | +8 µs | 0.180 | +11 µs | 0.921 | 0.850 | −7.7% | 0.848 | −0.2% |
| many | 2.494 | 2.472 | −0.9% | 2.466 | −6 µs | 2.500 | +28 µs | 2.556 | +84 µs | 5.853 | 5.764 | −1.5% | 5.714 | −0.9% |
| outdoor | 0.492 | 0.490 | −0.4% | 0.497 | +7 µs | 0.529 | +39 µs | 0.533 | +43 µs | 5.002 | 4.980 | −0.4% | 4.847 | −2.7% |
| vfx | 0.531 | 0.525 | −1.1% | 0.531 | +6 µs | 0.575 | +50 µs | 0.571 | +46 µs | 5.384 | 5.139 | −4.6% | 5.066 | −1.4% |
| interior | 0.267 | 0.264 | −1.1% | 0.265 | +1 µs | 0.291 | +27 µs | 0.294 | +30 µs | 5.670 | 5.422 | −4.4% | 5.381 | −0.8% |
| forest | 4.503 | 4.534 | +0.7% | 4.509 | −25 µs | 4.577 | +43 µs | 5.105 | +571 µs | 4.032 | 4.036 | +0.1% | 3.783 | −6.3% |
| crowd | 0.800 | 0.787 | −1.6% | 0.799 | +12 µs | 0.851 | +64 µs | 0.855 | +68 µs | 4.024 | 4.066 | +1.0% | 3.768 | −7.3% |

(This machine's GPU ran slower in this session than in the baseline measurement, so absolute values are higher in both versions; the comparison is between alternating rounds.)

Conclusions:

- **Without recording and without capture**, CPU −1.6…+0.7% and GPU −7.7…+1.0% relative to the baseline: within the noise (±3% CPU, ±2% GPU, and the drops are noise). The +3.7% CPU in the crowd scene from the measurement after stage 2 did not repeat (−1.6%).
- **Always-on statistics** (`perf::frame()` and the renderer's report): the P−B difference ranges from −25 to +12 µs, i.e. within the measurement noise; a separate measurement in `engine_tests` gives **0.12 µs** per `perf::frame()` with 32 metrics. The 50 µs budget is met with a large margin.
- **A zone** (`engine_tests`, 200 thousand zones): **2.0 ns** without a sink, **102 ns** while recording.
- **Recording** (R−B): **+8…+64 µs per frame**, i.e. 0.9–10% of the rendering recording itself in these scenes (most with many small passes: interior, vfx). Relative to the editor's whole CPU frame in MultiShowcase (main thread CPU 2.8 ms in play mode, `profiler_record` from stage 6) that is ≤ 2.3%: within the 5% budget. The GPU track does not change the GPU time (R−B from −7.3 to −0.2%: noise).
- **C++ sampling** (S−R): −4…+56 µs in the other scenes, **+528 µs (12%) in the forest scene** (4.5 ms of CPU per frame, 4–5 samples of the main thread per frame). Suspending a thread and reading its context costs tens to hundreds of µs on Windows when the thread is busy; that is why sampling is an option you turn on while hunting a problem (the window's description says 5–12%).
- **Deep C# profiling**: without recording, every script method costs one call to `ProfileActive` (a function pointer, a few ns), and while recording a zone (~100 ns) and a read of `GC.GetAllocatedBytesForCurrentThread`; a script with 10 thousand method calls per frame therefore slows down by about 1 ms, only while recording. It never goes into a game build.
- **Overlay charts**: the 3 charts of the full overlay (240 values) **0.089 ms of CPU** per frame (`chart_tests`); budget 0.2 ms. The GPU cost (a few thousand triangles in the UI pass) is not measured: the UI pass has no timestamps (Open issues).

### Frame capture (1920×1080, all effects, `frame_capture_tests --costs`)

| backend | AA | time | snapshots | snapshot GPU memory |
|---|---|---|---|---|
| Vulkan Full | TAA | 0.07 s | 84 | 692 MB |
| Vulkan Full | MSAA 4× | 0.09 s | 87 | 859 MB |
| Vulkan Compat | TAA | 0.06 s | 81 | 535 MB |
| Vulkan Compat | MSAA 4× | 0.08 s | 85 | 717 MB |
| WebGPU (D3D12) | TAA | 0.05 s | 78 | 448 MB |
| WebGPU (D3D12) | MSAA 4× | 0.06 s | 82 | 622 MB |
| WebGPU (D3D11) | TAA | 0.04 s | 78 | 448 MB |
| WebGPU (D3D11) | MSAA 4× | 0.05 s | 82 | 622 MB |

Time: from the request to a complete capture (the frame with the copies). The ≤ 2 s goal is met; the memory limit (1.5 GB) was not exceeded in any configuration. Snapshots without copies (12–15) are resources with no content at the start of the frame and CPU readback buffers; on WebGPU also MSAA textures, which WebGPU does not copy (preview after resolve).

## Stability and windows (the task "Frame Debugger and Profiler: stability, structure, convenience")

Environment of these measurements: a Linux container without a GPU: Vulkan through llvmpipe (Mesa 25.2, LLVM 20, 4 cores), the Khronos validation layer, a Debug build, `frame_capture_tests` in a 640×360 window (Xvfb). Absolute values are not comparable with the baseline's RTX 3070; before / after comparisons are made in the same environment. The frame-time measurement on the reference machine (Windows, `render_bench`, alternating A/B) has to be repeated there: the procedure is as in "Stage 10".

### Stage 0: reference (commit 262d639)

| what | result |
|---|---|
| replaying a pass up to its last command (42 passes, the simple scene, all effects) | 32.5 ms on average, 145 ms at most, waiting for the GPU on the UI thread |
| pixel history of `Camera Color` (320, 180), 8 steps | 309 ms, on the UI thread |
| stress test (`--stress-only --validation`) | the process crashes (SIGSEGV) after 67 failed `staleViews() == 0` checks and the validation error `BoundResourceFreedMemoryAccess` |

### Stage 1: stability (the same environment)

| what | before (262d639) | after |
|---|---|---|
| the first replay of a pass, synchronous (`replay`, 42 passes) | 32.5 ms average, 145 ms max | 31.1 ms average, 157 ms max (copies for all of the pass's commands) |
| further replays in the same pass (stress test, 160 replays) | (each like the first) | 13.4 ms average, 89 ms max |
| waiting on the UI thread when the selection changes | the whole replay, at every arrow-key step | 0 (submitted without waiting after 150 ms of quiet) |
| pixel history of `Camera Color`, 8 steps | 309 ms on the UI thread | 222–357 ms in the background (one replay per submission, progress, cancel) |
| stress test `--stress --validation` | the process crashes | passes, 0 validation errors, no leaks |

### Stage 4: performance of the Frame Debugger window (the same environment)

A capture of the crowd scene with 600 characters (`frame_capture_tests --costs`, `testTreeCost`): 28,849 commands, 5,251 draws, a tree of 6,140 nodes.

| what | before (window without a model) | after (tree model) |
|---|---|---|
| command texts with an active search or an expanded tree | 88.3 ms **every frame** (`eventText` for every command, pipeline state computed from the start of the pass: O(n²)) | 123 ms **once per capture** (the model, texts in one pass through each pass, state checkpoints every 64 commands) |
| changing the search text | (in the per-frame costs) | 0.2 ms once, after a 150 ms pause in typing |
| drawing the tree | all visible rows | only the rows in view (`ImGuiListClipper`) |

The window in the editor (Debug, llvmpipe, `profiler_record` through MCP, the Frame Debugger window open with a capture and an active search, matches expanded): the zone `me.profiler: drawWindows` (drawing the window) averages **0.86 ms** per editor frame, at most 3.48 ms in the frame in which the search changed (recomputing the filter and rows). The ≤ 2 ms per frame goal is met on average; the frame cost does not depend on the number of commands in the capture (only visible rows are drawn, the texts are ready). The measurement in a Release build on the reference machine is to be repeated there (the model-building cost in Release will be several times smaller).

### Stage 6: the cost of pass groups in a frame without capture (the same environment)

A/B on one binary: a temporary switch (an environment variable, outside the repository) turned off `beginGroup` / `endGroup`; `render_bench --scene simple --frames 40 --warmup 10 --runs 2 --no-images`, 1920×1080, three alternating pairs of runs. "CPU" is recording the frame (building the graph, commands, translation by the backend), the average of the runs' medians and of p10.

| version | CPU, median | CPU, p10 | GPU frame |
|---|---|---|---|
| groups without optimisation: with groups / without | 1.720 / 1.653 ms (+4.1%) | 1.538 / 1.505 ms (+2.2%) | within noise (llvmpipe, ±5%) |
| the group path computed once per group change | 1.706 / 1.658 ms (+2.9%) | 1.556 / 1.490 ms (+4.4%) | within noise |
| + group label commands only with debug markers, the path only when recording the GPU track (the version in the repository) | 1.745 / 1.767 ms (−1.2%) | 1.542 / 1.491 ms (+3.4%) | within noise |

In this environment llvmpipe rasterisation uses the same 4 cores as the recording thread, so the spread of medians between runs of the same version (1.63–2.0 ms) is larger than the measured effect; p10 shows a steady ~+0.04 ms in the Debug build (≈ 20 groups per frame: the group name, a copy of the group description into `RGExecutionInfo`). After the changes, groups in a frame without tools are only names and indices: no commands in the list (without debug markers), no path building, no allocations after the first frame; the GPU gets nothing (a group's time is the span of its passes, without its own queries). The ±3% CPU / ±2% GPU criterion has to be confirmed in Release on the reference machine (`render_bench` alternating A/B, the procedure as in "Stage 10"); it cannot be settled here.
