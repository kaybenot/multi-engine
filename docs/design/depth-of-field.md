# Depth of field

The volume effect *Depth Of Field* with its two modes: *Gaussian* (two distance ranges, a soft blur) and *Bokeh* (a thin lens). Code: `me.render.universal` (`src/DepthOfField.cpp`, `shaders/dof.slang`, `dofapply.slang`, `doffocus.slang`, `lib/me_dof.slang`). The settings are `DepthOfFieldSettings`.

## What was wrong

One pass gathered 40 samples for every pixel at full resolution. On an RTX 3070 it took 2.5 ms at 2560 x 1440, in both modes, whatever the picture showed.

- **Every pixel paid for the largest blur.** The samples were spread over *Max Blur* also where nothing near was blurred. Each read the depth, went through the inverse camera matrix and read the color, at random places the texture cache has not seen.
- **Both modes were one blur.** Gaussian and Bokeh differed only in how the radius follows from the distance; both spread light evenly over a disc.
- **Grain.** The samples were turned by noise per pixel, and the effect runs after TAA: nothing averages the noise. Of a small blur only a few of the 40 samples were near enough to count, so the grain was strongest there.
- **Glints.** A rivet 50 times as bright as white either was or was not among a pixel's samples. Around it stood a big disc of white grains.
- **Things in front of the focus spilled their sharp color** over their own blur, and in focus pixels beside a blur changed.

## The design

The two layers (in front of the focus and behind it) are gathered apart at half resolution, with samples at fixed places, and put over the sharp picture.

1. **DoF Prepare** (compute): the picture at 1/2, 1/4 and 1/8 with the signed blur radius in alpha, and per tile of 16 x 16 pixels the largest radius in front and behind. Four texels become one of the layer most of them are in, never a mixture: a mean of layers would be a radius nothing has. A pixel behind the focus next to something nearer has part of that thing's color in its smooth edge, so it takes the color of the pixel on its other side.
2. **DoF Spread** (compute, one texel a tile): what is blurred in front reaches over its neighbors, so their tiles must know it.
3. **DoF Gaussian** or **DoF Bokeh** (compute, half resolution): samples on rings, 8 more on each. How many rings follows from the radius: a pixel behind the focus uses its own, the layer in front the tile's. For a radius of up to 11 pixels at most 49 samples, beyond that at most 81 (Bokeh) and 121 (Gaussian, whose disc is wider). When they lie further apart than a texel they read the smaller pictures, so a glint cannot fall between them. A tile without blur costs one read.
   - *How much a sample gives*: its light spread over its own disc, 1 / area where the disc reaches the pixel. The sum in the layer in front is how much of the pixel it covers. Behind the focus the result is divided by the weights, and a pixel hides what is further back.
   - *Where things meet* the bilinear filter would make up a texel of neither: half the color of a sharp leaf in the sun with half the radius of the wall behind it, a glow around the leaf. The same happens with a leaf a little out of focus: behind the focus two radii are of different things when one is over 1.5 times the other and a quarter texel more. Tiles near which there are different things say so, and there each sample looks at its four texels first; if they differ it counts them one by one, each with its own radius and its share. (The nearest alone, as it was, drew the large texels of the 1/4 and 1/8 pictures as steps along bright edges.) Something nearer than the pixel gives light only inside its own disc, without the soft edge a disc has otherwise.
   - *Only what is (almost) in focus is kept apart from the wall behind it.* A leaf behind the focus that is itself seen only blurred (from 2.5 pixels of radius on) blurs over the wall like everything else: a texel that holds both has the mean of their colors and the radius of the leaf, and through the leaf's disc one sees the wall as much as the leaf leaves free. Kept apart, a twig thinner than the texels was lost to the wall in the smaller pictures and stayed sharp in the last pass: pixel-sharp twigs between blurred leaves.
   - *What something blurred in front hides* is not in the picture; the mean of what is around it stands in for it.
   - *Bokeh* spreads evenly (a disc), *Gaussian* as (1 - r^2)^2 over a disc 1.25 times as wide (as smooth as a Gaussian, and it ends).
4. **Depth Of Field** (full resolution): the sharp picture, over it the layer behind by the pixel's own radius, over that the layer in front by its coverage. The layer behind keeps its radius in alpha, and a pixel takes of its four texels only those of the same thing: the edge of a leaf is not the coarse one of the half resolution. Where none is, on a twig thinner than a texel, the sharp picture stays. From half a pixel to two and a half pixels of radius the picture goes over from sharp to blurred.

**Glints.** The blurred images hold colors compressed by c / (1 + max(c) / limit), released at the end. An even surface comes out as it was, however bright; a spot counts at most as `limit` times white in an average. The limit is 4 for Gaussian (a glint becomes a faint haze) and 64 for Bokeh (it becomes a disc, as in a photograph, but one pixel of a reflected sun does not cover the picture).

**Edges.** The picture has smooth edges, the depth buffer has steps, and with TAA it moves by part of a pixel every frame while the picture stands still. A choice between leaf and wall by the depth alone makes the smooth edge jagged and lets thin twigs flicker. So where a pixel and its four neighbors show things of clearly different blur, the last pass takes from the *picture* how much of the pixel is the leaf: where its color lies between those of the pixels to both sides (on the wall's side one or two pixels away, whichever explains the color better). Leaf and wall are blurred apart and put together again by that share. A color that is not between them (a stripe of the leaf's own texture) says nothing, there the depth decides; a pixel that shows more of a twig than the one beside it is the twig, whatever its depth (when its color goes on in the direction from wall to leaf: a dark joint between bricks is not a twig). A pixel beside something blurred in front of the focus is blurred with it.

