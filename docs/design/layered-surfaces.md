# Surfaces blended from layers of textures

Meshes, also those a game makes in code, can show several sets of ground textures that pass into each other: a road's shoulder into
grass, a path into mud, moss up a wall. The game says how much of each layer a vertex shows; the material says what the layers look
like. Status: **implemented 2026-12-25**.

## What was missing

The engine's terrain ([me.terrain](../../packages/me.terrain/Documentation~/en/index.md)) blends up to 16 layers with rules, painting and the
textures' heights. It does so for its own heightmaps only. Ground made of meshes ([runtime meshes](runtime-meshes.md)) had one material for each
part, so asphalt ended and grass began along a hard line. A shader graph could blend two textures by the vertex color, but without heights
(everything turns into mud in between), with weights bent by the sRGB conversion of vertex colors, and with a dozen nodes for each layer.

## Decision

- **Nodes, not a second terrain.** Three shader graph nodes under *Layers*: *Layer Weights* reads a mesh's weights, *Add Layer* samples one set of
  maps and adds it to a sum, *Blend Layers* gives the surface. A graph chains as many layers as it has textures for, and the weights may come
  from anywhere: the mesh, a texture, noise, the slope, the height.
- **A graph that is ready to use:** *Layered Lit*, a base and four layers. Like Standard Lit it is a file of the project with a fixed id, so a game that wants
  another look changes or copies it. The engine imposes neither textures nor rules: every map is empty and every color white at first.
- **The weights are vertex colors.** `MeshData.Layers` holds four numbers for each vertex; what they leave up to 1 is the base. They are
  stored so that the shader reads exactly these numbers. Painted vertex colors of an imported model work the same way.
- **Nothing in the renderer changes.** A layered material is a shader graph material like any other: forward and deferred, shadows, instancing, batching,
  GPU culling, `MaterialValues`, the Compat tier and browsers.

## Approaches considered

| | Why not |
|---|---|
| Draw meshes with a `.terrainmat` | The terrain's shader is a renderer extension with its own passes; meshes would need a second path through shadows, prepass, deferred lighting and batching. And a game could not change the look |
| More weights in the vertex (8 or 16 layers) | Every mesh of every game would pay for them. Five layers at one place are enough for ground, and another part of the mesh, or the next piece, may have another material with five others |
| Weights in a texture for each mesh | A texture for each piece of ground, and code would need a way to make textures. A graph can sample one already |
| A fixed blend of N layers in one node | A limit in the node, and ports nobody uses. A chain has no limit but the material's 16 textures |
| The terrain's height blend (the highest layer and a depth below it) | It needs all heights before it can weigh the first layer, so it does not work as a chain |

## How it works

`shaders/lib/me_layers.slang`. A layer counts with `weight x 2^((height - 1 + offset) x sharpness)`, and the sum is divided by the sum of these. The order of the
layers does not matter, weight 0 stays 0, and without height maps (a height of 1 everywhere) or with *Height Blend* 0 the weights alone decide.

- **Maps**: base color, normal map and the ORM map of [Standard Lit](material-maps.md) (occlusion, roughness, metallic) with the height in its alpha. *Pack maps...* and
  `texture_pack_orm` take a height texture. One sampled texture less for each layer, which matters: five layers use 15 of a material's 16.
- **Place**: from above in world space, *Size* meters per repeat, so pieces of ground next to each other fit without texture coordinates. *Three Sides* also projects
  from the sides (cliffs), *Mesh UV* uses the mesh's coordinates (a road whose lanes follow its curve). Far from the world's origin the
  coordinates keep their precision: the render origin goes in as a fraction of a repeat.
- **Bumps** lean the surface's own normal, in world space. The mesh needs no tangents, except with *Mesh UV*.
- **Far away** a copy four times larger is mixed in, as on terrains, which hides the repetition.
- **Cost**: a layer of weight 0 is skipped before it is sampled. Where one layer covers everything, a pixel costs three texture reads, six where the larger copy is
  mixed in; each layer more where they meet adds the same.

The simplified copies of a mesh ([mesh LOD](mesh-lod.md)) keep the edges of layers: the fourth weight (the color's alpha) now counts like the other three.

**The graph's id.** Up to 0.11.0 *Layered Lit* had the id of *Standard Skin* ([material types](material-types.md)): the graph that came second into a project was
never written, and its materials were drawn with the other one. A new project gives each its own id. In an older project the graph that has the shared id keeps it,
because that project's materials point at it, and the other one gets a new id when it is first needed (`layeredLitId`, `surfaceGraphId`). Nothing rewrites
materials: nobody can tell which of those at the shared id were meant for the other graph. Those have to be given their shader again.

In the Inspector the properties of a layer stand under a foldable heading. Any graph gets that by naming its properties `Heading/Name`.

## Limits

- Five layers for one vertex with `MeshData.Layers`. A graph of your own may add more, with weights from the texture coordinates or a texture, up to the 16 textures of
  a material.
- A mesh has `Colors` or `Layers`, not both. Tint a layered mesh with the material's colors and the Model's tint.
- A weight has 8 bits; a base of less than 1 % is dropped, so that rounding does not let it shine through.

## Not measured

Frame time on a real graphics card: tests ran on a software renderer.
