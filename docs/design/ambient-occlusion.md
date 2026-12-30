# Ambient occlusion beside global illumination

In the photorealistic demo ambient occlusion seemed to do nothing, and surface cache GI had no fine shading where objects touch: its patches are 0.25 m and larger. This note says why, what changed and what was measured.

## 1. Why it did nothing

- **It never ran beside a live method of global illumination.** GTAO was skipped when SSGI, the surface cache or live light found the light. SSGI has its own occlusion from the same screen. The other two have theirs only down to what their rays and patches resolve, plus a short way over the screen of their own.
- **The quality level Low has it off**, and a player could not turn it on: there was no override.
- **Where it ran it was weak or wrong.** The horizon on a side with nothing in the way started at −1 (straight down) instead of the edge of the surface's hemisphere; normals from a normal map darkened flat walls; the noise turned every frame even without TAA, which nothing then averaged.

## 2. What changed

- **GTAO runs beside the surface cache and live light** (`gtao = wantAO && (!wantSSGI || traced.light)`). It darkens the light from the surroundings, not lamps or the sun.
- **It only takes what the other method does not know.** An extension that finds light says how small its details are: `ExtensionTracing::detail` (metres) and `detailByDepth` (metres per metre of distance). GTAO's radius ends there. In turn `ExtensionFrame::ambientOcclusion` tells the extension that GTAO runs, so it can leave out its own short way over the screen. Without this limit places are darkened twice (§3).
- **Light between bright surfaces.** A corner of two white walls loses less light than its open part of the hemisphere says, because the walls light each other. `meAmbientOcclusionBounced` applies the known fit for this (Jimenez et al., "Practical Realtime Strategies for Accurate Indirect Occlusion", 2016).
- **The normal of the surface, not of the material** (`fxSurfaceNormal`): the mean of the eight normals around a pixel that lie in its plane. The G-buffer of the deferred path holds normals with the normal map in them. Forward's prepass writes the surface's own, so there the pixel's normal is taken as it is, 20 texture reads fewer. (In the foot of the test's box, a few pixels wide, 0.62 of the light is left instead of 0.67: the mean took in some of the box's side.) With the blur's shared reads that takes 0.37 instead of 0.46 ms on an RTX 3070 at 2560 x 1440.
- **Upsampling that looks at depth**: a pixel at an object's edge no longer takes the occlusion of what lies behind it.
- **A still picture without TAA**: the noise turns from frame to frame only with a temporal filter behind it.
- **A switch for the player**: `GraphicsSettings.AmbientOcclusion` (`null`: as the quality level says). It can turn occlusion on at Low too.

**Not beside SSGI.** SSGI already works out how open a place is from the same depth. Tried and measured: the error got slightly larger (street, High: 25.3 to 26.8 %; lamp, Low: 41.6 to 42.8 %), so the switch changes nothing there.

## 3. Measured

`ssgi_quality`, 640 × 360, mean error in percent against the path tracer (8192 paths a pixel), software driver:

| Method | Scene | without | with GTAO |
|---|---|---|---|
| surface cache, High | objects on a floor | 4.4 | 3.7 |
| surface cache, High | street | 7.7 | 5.9 |
| surface cache, Low | objects on a floor | 5.6 | 6.2 |
| surface cache, Low | street | 7.8 | 6.2 |
| live light, High | objects on a floor | 4.5 | 3.4 |
| live light, High | street | 6.9 | 4.2 |
| live light, Low | objects on a floor | 7.6 | 5.2 |
| live light, Low | street | 7.7 | 4.7 |

Two runs of the surface cache differ by about half a percent, so its row "Low, objects" is no clear loss. *Without* is the surface cache with its own short way over the screen; with GTAO at the full radius of 0.6 m instead of the patch's size, "High, objects" was 5.0 %: darkened twice.

`render_tests --gpu <prefix> --ao-only` checks a box on a floor under an even sky: about a third of the light is gone where they meet, 12 % at 0.3 m, nothing in the open or on the box's top; a still camera without TAA changes by the dithering only; and the same beside an extension that finds light, with and without a `detail`.

## 4. Open

- The cost beside the surface cache and live light on a graphics card. With the sky only, the GTAO passes take 0.5 to 0.6 ms on an RTX 3070 (photorealistic demo, 2560 × 1440, High, Forward+).
- Contact shadows in the deferred path still start from normals with the normal map in them.
