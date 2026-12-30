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

## Lamps that come and go

A bright ball of fog with a sharp edge and rings around a building, in the colour of a car's headlights (The Road, engine 0.11.1, 2026-12-30). Reproduced in a test: a dark room, headlights in front of its window, and a weak bulb that is switched on. In that frame the ball of the bulb's range filled with the headlights' light, as if they had no walls in their way.

The history beside a lamp ("Light belongs to its lamp" above) was multiplied by how many times as strong *the lamp* is now, although the light in that history is everybody's. A lamp that was not there before is infinitely many times as strong, so whatever trace of the headlights the air held was cut only at the limit, which knows no shadows. Now:

- the history is multiplied by how many times as much *all the light in the cell* is, with the lamp as strong as now against as strong as before, and counts less the more that is (as at the same place in the world);
- only a lamp that was there and has moved or turned has a place of its own in the last frame. One that was switched on, off or dimmed is a change at the same place in the world.

**A lamp made anew is the same lamp.** What kept the ball there in the game: beside one part of its road (where a key it makes from a place's coordinates is negative) The Road destroyed the lamps of a building and made them again in every frame. Every frame they were new lamps, and the history grew by them until it reached the limit. While the camera turned, the strip that had just come into view had no history and was right, with a hard edge to the rest. Now a lamp that comes within 0.25 m of where another of its type has gone since the last frame takes over what that one was.

**A moving lamp brings its own light and no more.** The history beside a lamp is everybody's light, also when the lamp has moved far from it: a torch turns with the camera, and the place beside it held the beam of the headlights in the window it had just passed. So a trace of that beam went across the room with the torch. The history beside the moving lamps now counts only as far as what they can bring at most is of what it holds; the rest is taken at the same place in the world.

Test: `--lanterns-only` (`lamp_room_fog_test.inl`). The most a square of 20 pixels is brighter than the same picture without a history (1 = white):

| | before | now |
|---|--:|--:|
| At rest / the car shakes | 0.010 / 0.011 | 0.010 / 0.011 |
| A bulb is switched on / blinks | 0.397 / 0.314 | 0.009 / 0.011 |
| A bulb is made anew every frame | 0.414 | 0.011 |
| A bulb grows by 8 % a frame | 0.011 | 0.011 |
| The headlights are switched on | 0.623 | 0.025 |
| The camera turns / and the lamps shake and grow | 0.017 / 0.015 | 0.017 / 0.015 |
| It turns with a torch, to the left / to the right | 0.070 / 0.055 | 0.016 / 0.021 |

What stays: a cell that has just come into view has one sample where its neighbours have the average of many. Next to headlights shining into the camera that is a faint edge for some frames.

**Each view has its own lamps of the last frame.** All cameras of a frame wrote them to the same buffer, and the GPU read what the last one had written: a car's mirror, drawn before the screen, compared its lamps with those of the screen. Now every view of a frame has a buffer (the local fog volumes are in it too). The fog of a mirror in the test changed by 0.067 from one frame to the next, now by 0.009, as without a second camera.

## Far trees

By day, looking at a wood far away through a narrow lens (The Road, 2026-12-30): dark patches with straight edges stood in the sky around the trees, and jumped while the camera turned. The sky itself is fog there, so the patches were places the fog took for closed ones. Two faults of the grid's openness (`csSsgiVolume`), with every GI method:

- **A few trees counted as all that is around the air.** The openness was the average of what the nearest surfaces receive, and trees receive little: they shade each other. A wood takes up a small part of what the air above it sees, the rest is sky. Now the surfaces close a cell only as far as they are around it, by their solid angle. In the distance the picture shows what is around a cell, and about 3 steradians of it have to be surfaces. Near the camera it does not (the walls beside a cell are outside the picture), and a few surfaces do, as before. In between it goes by how large the picture is at the cell's distance, so a narrow lens counts as near for longer.
- **A field under the open sky read 0.8**, and the edge between that and the 1 of cells without surfaces was a line across the sky. Values from about 0.7 now count as open, dark ones stay as they were.

Test: `render_tests --gpu <prefix> --fog-only` (`far_trees_fog_test.inl`): the light of the sky beside the trees against the same picture without GI, while the camera turns by 0.3 degrees a step. Screen-space GI:

| | least light before | now | largest change in a step before | now |
|---|--:|--:|--:|--:|
| Simple, Attenuation Distance 1300 m | 0.81 | 0.98 | 0.120 | 0.005 |
| Simple, 300 m | 0.80 | 0.93 | 0.065 | 0.020 |
| Volumetric, 300 m | 0.78 | 0.95 | 0.051 | 0.004 |
| Volumetric, 70 m | 0.71 | 0.90 | 0.018 | 0.009 |

The surface cache at its lowest level gives nearly the same (now 0.98, 0.91, 0.94 and 0.87, steps up to 0.013). Closed places stay clear: the dark hall reads as before (0.0343 simple, 0.0373 volumetric), through a narrow lens 0.064 instead of 0.058 (0.037 without fog, about 1 with the open sky's), a hall 68 m long 0.048 instead of 0.047.

## Limits

- The shadows of things that move still leave some of their last frames in the fog.
- A light that moves while others do too in the same air, each its own way, is looked up between them.
- The Compat tier and browsers have no GI grid: only light probes light their fog.
- The grid knows what is on the screen. The air of a room whose walls are out of the picture falls back to the sky.
- Beside far trees the sky still loses some of its light in thick fog (up to a tenth, the table above), evenly and without edges.
- Lightmaps alone do not light the air: bake light probes with them.
- The simple fog does not get brighter than the sky's: lamps show in the volumetric fog only.

## Tried and dropped: cells nobody sees in every other frame

At least half of the grid lies behind walls and under the ground, and lighting the grid is the dearest effect of a night at High (1.5 to 1.7 ms at 1440p on an RTX 3070, 2026-12-29). Working those cells out in every other frame, a group of 8 x 8 at a time, gave the same picture, but only 0.1 ms: hidden cells are cheap already, the time goes into the ones in sight.
