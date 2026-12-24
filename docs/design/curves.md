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

`ui::curveField` (a small plot that opens the editor) and `ui::curveEdit` (`me/editor/CurveField.h`) work on a `me::Curve` and stand on the `CurveView` of the Animation window. The inspector, the VFX Graph and the Terrain Graph use them; editor libraries of packages can too.

### Systems moved

| System | Before | Files |
|---|---|---|
| Animation clips | `anim::Curve` | the same; the names in `me::anim` are now other names of the core's types |
| VFX Graph | `0:0, 0.3:1` and an *Interpolation* option | pairs stay what they are (they ease in and out); a graph with *Linear* gets straight lines when it is loaded; anything else is stored as JSON. The shader code of old graphs does not change |
| Terrain Graph | `[[x, y], ...]`, straight lines | the same; a curve without keys still leaves values as they are |

A handle that reaches further than a third has no short formula in a shader (time is a cubic too), so the VFX Graph writes such a segment as 12 plain ones.

## Next stages

2. **`Spline` in the core** with a choice of kind: Bézier with handles, Catmull-Rom (what it is now), B-spline, straight segments, and the uniform Catmull-Rom of the terrain's roads.
3. **Roads and rivers** take their points from a `Spline`. The ground of existing scenes must not change.
4. **Audio Designer**: automation and modulation curves on `me::Curve`, after its redesign.
5. **Tools along a spline**: objects placed along it, meshes swept along it, cameras.
