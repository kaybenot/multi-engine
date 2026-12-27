# Motion blur

The volume effect *Motion Blur*: what moves is blurred along its way, as on a film whose shutter stays open for a while. Code: `me.render.universal` (`src/MotionBlur.cpp`, `shaders/motionblur.slang`, `motionblurapply.slang`, `lib/me_motionblur.slang`). The settings are `MotionBlurSettings`.

## What was wrong

- **It depended on the frame rate.** The blur was as long as half the movement of *one frame*. At 30 frames a second that is a film's blur; at 144 a turn of the camera that moves the picture by 1000 pixels a second gave 3 pixels: nothing one sees. A game that runs well had no motion blur.
- **Without TAA only the camera counted.** Motion vectors of objects were drawn for TAA alone. With MSAA, SMAA or no anti-aliasing a thing that ran past a still camera stayed sharp.
- **A pixel only looked along its own way.** Something that moves was blurred inside its outline and ended there with a sharp edge; its surroundings, which stand still, took nothing from it.
- **On the quality level Low it is off**, and a game could not turn it on for a player who wants it.

## The design

**How long the shutter is open** no longer depends on the game's frame rate: *Intensity* / *Made For (FPS)*, by default a part of a frame of 30 a second. An intensity of 0.5 is what film cameras do (a shutter of 180 degrees): 1/60 s. At 300 frames a second that is the way of five frames, at 30 half of one. *Made For* 0 takes the game's own frame rate, as before.

**The way of a pixel** has two parts.

- *The camera's* comes from its matrices: where the point was when the shutter opened. The renderer keeps the matrices of as many frames as the shutter is open (`Target::pastViews`). One frame's movement made five times longer would jump with every uneven step of a mouse.
- *An object's own* is its motion vector of the last frame, as long as the shutter is open. A pixel counts as moving by itself when its motion vector is not the camera's.

Motion vectors of moving objects are now drawn whenever something needs them, with every anti-aliasing. With MSAA they are tested against the resolved depth, with a small depth bias.

**The passes**

1. **Blur Velocity** (compute): the way of every pixel and its distance; per tile of 16 x 16 pixels the longest way. *Max Blur* cuts it.
2. **Blur Spread** (compute, one texel a tile): the longest way that reaches into a tile. What moves is smeared over tiles in which nothing does.
3. **Motion Blur** (full resolution): samples to both sides along the way, one for each pixel of it up to 32 a side. Where nothing moves the pass costs one read.

**Which samples count** (after McGuire, Guertin and Jimenez, with the two parts gathered apart):

- A surface nearer than the pixel passes over it as far as that surface moves.
- Over a surface further away the pixel's own surface moves, as far as the pixel itself moves; what is on the surface itself moves with it.
- Where the pixel moves another way than what dominates its tile (a box that runs past while the camera turns), its own way and the dominant one are gathered one after the other: the first with what is not nearer, the second with only what is. One gather over a mixture of both ways smears still walls beside something fast.
- At the edge of something that moves, one side shows what is behind it and the other does not. What is hidden is taken to be like what is seen on the other side.

- **Between leaves** most of a pixel's way is hidden by things nearer than it, which its own gather leaves out. What it does see of its way stands for the rest. (It used to be filled up with the sharp pixel, which left sharp crumbs of twigs and leaves all over a tree one walks past.)
- **Smooth edges.** With TAA, an upscaler or MSAA a pixel of the wall beside a twig has some of the twig's color, but the depth buffer calls it wall. When the camera walks past, the twig is smeared over many pixels, the wall hardly moves, and that share stayed behind: a sharp dotted outline of every twig inside its own blur. *Blur Velocity* finds these pixels (something nearer that moves another way, across the edge, one or two texels away; the pixel's color lies between its color and the wall's) and notes from where further on the wall's color is taken instead.

The samples begin at a place that differs from pixel to pixel; the tile is looked up a little beside the pixel, or its borders would be lines in the picture.

**Players.** `GraphicsSettings.MotionBlur` (C#) turns it on or off whatever the quality level says. Offer it: some people get sick of motion blur.

## Measured against an open shutter

`render_tests --gpu <out> --motion-blur-only` draws a hall with columns, a wall of bricks and a box. The reference is the mean of 48 sharp pictures taken one after the other while the shutter is open. Numbers are differences of the finished picture, of 255 steps (root mean square), 960 x 540, intensity 0.5.

| | no blur | 30 / 60 / 144 / 300 frames a second | MSAA 4x | SMAA | TAA | TAA, 2/3 of the size | deferred |
|---|---|---|---|---|---|---|---|
| the camera turns, 120 degrees a second | 13.7 | 2.1 / 2.1 / 2.1 / 2.1 | 2.4 | 2.1 | 3.3 | 4.0 | 2.1 |
| the camera walks, 4 m a second | 5.1 | 3.3 / 3.3 / 3.3 / 3.3 | 3.7 | 4.1 | 5.6 | 6.3 | 3.3 |
| the box moves, 5 m a second | 1.9 | 0.6 / 0.6 / 0.6 / 0.6 | 5.2 | 3.9 | 6.0 | 7.4 | 0.6 |
| the camera follows the box | 7.6 | 2.1 / 2.1 / 2.1 / 2.1 | 3.6 | 2.7 | 4.5 | 5.5 | 2.1 |
| the camera turns against the box | 12.3 | 2.4 / 2.3 / 2.3 / 2.3 | 2.5 | 2.4 | 3.5 | 4.2 | 2.3 |
| the camera moves sideways past twigs, 4 m a second | 6.4 | 3.5 / 3.5 / 3.5 / 3.5 | 1.9 | 3.5 | 3.1 | 4.0 | 3.5 |
| the camera moves sideways past a crown of 2400 twigs and leaves, 9 m a second | 13.1 | 5.3 / 5.3 / 5.3 / 5.3 | 3.6 | 5.2 | 4.8 | 5.8 | 5.3 |

The reference of the last two is made with MSAA. There the test also counts the pixels that stand out as thin upright lines where the open shutter sees none: with TAA 364 (1399 before the wall got its own color back), upscaled 426 (1369), MSAA 515 (725). In the crown 1487 with TAA (3244 when what is partly hidden stayed sharp), upscaled 1135 (2268), MSAA 1281 (4955).

With anti-aliasing the numbers also hold what it does to edges that stand still: the sharp pictures of the reference have none. The grain (how much a pixel differs from its neighbors where the reference is smooth) is under 0.7 of 255 steps, of which the dither of the 8 bit picture is a part. A picture in which nothing moves, or the first one after a cut, is the same as without the effect.

The cost on a graphics card is not measured yet: `render_bench` with a moving camera shows the three passes one by one.

## Limits

- What something hides while it moves is made up from the other side.
- Transparent things have no motion vectors: they are blurred like what is behind them.
- An object's way is a straight line, its last step made as long as the shutter is open: the spokes of a fast wheel become short lines, not arcs.
