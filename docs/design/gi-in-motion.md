# Global illumination while the camera moves

## 1. Decision

The program `gi_motion` (`packages/me.livelight/tests/GiMotion.cpp`) follows fixed places in the world while the camera moves, reads how much light each of them has in every frame, and compares it with what the path tracer of `me.raytracing` says. It is run by hand after a change to any kind of global illumination, as `ssgi_quality` is for still pictures.

It exists because every test passed while a player saw walls go dark when the camera turned, light pumping behind a row of columns, brighter edges of the picture and flickering leaves. The tests looked at still pictures, at means over the whole picture, or moved the camera sideways only.

## 2. Approaches considered

- **Compare a frame with the frame before, moved by the motion vectors.** Sees flicker. A wall that slowly goes dark passes, and so does one that is wrong all the time.
- **Path trace every frame.** Exact and general, but a path of 150 frames takes hours on a CPU driver, and it still needs something that follows a place to say "this wall went dark".
- **Follow places (chosen).** Light that surfaces scatter evenly does not depend on where the camera is. So one path traced number per place is right for all frames, and the same place can be compared with itself over time.

## 3. How it works

- A path is a list of camera positions. Up to 2500 places on walls, cloth and leaves each are chosen from what its frames show, and rays on the CPU say in which frames a place can be seen.
- Each place gets 4096 paths of up to 12 bounces, averaged with its neighbours on the same surface. `--truth <folder>` keeps the result between runs. An independent tracer on the CPU agreed within 0.1 stops for the middle place of each kind and scene.
- The camera stands for 120 frames, then the path runs with fixed exposure, bloom and tonemapping off. The light of a place is what the picture shows over the surface's color, plus 4 % for what any surface mirrors.
- **The picture is read in half floats** (the renderer's HDR path), because a wall in a dark arcade is only a few steps of an 8-bit picture. The program starts by reading the same light in pictures 4 and 8 stops darker, and stops when that is more than 5 % off.
- **The exposure shows the shade, but never opens more than 7 stops below a white wall in the sun.** `--ev` sets it. The light an engine works out can depend on it: it limits single bright rays after exposure (section 5).
- `--eyes` runs the path again with automatic exposure and says how far that opens, so a change of exposure is not taken for one of light.
- Every path also runs without global illumination (`plain`): what flickers there comes from edges and leaves.

Light is counted in stops, because that is how a picture looks: 1 stop is twice or half as much. The comment at the top of the program lists the numbers it prints. `kLimits` holds what counts as a fault, and `--check` makes the program end with 1 when there is one.

## 4. Running it

```
xvfb-run -a bin/gi_motion --gi screen|cache|rays --quality 1..5 --truth <folder> --out <prefix> [--path turn|columns|leaves|stroll|glance]
```

| Path | What happens |
|---|---|
| `turn` | a fast turn on the spot, then the camera stands |
| `columns` | past a row of columns, a wall in view, the sunny court only between them |
| `leaves` | leaves and cloth that come to the picture's edge |
| `stroll`, `glance` | a dim arcade closed by curtains: walking, and a short look aside |

A path takes 1 to 3 minutes on 4 cores without a graphics card, and 1 to 2 more the first time for the path tracer. `--scene` takes another scene and `--path` then a file (formats: `loadScene` and `readPath` in the program).

**Look at the pictures too.** `<prefix>_<path>_*_strip.ppm` has a row per place and a column per frame: even mid gray is right, a dark column is a picture that goes dark, grain along a row is flicker. A limit only knows the faults somebody thought of.

## 5. What it found

Screen space at *High*, the surface cache at *Low*, deferred, MSAA 2x, 640 × 360, software driver, one run each. "Tried" is commit 355d3b29, the version in which the faults were reported; "main" is 861510e6. The demo's hall is Intel's Sponza without textures, at noon, EV 8. Stops against the path tracer; "a tenth" is what a tenth of the places exceed.

| Reported | Path | Measured |
|---|---|---|
| the picture goes dark when turning | `turn`, screen space, tried | walls down to 3.5 stops too dark during the turn, 1.7 once the camera stands |
| dark beside columns, brighter in the gaps | `columns`, screen space, tried | walls 4.5 to 6 stops too dark or more (6 is where the program stops counting), up and down by 1.1 |
| the picture's edges are brighter | `columns`, screen space, tried | the same place is 1.3 stops brighter in the outer tenth of the picture |
| leaves flicker, on *Ultra* too | `leaves`, screen space, tried | a tenth of the leaves change by more than 16.8 % a frame at *High*, 6.8 % at *Ultra*; 2.1 % without global illumination |
| the surface cache flickers | the demo's hall, tried | with a still camera a tenth of the walls move by more than 0.47 stops |
| | the demo's hall, main | 0.35 stops |

- `columns` gives the same at EV 8.6 and 11: walls 5 to 6 stops too dark, the edge 1.3 and 1.2 stops brighter.
- `turn` and `columns` with screen space are as wrong on main.
- **The surface cache's light depends on the exposure.** On main the walls of the demo's hall are 0.1 stops too bright at EV 8 and 1.0 too dark at EV 5; at EV 3 they were 4 too dark. The probable cause is the limit on a single ray's light, which counts after exposure (`kBrightestRay`); that was not tried.
- Ray traced light at *High* is within 0.25 stops on the walls of `turn` (main), and up to 0.3 too dark in the demo's hall (tried). There a tenth of the walls still move by more than 0.28 stops with a still camera.

Trap: the first version read the 8-bit picture and opened to about EV 3 in the demo's hall. It reported light that was 4 stops too dark with the surface cache and dots of 5 to 7 % with screen space. Neither was there. Before calling a level wrong, run it at a second exposure.

## 6. What it does not see

- Stripes and dots that come from an upscaler. `testUpscalerNoise` in `render_tests` looks for those.
- Textures, normal maps and leaves cut out by alpha: surfaces have one color here.
- Places the sun shines on, which would show as nearly white, and places that get almost no light.
- Moving objects and lights that change: `livelight_tests` has some of these.
- What a graphics card's driver does differently, and any cost. Everything here ran at 640 × 360 on a CPU driver.
