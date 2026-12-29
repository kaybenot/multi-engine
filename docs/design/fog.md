# Fog takes the light of its place

`Fog.cpp`, `fog.slang`, `fogapply.slang`, `lib/me_fog.slang`, `lib/me_lighting.slang` (`meAirLight`). Test: `render_tests --gpu <prefix> --fog-only`.

## The fault

In the photorealistic demo (Intel's Sponza) simple and volumetric fog looked the same: a gray veil over the whole picture, thickest in the dark arcades, with no beams to be seen, though the air was as clear as on a fine day (Attenuation Distance 2500 m).

The fog's surroundings were always the open sky. That is right in a field and wrong under a roof. A wall in the arcade shows about 1/900 of the light of the sunlit wall across the courtyard. Of the sky's light 20 m of clear air scatter a little under 1 %, and that is as bright as the wall behind it. The exposure is set for the dark wall, so the veil fills the picture. The sun's beams were there in the volumetric fog, but lay in air that was gray already. Light probes would have told the volumetric fog better; the map had none, and the simple fog never asked them.

## What others do

- Unity's HDRP lights volumetric fog with its probe volumes, or with the sky's ambient probe where there are none (the *GI Dimmer* of its Fog override scales either).
- Unreal's Lumen also works out global illumination for translucent surfaces and volumetric fog, at a lower quality than for opaque ones.

The engine has the same two sources: light probes, and the grid that a live GI method fills for transparent surfaces ([ssgi.md, section 24](ssgi.md)).

## What was built

**One question for all fog**: `meAirLight(position)` returns the average light in the air there and how open the place is to the sky (0..1). Light probes come first, then the GI's grid, then the sky for what is left.

- *Volumetric fog* takes the average light, in every cell.
- *Simple fog* keeps its color, the sky in the direction of the view, and multiplies it with the openness, in 8 steps along the ray (4 on transparent surfaces). Without probes and GI it is one step, as before. A constant color stays as it was set.

**How open a place is.** The first attempt compared the average light in a cell with the sky's average. In the open that made dark clouds around dark houses: the grid knows what is on the screen, and a dark house far away counted as if it were all around. Now each place on the screen says how much of the light it would get in the open its surface *receives*. A dark house in a field receives all of it, a white wall in a cellar nothing.

**No sun through walls.** A cell of the grid near a wall reached through it, and the sunlight outside showed as stripes on the inside. The fog's passes now run after the opaque objects and know the depth: light is only taken from places the camera sees. A cell just behind a surface takes the air in front of it, because cells are blended. (For cells farther behind see [Lanterns](#lanterns).)

**Edges of beams.** The sun's shadow is taken at four places of a cell, others every frame, and the history is read at the cell's middle, not at the place that moves. When the sun changes by more than four times in one frame (day to night, a cut), the history is dropped: it would show the beams of a sun that is gone.

## Measured (software renderer, the test's scenes)

Light of a pixel, 1 = white.

| | clear | simple | volumetric |
|---|--:|--:|--:|
| Dark hall, the wall 23 m away (Attenuation Distance 300 m) | 0.030 | 0.035 | 0.034 |
| The same without a GI grid or probes (Compat tier) | 0.030 | 1.0 | 1.0 |
| Where the sun comes through the window | 0.014 | 0.019 | 0.155 |
| In the open, a house 190 m away (400 m) | 0.025 | 0.073 (0.084 before) | 0.091 |

A still camera: the fog adds at most 3 of 255 to how much a pixel changes from frame to frame (10 without fog, the noise of screen-space GI).

## Lanterns

A game at night, two lanterns in its haze: soft bright patches hung in the air around them, and walking past one drew a wide streak of light out of it, across the picture. Two faults (2026-12-28).

**The streak: hidden cells kept the lantern's light.** A cell behind a surface used to take its light from the place just in front of that surface, however far behind it was. For a lantern that meant every cell behind it, down to the end of the grid, was lit like the air at its glass. Nobody sees those cells, until the camera moves: they are far away and hardly move in the picture while the lantern does, so they come out from behind it and show the light they kept (nine tenths of it per frame). Turning the camera uncovers nothing, so it left no streak. Now a hidden cell takes

1. the air at its own distance in the column beside it, when the camera sees that far there (the edge of a post, a wall that runs away from the camera);
2. else, when the surface is within the cell before it, the air in front of the surface (nothing comes through walls);
3. else its own place: not seen now, and right when it comes into view.

The bright rim, one cell wide, that the lantern had at rest came from the same cells and is gone too. What is left is the glow the lamp really has in that air; bloom adds the rest as before.

**A lamp in the cell.** The light of a point grows with the square of the nearness, and a cell is long (0.8 m at 5 m) and thin. One place in it, another every frame, made it a hundred times brighter in one frame than in the next. Now the average along the cell's piece of the view ray is worked out exactly, and the cone, pattern and shadow of the lamp are asked at a place chosen by how much light comes from there (equi-angular sampling, Kulla and Fajardo 2012). The same number of shadow lookups as before.

**The patches** were not the fog's: they came from the GI's light in the air ([ssgi.md, section 32](ssgi.md)).

Test: `render_tests --gpu <prefix> --lanterns-only`: the same place reached by a cut, by turning and by walking, and squares of 12 pixels compared (1 = white, the sky is 0.08).

| | before | now |
|---|--:|--:|
| Walking, against the picture at rest | 0.858 | 0.003 |
| Turning, against the picture at rest | 0.013 | 0.002 |
| Brightest spot in the air, at rest (0.004 without GI: the lamp's glow) | 0.017 | 0.004 |
| Brightest spot on a pane in front of the camera | 0.174 | 0.0004 |

## Lights that move

Driving at night through that haze, two bright streaks flew into the car, only while it moved (2026-12-28): the air the headlights lit a moment ago. The history of the fog is looked up at the same place in the world, and the driver's seat is where the beams were some frames before. At 60 km/h the car moves 0.28 m per frame, and nine tenths of the light stay for the next one. The glow in front of the car was smeared by the same.

**Light belongs to its lamp.** `Fog::record` keeps every light as it was in the last frame. When one has moved, turned or changed, the shader gets the former ones (behind the local fog volumes in their buffer: no further binding, a browser has few), and a cell has two histories:

- the light of lamps that moved is looked up where the cell was *beside those lamps*. For the driver that is the same cell as before, as steady as in a parked car;
- everything else at the same place in the world, times how much the lights there have changed (without shadows, along the middle of the cell). Behind a headlight almost nothing is left. Where the light changes many times over in one frame, the frame alone counts.

The two are mixed by how much of the cell's light can be the moving lamps' at most. (With what they bring to the middle of the cell instead, cells they only shine into at a corner had no history, and light patches flickered at the edge of the bonnet.)

**A limit from physics.** Air cannot hold more light than all lights would bring there now with nothing in the way. The history is cut there: that also ends what the grid's blending carries along, and the light of a lamp that was switched off or destroyed.

With lights that stand still nothing is different, and the second lookup is not made. A game without a moving light pays only for the limit.

Considered: limiting the history to the cells around (needs another pass, and the noise of one frame would cut beams of the sun), carrying it along with bodies as the light in a car is ([moving-light.md](moving-light.md): only with a package that knows them, and the fog runs without global illumination), and no history for lamps at all (their shadows would be grainy).

**How strongly fog shows a light** is up to each one: `fogIntensity` (package ABI 127), 1 by default. A light in the air behind a car that stands for both its rear lamps drew a red point there. 0 would take the glow from the lamps altogether, so it is a number, not a switch. In the shaders it is the fraction of the light's type (`meLightInFog`).

Test: also `--lanterns-only` (`driving_fog_test.inl`): the driver's view parked and at four speeds, a car that drives by, a lamp at half strength. Squares of 20 pixels, the largest difference from the parked car:

| | before | now |
|---|--:|--:|
| Inside the car (0.0007 parked) at 2 / 8 / 17 / 40 m/s | 0.016 / 0.091 / 0.116 / 0.137 | 0.0000 at all of them |
| The glow outside (0.38 parked) at 2 / 8 / 17 / 40 m/s | 0.039 / 0.079 / 0.119 / 0.175 | 0.008 / 0.001 / 0.009 / 0.001 |

## Cells nobody sees

The dearest pass of the volumetric fog is the one that lights its grid (`csInject`): at High and 1440p 320 x 180 x 64 cells, each with its lamps, their shadows and the light of its place. On an RTX 3070 that is 1.5 to 1.7 ms of a frame of 8 to 9 ms in a game's night (2026-12-29), more than its reflections, ambient occlusion and anti-aliasing each. Yet at least half of the cells lie behind walls and under the ground; from a driver's seat nearly all of them do.

They cannot be left out: when the camera moves they come into view, and without a history they would show the noise of a single frame. But they need not be new in every frame. A cell is **deep** when it begins behind everything the camera sees in its column and in the four beside it, and the cell before it is hidden there too, so that no pixel's fog is blended with it. Deep cells are worked out in every other frame, in between they keep their history, looked up at the same place in the world as always. The frame's own share is then twice as large (0.9 squared of the history stays), so they settle as fast as before.

- **Whole groups take turns**, 8 x 8 cells of a slice in a checkerboard: a group waits for its slowest cell, single cells would save little.
- **The turns swap every 16 frames**, because the places in a cell repeat after 16 (Halton): each cell gets every one of them.
- Without a depth of this frame (cameras for render textures without a prepass) or without a history every cell is worked out.
- A hidden cell's shadow of the sun is looked up after that choice, not before.

What is seen is computed as before, in every frame.

Considered: a longer rest (every fourth frame: what comes out from behind a corner would be up to four frames old, and its history has to be thrown away at each change of light), a list of cells to work out with an indirect dispatch (the light clusters are the same for a whole group, and the groups that rest cost next to nothing already), and half the slices (visible in beams of light).

## Limits

- The shadows of things that move still leave some of their last frames in the fog.
- A light that moves while others do too in the same air, each its own way, is looked up between them.
- The Compat tier and browsers have no GI grid: only light probes light their fog.
- The grid knows what is on the screen. The air of a room whose walls are out of the picture falls back to the sky.
- Lightmaps alone do not light the air: bake light probes with them.
- The simple fog does not get brighter than the sky's: lamps show in the volumetric fog only.
