# Light inside things that move

Status: works (package `me.livelight` and the renderer, package ABI 126). Tried in the cloud on a CPU driver, not yet on a graphics card.

## 1. The fault

The Road, a game in which one drives a car: while it drives, light falls into the cabin and flashes, until the cabin is as bright as the day outside. With every way of global illumination.

`livelight_tests --only cabin` shows it: the camera in a car that passes houses at 22 m/s, by day in the sun and at night past lamps. What it measures is how much blocks of the cabin's inside change against the frames before and after ("flicker"), and how far the light is from that of the same car standing there.

## 2. The causes

**Light was kept at places in the world.** The surface cache keeps light on patches, ray traced light at places, both in a grid of cells that stands still; screen space asks a grid of probes around the camera. At 22 m/s a dashboard goes through a cell of 0.25 m in less than a frame. Every frame it asked another place, which had last belonged to the road, a seat or nothing. The probes of screen space average over seconds: most of that time they stood under the open sky, so the cabin had the light of the street.

**The renderer did not know what moves.** It looked for objects that moved only when temporal anti-aliasing, motion blur or frame generation asked. Without those, all of a moving car counted as still for the light that is worked out over many frames. And the far shadow cascades, which are drawn in turns, kept the car where it was one or two frames ago: every third frame the sun shone past the roof. (With temporal anti-aliasing a cascade that holds something moving was drawn anew already.)

## 3. What it does now

**Carriers** (`LiveCarriers`). Bodies that move as one, a car with its seats, doors and wheel, carry a space of their own. They are found by their motion since the last frame, so a game marks nothing. Up to eight at a time, those that look largest. A place, a patch and what a ray finds on such a body are in that space: the key of its cell, its position and its normal. Directions light comes from stay the world's, so a car that turns has the sun on its other side.

- A carrier's space begins as the world's: at that moment what is known about its surfaces is still true, and is taken over.
- What goes farther in a frame than twice its size and 100 m/s did not drive there but was put there: it leaves its carrier. In the first frame after a camera cut nothing begins one. Without this the walls of a scene that replaces another, with the same entity numbers, became carriers that lay inside one another, and a dark room flickered by 60 % for as long as they stood.
- A car that stops keeps its space until another needs the place, so nothing changes hands when it halts.
- What moves, its places are never at rest: around them everything changes.
- A pixel belongs to a carrier when it lies in its bounds and moves as it does. The road seen between the wheels stays the world's.

**A level of probes that rides along** (`MEFrame::lightMemoryHome`). The memory of light of screen space ([ssgi.md](ssgi.md#26-light-that-is-not-in-the-picture)) has a fourth level for the carrier the camera is in, or no more than 4 m from. Its probes stand 0.5 m apart, move and turn with it, and light only what is in its bounds. Only those in it and right beside its walls send rays, every other frame: a car has about 200, against 12,288 of the other levels. The extension that traces says what the camera rides in (`RendererExtension::tracedHome`).

**Motion is always known** where light found over many frames or staggered cascades need it. This costs a comparison of each object's transform with the last frame's.

## 4. Results

The cabin by day, on a CPU driver at 320 x 180:

| method | flicker a frame before | now | against the same car standing, before | now |
|---|---|---|---|---|
| surface cache, no anti-aliasing | 13.9 % | 0.2 % | 21.8 % | 3.4 % |
| surface cache, TAA | 0.7 % | 0.2 % | 19.3 % | 4.7 % |
| surface cache without ray tracing units, TAA | | 0.2 % | | 3.4 % |
| ray traced, TAA | | 0.2 % | | 2.5 % |
| screen space, TAA | 0.4 % | 0.4 % | 162 % | 14 % |

(Empty: not measured before the change.) The tests have limits for the columns "now". At night the lamps the car passes light it up themselves, and the picture changes as much as without global illumination.

## 5. Limits

- In the first third of a second of a car that is at full speed at once, screen space still shows some of the world's light. One that sets off has no such moment.
- A car that was put somewhere and has not driven yet has the light of the world's probes. With screen space that is up to a quarter off, and it changes when the car sets off.
- Things in a car that move on their own (a hand, the steering wheel) are lit by its probes, but their surfaces keep no light in its space.
- Lamps without shadows shine through a car's roof as through everything. That is the lamp's setting.
- What it costs on a graphics card is not measured.
