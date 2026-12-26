# Blend shapes

Faces, eyelids, lips, a character creator's noses, an elbow that keeps its volume: shapes that bones cannot make. A model file
holds them as differences from the plain mesh (glTF: morph targets, Blender: shape keys, FBX: blend shapes), each with a weight.
The engine dropped them at import. Now they come with the model, move in clips and in Animation Studio, are set in the Inspector
and from C#, and every pass sees the result. Models without them, or with all weights at 0, cost what they did before.

## Decision

- **The skinning pass adds them.** The compute pass that turns bones into a vertex buffer once per frame first adds the shapes, or
  adds only the shapes for models without bones. Shadows, the depth prepass, the G-buffer, motion vectors, live light's ray tracing
  and renderer features read that buffer already, so none of them changed for it.
- **Only what moves is stored and worked on.** A shape keeps the vertices it moves. On the GPU they are found through blocks of 32
  vertices, and only shapes whose weight is not 0 this frame are sent.
- **The shared vertex stays 44 bytes.** Shapes are a buffer of the meshes that have them. A larger vertex made every shadow slower
  in 0.9.0.
- **A weight belongs to a name, not to a number.** Clips, components and code say `smile`; a head without `smile` ignores it. So one
  clip fits different heads, and a reexported model keeps its animations.
- **Sent only when a game wants it.** Weights in the `BlendShapes` component are game state like any other. Lip-sync and blinking
  are set on the client (`BlendShapeWeights`) and never leave it.

## Approaches considered

| Approach | Why not |
|---|---|
| Shapes in the vertex shader | Every pass would pay again (four cascades, the atlas, the prepass), and each vertex shader, Shader Graph's included, would need a variant |
| Every vertex of every shape on the GPU | A face with 52 shapes and 20,000 vertices is 12 MB; the shapes of a face move a few percent of it |
| One dispatch per shape, adding into the vertices | No tests in the shader, but a barrier between any two shapes, and normals can only be made unit length afterwards |
| Shapes on the CPU | An upload of every vertex of every face each frame |
| Weights only in a component | Lip-sync would be sent to everyone, and clips would overwrite what the player chose |

## Design

### In the file

`MeshData::shapes`: a name, the weight the file gives it, and the vertices it moves (`BlendShapeDelta`: the change of the position in
float, of the normal in 16 bits a component). `.mesh` version 7 writes them after the simplified copies; older files have none and
still load. Simplified copies share the vertices of the full mesh, so they have the shapes without anything more, and the
simplification does not know about them.

The import joins shapes of the same name across the meshes of a file: `smile` is one shape of the face, the teeth and the beard.
Vertices are only welded where every shape moves them alike. Changes under a millionth of the model's size are
dropped.

### Who sets a weight

From the weakest to the strongest:

1. the weight in the model file (nearly always 0),
2. the entity's `BlendShapes` component: Inspector, scenes, prefabs, the server,
3. the clips that play on it, by the share they are blended in with,
4. client code, `BlendShapeWeights`.

`BlendShapeWeights::active()` puts them together and returns what is not 0. It runs only for entities whose mesh has shapes.

A component's size is fixed, so it has room for 128 shapes (names as 32-bit hashes). That is more than face capture (52) and the
usual character creators use at once; clips and code have no limit.

### In clips

A shape is a property track on the component `MultiEngine.BlendShapes` with the shape's name as its field. The entity
does not need the component. Clips made from a model's own takes have the file's shape animations as such tracks. The Animation
window lists the shapes under **+**; Animation Studio has a panel with a slider for each, keys and a curve for the selected one, and
shows the shapes in the viewport, the onion skin and the Sequence view.

### On the GPU

`shaders/skinning.slang`, `csSkinShapes`, next to the unchanged `csSkin`. The shapes follow the bone weights in the mesh's skinning
buffer:

```
per shape   first block, number of blocks, where the blocks are, where the changes are       16 bytes
per block   which of its 32 vertices move (a bit each), the first one's change                 8 bytes
per change  position (3 x half), normal (3 x snorm16)                                         12 bytes
```

A vertex that a shape does not move is done after reading at most a block. The weights of an instance are rows in the palette buffer.
All instances of a mesh with shapes at work are one dispatch, those without another with the plain shader. Normals are made unit
length after the sum, and tangents are turned to stay square to them. An item's bounds grow by what its shapes can reach.

**Shadows** of local lights are kept while nothing in them changes. A model without bones whose face keeps still keeps its shadow; its
weights are a part of what is compared.

**Motion vectors.** Vertices that moved inside the mesh need last frame's position. The renderer keeps where last frame's vertices of
these items are (the buffer of a frame stays intact for as long as frames are in flight) and binds them as a second stream
(`vsShapeMotion`). A smile then has motion blur and does not smear in temporal anti-aliasing. Models with bones but no shapes are drawn into the motion vectors as
before: their entity's movement, not that of their limbs. The same second stream could give them that; it would cost every
character, so it is left for a change that measures it.

**Baked light** (`me.lightbaking`): a still model with weights in its component is baked in that shape.

## Limits

- glTF weights below 0 in a file become 0 (assimp reads them so). Weights set in the engine may be negative.
- An FBX's in-between shapes (another target at 50 %) become shapes of their own.
- Shapes change positions and normals, not colors or texture coordinates.
- Physics, navigation and hit capsules use the plain model.
- Entities with a shape at work have vertices of their own, so they are not instances of one draw. With GPU culling, characters share draw
  calls as [before](draw-call-batching.md).

## Tests

- `blend_shape_tests`: files, welding, simplified copies, unwrapping, which weight wins, the component.
- `model_import_tests`: a mouth with two shapes made by the test, as glTF (still and animated) and as FBX.
- `animation_tests`: tracks by name, shares of blended clips, the end of a clip.
- `render_tests --gpu --shapes-only`: pictures of shaped models compared with meshes shaped on the CPU, forward and deferred, with and without
  bones and GPU culling; motion vectors compared with those of a moving object; plain copies next to shaped ones.
- `Engine.Managed.Tests`: the component in C# and its hash.