## The automatic focus

A fixed focus distance fits a cutscene. In a game people look at things at 1 m and at 30 m, and with the focus always at 6 m one sees either no blur or a blurred thing in the middle of the picture. With *Focus: Middle Of The Picture* the focus follows what is there.

**DoF Focus** (compute, one group) reads the distance at 32 points of a disc in the middle, its radius 5 % of the picture's height, and copies them to the CPU, which has them two frames later. The nearest thing that covers a third of them counts: always a thing, never a place between two of them, the front of a tree and not the wall one sees through its leaves (the median took a place in the middle of the crown, with the leaves in front blurred), and not the twig that crosses the picture. The focus goes there smoothly (*Focus Speed*), in 1 / distance, as the ring of a lens turns: from 1 m to 2 m is as far as from 2 m to the horizon. After a cut it is there at once.

Both modes then blur as a thin lens does, by *Aperture* and *Focal Length*: the four ranges of Gaussian are distances from the camera and mean nothing to a focus that moves. For a blur one clearly sees in a room take about f/1.8 and 75 mm with *Max Blur* 16; f/2.8 and 50 mm gives a radius of only 3 pixels at 1080p.

On the quality level Low the effect is off; `GraphicsSettings.DepthOfField` (C#) turns it on or off for a player whatever the level says.

`render_tests --gpu <out> --focus-only` checks the focus in the hall of the motion blur test: on the box at 4.55 m in the middle, within a second and a half on the wall at 15 m once the camera has turned to it, without a step, and at once after a cut. There the Bokeh mode is also compared with the mean of 96 pictures taken from points all over the lens (75 mm, f/1.8, 960 x 540): 2.9 of 255 steps off with MSAA, 3.0 with TAA, 3.3 with SMAA; without blur 9.0.

## Measured against a lens

`render_tests --gpu <out> --dof-only` draws a scene of cards at fixed distances. What a lens makes of it is known exactly (each point of the lens sees every card moved by its blur radius), so its average over 256 points is the reference. Numbers are differences of the finished picture, of 255 steps (root mean square), 960 x 540; *grain* is the mean difference of a pixel from its neighbors around a rivet 50 times as bright as white; *in focus* is how much sharp things changed; *jitter* how far two frames of TAA are apart.

| | before | now |
|---|---|---|
| Gaussian, blur of 8 / 24 pixels: from a lens | 5.7 / 8.8 | 4.0 / 5.0 |
| Bokeh, 8 / 24 pixels: from a lens | 7.8 / 12.4 | 4.4 / 5.5 |
| leaves in the sun strongly blurred in front of the focus, Gaussian / Bokeh | not measured | 5.9 / 6.5 (9.0 / 6.7 with the nearest texel alone) |
| the same behind the focus, before a wall further on | not measured | 8.9 / 6.7 (17.1 / 10.1 when leaf and wall were kept apart) |
| Bokeh, depth buffer of 2/3 the size (an upscaler) | 8.6 | 4.7 |
| Gaussian / Bokeh, 8 pixels: beside a leaf in the sun (6 times as bright as white), in focus | not measured | 3.0 / 2.6 |
| the same, the leaf blurred by 1.3 pixels | not measured | 2.5 / 2.6 |
| Gaussian: grain at a rivet, 8 / 24 pixels | 18 % / 87 % | 0.4 % / 0.1 % |
| Bokeh: grain at a rivet, 8 / 24 pixels | 18 % / 175 % | 5.9 % / 1.6 % |
| in focus, worst case | 3.6 | 0.07 |
| jitter, Gaussian 8 / Bokeh 8 | 1.3 / 0.4 | 0.5 / 0.5 |
| jitter on the edges of a leaf in the sun, worst case (leaves 1 and 3 pixels wide) | not measured | 3.6 |

Rivets in the Gaussian mode are left out of the comparison with the lens: they are dimmer on purpose.

The cost on an RTX 3070 (the photorealistic demo, one view, 2560 x 1440, quality High, *Max Blur* 8), all four passes together:

| | before | now |
|---|---|---|
| Gaussian (blur from 8 m, full at 20 m; in front 0.5 to 2.5 m) | 2.53 ms with the default ranges | 0.48 ms |
| Bokeh (focus 6 m, f/2.8, 50 mm) | 2.58 ms | 0.56 ms |

Of that *DoF Prepare* takes 0.24 ms, the gather 0.10 (Gaussian) or 0.13 ms (Bokeh), the last pass 0.14 or 0.18 ms, *DoF Spread* next to nothing. Measured before the last pass took the share of a leaf from the picture (see Edges) and before the gather counted the texels at edges one by one, with twice the samples for Gaussian. `render_bench --scene interior --size 2560x1440 --no-images --dof 1` (or `2`) shows the passes one by one. The gather takes at most 49 samples (*Max Blur* 8 at 1440p) for a quarter of the pixels, where the old pass read 80 for each of them.

## Limits

- A thing in front of the focus smaller than two pixels is lost in the half resolution; a sharp one is not, it comes from the full picture.
- What stands behind a blurred edge in front is made up from its surroundings.
- Transparent things have no depth: they are blurred like what is behind them.
