# One curve for the whole engine

Values that change along something (time, distance, a particle's life) were drawn and stored in a different way by every system: animation clips had keys with tangents, the VFX Graph pairs in a text with a switch between smooth and linear, the Terrain Graph points with straight lines, Audio Designer three kinds of its own. A game's own component had none of them. Curves in space were two more: `Spline` in me.physics and the points of terrain roads.

## Decision

- **Two types, not one.** A curve of values (time to value, `me::Curve`) and a curve in space (a position and a direction along a length, `Spline`) look alike and are used differently: one is read with a time and must never turn back on its axis, the other is walked along in metres. Each gets one type and one editor.
- **The data and the editor are shared, not necessarily the playback.** A clip samples compressed curves, an effect compiles them into its shader, a graph evaluates millions of samples. They all start from `me::Curve`.
- Simple choices from a list (a fade that is linear or smooth) stay choices. They need no editor.

## Stage 1: the curve of values

`me/core/Curve.h` is what animation clips had, moved to the core and given ends:

- Keys: time, value, tangents (Clamped, Auto, Free, Broken), how far their handles reach (weights), and how the curve goes on from the key: Constant, Linear, Cubic. A cubic segment is a Bézier curve with the handles as its inner points.
- What the curve does before its first and after its last key: Hold, Loop, PingPong, Extend.
- JSON is `[[x, y], ...]` when every segment is straight, which is easy to write by hand and what the Terrain Graph had. Otherwise keys are objects, wrapped with `before` / `after` when the ends do not just hold.

### Curves in components

A component is plain memory of a fixed size and a curve has any number of keys. Considered:

1. *A fixed number of keys in the component* (as `Spline` has 32 points). A limit on games, and 28 bytes per key in every entity whether used or not.
2. *A curve as an asset*, with the component holding its id. Good for sharing, clumsy for "damage over distance" of one gun: a file for each.
3. *A number that stands for the curve* (chosen). `FieldKind::Curve` is 8 bytes, `CurveId`; a table in the process holds the keys. The number is a hash of the content, so equal curves have equal numbers, comparing and copying a component stays a comparison and a copy of memory, and undo, prefab overrides, prediction and change detection work without knowing about curves.

Consequences:

- A curve never changes. Assigning a field another curve is how it changes, so there is no way to change a curve that another entity shares.
- The table is never emptied: memory of components is copied in too many places (snapshots, undo, histories) to count references. A curve takes a few hundred bytes. Dragging a key in the editor makes one per frame, which is nothing next to the scene; a game that makes thousands of different curves per second would grow, and the documentation says so.
- Numbers mean something only in their process. Scenes, saved games and the network carry the keys: a changed curve is sent once, whole.
- The hash leaves out tangents that follow from the keys, because they may differ in the last bit between compilers.
- Not allowed in messages and inside other structs of a component: those are copied to and from C# as raw bytes. The generator says so.

C# has `MultiEngine.Curve`, a readonly struct of the same 8 bytes. It evaluates in C# on a copy of the keys, so reading a curve is not a call into the engine. `tests/curves.json` holds curves with their values, written by the C++ test; both sides are compared with it.

### The editor

`ui::curveField` (a small plot that opens the editor) and `ui::curveEdit` (`me/editor/CurveField.h`) work on a `me::Curve` and stand on the `CurveView` of the Animation window. The inspector, the VFX Graph, the Terrain Graph and the Audio Designer use them; editor libraries of packages can too.

### Systems moved

| System | Before | Files |
|---|---|---|
| Animation clips | `anim::Curve` | the same; the names in `me::anim` are now other names of the core's types |
| VFX Graph | `0:0, 0.3:1` and an *Interpolation* option | pairs stay what they are (they ease in and out); a graph with *Linear* gets straight lines when it is loaded; anything else is stored as JSON. The shader code of old graphs does not change |
| Terrain Graph | `[[x, y], ...]`, straight lines | the same; a curve without keys still leaves values as they are |

A handle that reaches further than a third has no short formula in a shader (time is a cubic too), so the VFX Graph writes such a segment as 12 plain ones.

## Stage 2: curves in space

`Spline` moved from me.physics to the core (`me/world/Spline.h`) under the same name, with the same first fields, so scenes and games read it as before. Nothing about it needed Jolt.

- **Kinds.** Every kind only says which cubic piece goes between two points: centripetal Catmull-Rom (the default, what it was), Bézier, uniform cubic B-spline, straight, uniform Catmull-Rom (the roads'). `SplineCurve` measures the pieces in meters as before, so joints, `Splines` in C# and the scene view do not know the kind.
- **Handles** are a second list in the component (`in`, `out`, mode for each point). A point whose mode is Auto has the tangents of the default kind, so switching a curve to Bézier changes nothing until a handle is dragged. Considered: control points in the one list, three per point (as SVG has them). Every reader of points would have to know the kind, and 32 points would become 10.
- **Size.** The component grew from 528 to 1428 bytes. On the wire, raw fields longer than 32 bytes now go without the zeros at their end, so three points take about 110 bytes with handles where they took over 500 without.
- **Corners** (straight pieces, free handles): the samples lie at most 5 cm apart there, so the curve and its direction turn within that length. A body on a joint needs a direction everywhere.
- **Splitting.** A new point on a Bézier piece with handles of its own keeps the shape (de Casteljau).
- A world keeps the measured curves (`World::splines()`), so C# works without the physics package.
- The editor's part is an `EditorPackage` object that the editor itself adds (`SplineEditor`), not a second set of hooks. Handles in the scene view are `ScenePoints` that only move.

## Stage 3: roads and rivers

A road or river of a terrain (`TerrainVolume`) follows the `Spline` of its entity or of another one. What stays exactly as it was:

- The uniform kind is evaluated by the roads' own formula (`splineLine`), so the ground does not change by a bit. Checked with 60 random roads and rivers on the code before and after: heights, paint, bounds and grade are identical.
- Volumes of older scenes keep their points in the volume and are read from there. They get a `Spline` when their points are edited, as one undo step; opening a scene changes nothing in it.

The limit of 16 points is gone, and the terrain's own Points tool with it: the editor's tool drags the points of roads over the ground (`EditorPackage::splineOnGround`), and those of any curve when its option says so.

## Stage 4: audio

| Curve | Before | Files (`points`) |
|---|---|---|
| Automation of a track | pairs, straight lines | the same |
| Modulation by a parameter or in time | pairs and one shape for all of them | plain pairs are straight; `shape` beside them (*smooth*, *step*) is still read, and saved as keys |
| Curve node of a sound graph | pairs and a parameter `shape` | the same; `shape` is no longer a parameter of the node |

- `AutomationCurve::curve`, `Modulation::curve` and `SoundNode::curve` replace the lists of points. Assistants may keep writing plain pairs with a shape: it is the short way to say the common cases.
- A sound reads its curve for every sample in order, so `Curve::evaluate` has a form that remembers the segment.
- Checked against the code before: the 34 ready-made sounds differ by at most 0.00003 of full scale (-91 dB: the last bit of a float in a curve that sets a frequency), random automation, modulation and node curves by rounding only. Two points at one place, a jump, are kept as a jump right after it.
- Fades of clips stay a choice from a list: four names are quicker than drawing, and each has a meaning (equal power).
- `ui::curveEditor`, the box of points these curves had, is gone. In the automation lane, where there is no room, `CurveOptions::compact` puts what is under the canvas into the right button's menu.

## Stage 5: tools along a spline

The package `me.splines` has three components, `SplineObjects`, `SplineMesh` and `SplineFollow`. Each names the entity with the curve, so one curve can carry many of them, and several can stand on a road's.

- **A package, not the core.** The core has the curve; what is done with it needs drawing and is a matter of taste.
- **No entities for what is placed.** Considered: an editor command that makes one entity per post. It is simple, but every change of the curve means making them again, scenes and the network carry each, and what was changed by hand is lost. As data they are worked out on each side from the same numbers, as plants of `me.vegetation` are. A game that needs a door in the fence leaves a gap (`End`, a second component) and puts an entity there.
- **In the curve's space.** Objects and bent parts are kept in the space of the curve, so moving its entity costs a matrix.
- **Bent on the CPU, in parts.** A part is at most about 32 m or 60,000 vertices, a mesh made at run time (`addRuntimeMesh`) that goes through culling, shadows, the mesh arena and simplified copies like any other. Bending in the vertex shader would need a variant of every material and bounds that do not come from the mesh.
- **Pieces** share the seam: a vertex at the end of one piece lands where the next begins, so a closed model stays closed (tested by its edges).
- **Collision** goes through `StaticColliderSource`, as for plants. `StaticCapsule` got a box and `walkable`, so physics and the navigation mesh know both. Triangles of the bent mesh are not used: characters catch on their inner edges, and the server would have to load the model.
- **Followers** run on the server before physics, so a kinematic platform carries what stands on it, or on clients only, which tell the engine not to interpolate that entity (`WorldHost::hostDrivesTransform`).

Left out: placing on the ground below the curve, a client's follower on a curve that the server moves (the client sees that curve late), sending `Time` of a client's follower.

## Stage 6: animation clips, one editor in both windows

The Animation window and Animation Studio edit the same `.clip` curves. Since the Animation window moved to `ui::CurveView`, the Studio still had a curve editor of its own: one key at a time, only up and down, no zoom.

- `ClipCurves.h` in the editor library of `me.animation` describes a clip's curves to the view and holds the edits of keys (moving, tangents, interpolation, deleting), and both windows use it. What only the Studio has stays there: the blocking view, whole numbers with Ctrl, ease presets on the selected keys, a view that keeps showing everything until it is zoomed.
- Clips do not change: files, compiling and playback are the same code as before. `clip_curves_tests` opens every clip that comes with the packages in the view and compares it before and after.
- The view snapped a dragged key to a frame even when only its value was dragged. Keys of imported animations often lie between frames, so now a key keeps its exact time until it is dragged to another frame.
- Handles reach as far as their weights say, in the Animation window too. On keys at every frame they are shorter than the key, so a key wins over its own handles under the mouse.
