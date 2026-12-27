# Measurements: deferred rendering

The deferred path ([deferred-rendering.md](deferred-rendering.md), package `me.render.deferred`) against clustered forward on a graphics card: the picture and the time.

The times below are from before the screen-space effects read the G-buffer (deferred items were also drawn in the depth prepass) and before MSAA. They have not been measured again.

## Method

- Hardware: NVIDIA GeForce RTX 3070, driver 616.92, Vulkan 1.3 (Full tier), Windows 11 Pro. The clocks are not locked and the desktop was in use, so the variants run alternately; the numbers of a scene repeat within a few percent, except `many`, whose runs spread by up to 15%.
- Program: `render_bench` (Release, 1920×1080, 120 warm-up frames, then 300 measured). The value is the p10 of the frame's GPU time in milliseconds, the best of 2 runs (`many`: of 5).
- Scenes as in [ssgi-benchmark.md](ssgi-benchmark.md), and `layers`: 24 full-screen walls drawn back to front under 256 point lights without a depth prepass, the most overdraw a frame can have. It is run by name only.

```bat
render_bench --scene all --frames 300 --warmup 120 --no-images [--render-path deferred] [--gpu-culling off] [--no-prepass] [--msaa 4]
```

## Picture

`render_bench` images of both paths after 60 warm-up and 60 measured frames, per channel in 8-bit steps:

| scene | mean difference | largest | pixels that differ by more than 4 |
|---|---|---|---|
| simple | 0.003 | 8 | 0.001% |
| many | 0.128 | 21 | 0.009% |
| outdoor | 0.008 | 7 | 0.001% |
| interior | 0.085 | 30 | 0.046% |
| forest | 0.097 | 18 | 0.004% |
| crowd | 0.103 | 15 | 0.025% |

Two forward runs of `interior` differ in more pixels (0.10%) than forward and deferred do. `render_tests --gpu` (`deferred_test.inl`) keeps this as a test: seven setups (plain, screen-space effects, SSGI, TAA with fog, GPU culling, orthographic, MSAA; since then also MSAA with effects) with both paths, on the Full tier, the Compat tier and WebGPU (D3D12).

## Time

| scene | forward | deferred | difference |
|---|---|---|---|
| simple | 0.741 | 0.862 | +16% |
| many | 4.888 | 4.690 | −4% (within the noise) |
| outdoor | 3.019 | 3.083 | +2% |
| interior | 1.238 | 1.412 | +14% |
| forest | 1.498 | 1.674 | +12% |
| crowd | 2.291 | 2.353 | +3% |
| **layers** | 10.226 | 2.511 | **−75%** |

The CPU time of recording the frame shows no consistent difference between the paths.

Without the depth prepass (`--no-prepass`: the features that need it, such as SSAO, are off too):

| scene | forward | deferred | difference |
|---|---|---|---|
| many | 4.312 | 3.628 | −16% |
| forest | 1.186 | 1.280 | +8% |

What this says:

- With a depth prepass forward already lights each pixel about once, so deferred only adds work. G-Buffer and Deferred Lighting together against forward's Opaque pass: `simple` 0.29 and 0.17 ms, `interior` 0.45 and 0.31 ms, `forest` 0.44 and 0.28 ms.
- Deferred wins when many surfaces are lit on top of each other and there is no prepass. Clustered forward stays the default.

## GPU culling

| scene | forward, CPU | forward, GPU | deferred, CPU | deferred, GPU |
|---|---|---|---|---|
| forest | 2.205 | 1.498 | 2.383 | 1.674 |

(CPU: `--gpu-culling off`. GPU: Auto, on from 256 objects.) The picture is the same to the byte with both.

The first measurements found that the G-buffer pass did not use the GPU's culling: it drew the whole CPU list. In `forest` the pass took 0.551 ms; drawn from the culled list it takes 0.195 ms.

## MSAA, time

RTX 3070, 1920 × 1080, Full tier, 200 frames after 60 of warm-up, two runs agree (`render_bench --render-path deferred --msaa 4`). Median GPU time of a frame in ms:

| scene | forward | deferred | forward, MSAA 4x | deferred, MSAA 4x |
|---|---|---|---|---|
| simple | 0.77 | 0.91 | 0.69 | 1.63 |
| outdoor | 3.05 | 3.10 | 3.33 | 3.55 |
| interior | 1.30 | 1.48 | 1.32 | 2.58 |
| forest | 1.77 | 1.88 | 1.97 | 3.23 |
| crowd | 2.36 | 2.40 | 2.61 | 3.78 |
| city | 2.14 | 2.30 | 1.81 | 2.99 |
| **layers** | 9.49 | 2.41 | 9.5 | 3.49 |

With MSAA the deferred path pays for a G-buffer of four samples: 0.2 to 1.4 ms more than forward in every scene but `layers`. A game that wants MSAA should stay with clustered forward; deferred goes with TAA, SMAA or FXAA.

## MSAA, picture

`render_tests --gpu` on Mesa's CPU driver (lavapipe), 640 × 360, 4 samples, against a picture without MSAA at 4 × 4 the resolution, averaged. The mean difference per channel in 8-bit steps, and the pixels that differ by more than 4:

| setup | forward | deferred |
|---|---|---|
| MSAA 4x | 1.159, 7396 pixels | 1.162, 7400 pixels |
| MSAA 4x with GTAO, SSR, contact shadows | 0.631, 3515 pixels | 0.634, 3525 pixels |

Both paths are equally far from the supersampled picture. The second row leaves out the pixels around alpha-clipped objects, which the effects see only in the deferred path.

## Leaves and curtains

What it is worth to have the material type *Leaves* in the G-buffer ([design](deferred-rendering.md#36-leaves)): Intel's Sponza with curtains, ivy and a tree (5.5 million triangles), one viewpoint, 2560 x 1440, RTX 3070. The whole frame on the GPU, median in ms. *Before*, these materials were lit forward in both paths. The two engine versions also differ in the sun's shadow filter, which made Forward+ 0.3 to 2 ms faster.

| Setup | Deferred, before | Deferred | Clustered forward, before | Clustered forward |
|---|---|---|---|---|
| noon, Low, no anti-aliasing | 7.9 | **4.3** | 7.8 | 7.4 |
| the same with screen-space GI (Low) | 11.2 | **6.5** | 11.1 | 10.9 |
| noon, High, TAA | 13.6 | **8.8** | 13.8 | 13.2 |
| the same with screen-space GI (Medium) | 16.7 | **10.2** | 16.9 | 15.4 |
| night, 22 lamps, Low, no anti-aliasing | 10.7 | **5.1** | 10.6 | 9.5 |
| the same with screen-space GI (Low) | 14.4 | **7.2** | 14.0 | 12.7 |
| night, High, TAA | 17.1 | **10.1** | 17.6 | 15.9 |
| the same with screen-space GI (Medium) | 20.3 | **11.6** | 20.9 | 18.9 |
| noon, Low, MSAA 2x | | **6.2** | | 8.1 |
| the same with screen-space GI (Low) | | **9.1** | | 11.9 |

At night with High and screen-space GI the forward opaque pass went from 11.0 ms to nothing. The G-buffer takes 1.7 ms in its place (0.5 before), Deferred Lighting 3.5 (1.9 before). Leaves drawn as standard surfaces, without light through them, would save another 0.3 to 1.1 ms: that is what their own lighting costs.
