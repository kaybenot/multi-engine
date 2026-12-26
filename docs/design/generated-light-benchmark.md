# Light of generated worlds: measured

What the [light of generated worlds](generated-light.md) costs on a real graphics card.

**Card:** NVIDIA GeForce RTX 3070 (driver 616.92), Vulkan 1.3 with ray queries, Windows, Release build.
**Scene:** `probefield_tests --gpu --only=bench`: 1920 x 1080, 100 pieces of ground of 32 m from meshes made in code, 4000 still boxes, one sun with shadows, the settings a new `Light Probe Field` has (2 m between probes, 64 m around the camera). Nothing limits the frame rate, so a frame's length is all the work there is.

## First run (2026-12-26, commit 81bb9bf6)

Frame times in ms: median / 99th percentile / longest.

| | without a field | full, 1.5 ms (the default) | full, 4 ms | sky only |
|---|---|---|---|---|
| While it fills | - | 4.06 / 16.25 / 76.89 | 3.81 / 11.34 / 42.33 | 5.03 / 15.00 / 51.08 |
| Until it is full | - | 66 s | 36 s | 48 s |
| Nothing changes | 0.96 / 6.12 / 6.75 | 2.37 / 2.85 / 4.70 | 2.08 / 2.69 / 4.03 | 2.10 / 2.73 / 5.42 |
| A hole dug every second | 0.92 / 1.36 / 3.63 | 4.60 / 18.20 / 26.61 | 3.87 / 15.24 / 23.04 | 4.98 / 16.10 / 23.84 |
| Light around the last hole after | - | 20 s | 11 s | 16 s |
| The scene on the card, nothing changes | 0.80 | 2.16 | 2.01 | 2.01 |
| The field on the main thread while it fills | - | 0.09 / 0.36 / 17.56 | 0.10 / 0.34 / 2.70 | 0.08 / 0.32 / 2.91 |

(A large folder was being deleted on the same computer during a part of the "1.5 ms" column: its longest frame may owe something to that.)

What it says:

- **Probes that are there** cost this view about 1.3 ms of the card at 1920 x 1080.
- **The main thread** is no matter: a tenth of a millisecond. The one frame of 17.6 ms creates the field and its pipelines.
- **One frame in a hundred was much too long** (15 to 18 ms where 4 are usual), and single ones longer still. The card's time for the scene stays the same in them, so it is the work beside it.

## What was changed after it

- **An even share of every frame.** Each of the six bakes measured its own work and began with a portion of a fixed size, so after every start of one (many a tile) the card got a portion of unknown length, and up to six portions could fall into one frame. Also, the time of a portion was counted from when the card took it in, which includes what others had given it before, so portions were made too small and the field filled slowly. Now all bakes share one pace (`RayPace`): what a ray costs is known from the bakes before, a frame hands in no more than its share, and what one takes too much the next gives back. Twelve bakes run side by side, since they no longer add up.
- **Larger textures without sending everything again.** The renderer's textures grow with the number of probes (14 times in the test's small valley), and every time all probes were sent to the card in one frame. What is there is now copied on the card.
- **Ray scenes are built in smaller pieces:** a quarter of the triangles in one frame.

## Second run (2026-12-26, commit e2616d96), only a part of it

A game was started on the same computer after 192 s, so only the default settings (1.5 ms) count.

| | first run | second run |
|---|---|---|
| While it fills | 4.06 / 16.25 / 76.89 | 2.62 / 11.66 / 19.21 |
| Until it is full | 66 s | not after 90 s |
| A hole dug every second | 4.60 / 18.20 / 26.61 | 3.44 / 6.28 / 8.95 |

The long frames were much shorter, but the field filled more slowly, and by the number of rays it should have taken a few seconds: all probes of this field need about a hundred million paths, and the card traces several hundred million a second.

The cause was how the work was spread over the card. Every probe was one thread that traced its rays one after the other, 2304 of them for its distances. A few probes then take as long as thousands: the card waits for a handful of threads, and a portion cannot be shorter than that. That was the other source of long frames too. Now a group of threads shares the rays of one probe (`csProbeDistance`, and `csPathTraceWide` for paths); the results are the same. A portion's time is also counted only from when everything before it is done, the scene's drawing included.

A run with this is still to come.
