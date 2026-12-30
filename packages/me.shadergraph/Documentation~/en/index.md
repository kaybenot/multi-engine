# Shader Graph

Shaders built from nodes in the editor. A graph is turned into [Slang](https://shader-slang.com/) code and compiled to SPIR-V; the engine's lighting, shadows and transforms are added around it, so a graph only describes the *surface*: color, normal, metallic, smoothness, emission, alpha, and optionally how vertices move.

| Material type | For |
|---|---|
| **Lit** | objects shaded by lights and shadows (PBR: GGX + Lambert) |
| **Unlit** | flat color, effects, UI-like objects |
| **Full Screen** | post-processing for a Full Screen Pass renderer feature: *Blit Source* is the image so far, *Scene Depth* the depth ([Universal Render Pipeline](package:me.render.universal)) |

The package also imports textures (PNG, JPG, TGA, BMP, HDR; as color, normal map or data; `.ies` files of lamps as light profiles) and edits materials (`.mat`: a graph plus property values). It is an editor package: games contain the compiled shaders and imported textures, never the graph editor or the compiler.

## Standard Lit: a material without making a graph

`Assets/Shaders/Standard Lit.shadergraph` is the engine's lit shader as a graph. Imported models use it, and so can your own materials (Create → **Material**, then pick it as the shader graph; it appears with the first imported model that has textures).

| Property | Reference | What it does |
|---|---|---|
| Base Map, Base Color | `_BaseMap`, `_BaseColor` | color and alpha, multiplied (with the vertex color and the Model's tint) |
| Normal Map, Normal Strength | `_NormalMap`, `_NormalStrength` | small bumps; green up, as OpenGL and glTF have it |
| ORM Map | `_OrmMap` | three grey maps in one texture: occlusion in red, roughness in green, metallic in blue |
| Metallic | `_Metallic` | multiplies the map's metallic; without a map it is the value |
| Smoothness | `_Smoothness` | 1 minus roughness; without a map it is the value, with one the roughness (1 - Smoothness) multiplies the map's |
| Occlusion Strength | `_OcclusionStrength` | how much of the map's occlusion darkens the surrounding light |
| Emission Map, Emission | `_EmissionMap`, `_EmissionColor` | light the surface gives off, multiplied; may exceed 1 |

A map you set in the Inspector shows as it is: Metallic goes to 1, Smoothness to 0 and Emission to white, unless you had set them. With separate occlusion, roughness and metallic textures press **Pack maps...** next to the ORM map: it makes `<material>_ORM.png` from them (a smoothness map works too). One texture is a third of the memory and of the texture reads.

A project's Standard Lit is replaced by a newer engine's only when nobody edited it.

## Material types

What a surface is made of. Create → **Material of a Type** makes a material ready to use; the **Type** in a material's Inspector changes it later and keeps its maps and numbers. Each type is a sibling of Standard Lit (`Standard Skin.shadergraph`, ...) with all of its properties and these:

| Type | For | Properties of its own |
|---|---|---|
| Skin | people, animals, wax | `_Subsurface` how far light spreads under the surface, `_SubsurfaceColor` how far each color does, `_Thickness` and `_ThicknessMap` (red): 1 solid, 0 as thin as an ear, where light shines through |
| Leaves | leaves, grass, paper, curtains | `_Translucency`, `_TranslucencyMap` (red) and `_TranslucencyColor`: light from the other side; `_Cutoff`: pixels with less alpha are not drawn. Two-sided |
| Clear coat | car paint, varnished wood | `_Coat`, `_CoatMap` (red): where the lacquer is; `_CoatSmoothness`. Metallic, Smoothness and the normal map belong to the paint under it |
| Cloth | velvet, wool, felt | `_SheenColor`, `_SheenMap`, `_SheenRoughness` (map: alpha): light the fibers catch at the edges |
| Glass | windows, bottles, ice, lenses | `_Transmission`, `_TransmissionMap` (red), `_Ior` index of refraction (water 1.33, glass 1.5, diamond 2.4), `_GlassThickness` in meters, `_AbsorptionColor` after `_AbsorptionDistance` meters |

**Glass.** Base Color tints it, Smoothness below 1 frosts it. A Glass Thickness of 0 is a thin pane: what is behind it stays in place. For a solid ball or a block give the thickness of the model; it grows with the entity's scale. Glass shows what is on the screen; how many glass objects behind one another show each other is **Glass layers** in Project Settings → Quality. Like every transparent material it casts no shadow.

In your own graph pick the **Type** in the graph settings (Lit only): the Fragment node gets the inputs of that type. For AI assistants: `type` of `material_create` and `shadergraph_create`.

## Layered Lit: textures that pass into each other

Create → **Layered Material** makes a material that blends a base and four layers, each with its own maps: ground, roads, rock with moss. It uses `Assets/Shaders/Layered Lit.shadergraph`, which is written into the project the first time.

Engines up to 0.11.0 mixed this shader up with *Standard Skin* when a project used both. Materials that were right stay as they are. If a skin material shows layers, or a layered one skin, create a new material of that kind once (its shader comes into the project with it) and pick that shader as the **Shader graph** of the wrong ones.

**Which layer shows where** comes from the mesh. In C#, [MeshData.Layers](api:MeshData.Layers) has four weights for each vertex ([Rendering](package:me.rendering) has an example). On an imported model paint the vertex colors: red, green, blue and alpha are layers 1 to 4. What they leave up to 1 is the base.

| Property (of the base, and with 1 to 4 after the reference of each layer) | Reference | What it does |
|---|---|---|
| Base Map, Color, Normal Map, Normal Strength | `_BaseMap`, `_BaseColor`, `_NormalMap`, `_NormalStrength` | as in Standard Lit |
| ORM Map | `_OrmMap` | occlusion, roughness, metallic, and the **height** in alpha: what is high shows through first where layers meet. **Pack maps...** makes it from separate textures |
| Smoothness | `_Smoothness` | as in Standard Lit; 0 shows the map as it is |
| Size | `_Size` | meters per repeat of the textures |
| Height Offset | `_HeightOffset` | pushes the layer up or down where it meets others |
| Three Sides | `_ThreeSides` | projects the textures from the sides too: cliffs do not stretch them. Up to three times the texture reads on slopes |
| Mesh UV | `_MeshUv` | the mesh's texture coordinates instead of the place in the world: a road whose markings follow its curve. Size 1 shows the texture once from 0 to 1 |

For all of them: **Height Blend** (`_HeightBlend`, 0 = only the weights decide, 1 = hard edges along the heights), **Far Tiling** and **Far Distance** (`_FarTiling`, `_FarDistance`: how much of a four times larger copy is mixed in, and from how many meters, so that the repetition does not show).

The graph is made of three nodes that work in every graph (menu **Layers**): *Layer Weights* → a chain of *Add Layer* nodes → *Blend Layers*. Copy it to change the look, or build your own: weights from a noise, the slope or a painted texture, or more layers. A material has room for 16 textures, and a layer of weight 0 costs nothing.

## Standard Relief: real depth from a height map

Create → **Relief Material** makes a material whose bricks, cobbles or bark have real depth on a flat mesh (parallax occlusion mapping). It uses `Assets/Shaders/Standard Relief.shadergraph`: Standard Lit with all of its properties and these:

| Property | Reference | What it does |
|---|---|---|
| Height Map | `_HeightMap` | red: white lies on the mesh, black at the bottom. Import it as *Data* |
| Relief Depth | `_ReliefDepth` | meters from white to black. Up to about 0.1 looks real; model what is deeper |
| Silhouettes | `_Silhouettes` | the relief stands out at the edge of curved surfaces, and in their shadows. Off: the mesh's own outline, cheaper to draw |
| Cut Edges, Edges | `_CutEdges`, `_Edges` | it also ends in relief at the sides of a rectangle in the mesh's UVs (min x, min y, max x, max y): a wall whose UVs go from 0 to 2 has `0, 0, 2, 2`. On a pillar leave out the direction that goes around it: `-100, 0, 100, 2` |
| Relief Shadows | `_ReliefShadows` | how dark the shadow of the main light on the relief itself is |

**What it costs** follows the pixels it covers. With the whole picture full of reliefs an RTX 3070 needs about 1 ms more per frame at 2560 x 1440 on High, and silhouettes 0.3 to 0.4 ms on top. Project Settings → Quality has **Relief steps** (0: flat), **Relief silhouettes** and **Relief shadows** for each level; Low and Medium come without silhouettes. A game's own menu uses [GraphicsSettings.ReliefSilhouettes](api:GraphicsSettings.ReliefSilhouettes), `ReliefShadows` and `ReliefSteps`.

**What it cannot do:** things that stand in the relief meet it in a straight line, as they would the flat mesh, and collision is the mesh's. The relief goes inwards from the mesh, so place the mesh where the highest stones are.

In your own graph use the node *Parallax Occlusion Mapping* (UV) and connect its UV **directly** to the *Sample Texture 2D* nodes: they then read with the surface's own slopes, without blurred lines at the edges of stones. To switch the silhouettes for each material connect a Bool property with the reference `_Silhouettes`.

## Properties under headings

Properties named `Heading/Name` in a graph's blackboard stand under a foldable heading in the material's Inspector.

## Textures

Selecting a texture in the Project window shows how it is imported:

| Setting | |
|---|---|
| **Texture type** | *Color (sRGB)* for pictures, *Normal map*, *Data* for masks, roughness and other numbers. New textures start as normal maps or data when their name says so (`_Normal`, `_Roughness`, `_Metallic`, `_AO`, `_ORM`, ...). An `.hdr` picture is always linear color. An `.ies` file has no settings: it becomes the light profile of a lamp ([patterns of lights](package:me.rendering)). |
| **Compression** | How the graphics card stores it. *Standard* takes 1 byte per texel, a quarter of the uncompressed size, and is hard to tell from the original. *Low* takes half of that and suits distant or noisy pictures without transparency. *High* looks longer for the best result: the import is slower, the size the same. *None* keeps every value (4 bytes per texel): pixel art, look-up tables. |
| **Mipmaps** | Smaller copies for textures seen from afar. Keep them on for everything in the world. Texture streaming needs them too. |
| **Always sharp** | Texture streaming leaves the texture alone: it is loaded whole and stays in memory. |
| **Max size** | Bigger pictures are halved until they fit. |

Below the preview are the format and the size in graphics memory. Normal maps keep only x and y (shown red and green): the *Normal* output of *Sample Texture 2D* calculates z.

HDR pictures keep values brighter than white: a panorama in a *Cubemap Sky* lights the scene with its real contrast ([Universal Render Pipeline](package:me.render.universal)). On devices that cannot sample compressed textures (most phones' browsers) they are unpacked while they load; the game's files stay the same.

## Usage example: a material

1. Project panel → Create → **Lit Shader Graph**, double-click it.
2. In the blackboard, **+** → *Texture 2D*: a property, set per material, with a reference name (e.g. `_MainTex`). Drag it onto the canvas.
3. Space → *Sample Texture 2D*; connect the property to its Texture input and its RGBA output to **Base Color**.
4. Save (Ctrl+S): the graph compiles; errors are shown on the nodes.
5. Right-click the graph → **Create Material**, set the texture on the material, drag the material onto a model (or set `Model.Material`).

From C#, a material or graph is an [AssetRef](api:AssetRef): a field of your component set in the Inspector and copied into `Model.Material`:

```csharp
[Component]
public partial struct Skin : IComponent
{
    public AssetRef Gold;   // pick a .mat in the Inspector
}

// server: switch the look of an entity; replicated to every client that sees it
ref var model = ref World.Get<Model>(entity);
model.Material = World.Get<Skin>(entity).Gold;
```

## Usage example: a full-screen effect

Create → **Full Screen Shader Graph**. The default graph connects *Blit Source* to Base Color (the image unchanged). Put nodes in between - e.g. *Saturation*, or *Scene Depth* into a *Lerp* for fog - save, then add a **Full Screen Pass** in Project Settings → Rendering → Renderer Features with *Effect: Material* and this graph.

## Skinned models

Animated models ([Animation](package:me.animation)) are deformed before the graph runs, so *Position* and *Normal Vector* are the skinned pose, and the Vertex inputs can move them further. **Bind Pose Position** and **Bind Pose Normal** give the mesh before skinning (object or world space): a procedural or triplanar texture placed with them sticks to the skin instead of sliding over it while the model moves. For static meshes they equal Position / Normal Vector. Animated characters with such a graph are drawn one by one, so use these nodes where they are needed.

## Subgraphs

A **subgraph** is a group of nodes used in other graphs as one node: a noise mix, a triplanar sampler, a team-color tint. Create one with Project → Create → Shader → Shader Subgraph (a `.shadersubgraph` file) and open it in the Shader Graph window like any graph.

- The **blackboard properties are the inputs** of the node that uses the subgraph. Their default values are the node's defaults; Texture 2D properties become texture inputs (connect a texture property or pick a texture on the node).
- The **Output node collects the outputs**. Add, rename, reorder and type them in the Graph tab (Float, Vector 2/3/4, Boolean, Texture 2D).
- Every subgraph of the project shows up in the node menu under **Subgraphs**. Double-click a subgraph node to open its subgraph.
- Subgraphs can use other subgraphs. A subgraph cannot contain itself, directly or through another one: the menu leaves those out and the compiler reports it on the node.

When a graph is compiled, the nodes of its subgraphs are copied into it, so a subgraph costs nothing at run time and every node works inside one (vertex-only and fragment-only rules included). An error inside a subgraph is shown on the subgraph node. Saving a subgraph recompiles every graph that uses it. A subgraph compiled on its own is an unlit preview of its first output.

Inputs and outputs are matched by position: deleting or reordering properties or outputs of a subgraph changes which links of the graphs that use it go where.

## Custom nodes in Slang

The raw scene depth is reversed: 1 at the near plane, 0 where nothing was drawn (`meDepthIsFar(raw)`); `meLinearEyeDepth(raw)` gives meters.

Two ways, no engine rebuild needed:

- the **Custom Function** node: inputs and outputs typed as a parameter list (`float3 A, float B`) and a body;
- a **node library**: any `.slang` file in `Assets` whose functions are marked `// @node Category/Name: description` (Project → Create → Slang Node Library):

```hlsl
#include "me_nodes.slang"

// @node Retro/Posterize: Reduces each color channel to a few levels.
float3 Posterize(float3 Color, float Levels /*= 6*/)
{
    float l = max(Levels, 2.0);
    return floor(saturate(Color) * l) / (l - 1.0);
}
```

Parameters are the node's inputs (`/*= value*/` sets the default), `out` parameters and the return value are its outputs. The library may use the engine's shader helpers (`me_core.slang`: camera, time, transforms; `me_nodes.slang`: noise, blending, color functions). The **Effect Nodes** sample has a small library for retro screen effects.

Every graph is compiled three times: for the renderer's Full tier, for its Compat tier (older graphics cards, SPIR-V 1.3, [Graphics](package:me.graphics)) and for WebGPU (WGSL, [Graphics (WebGPU)](package:me.graphics.webgpu)); all go into the compiled shader. Code that must differ checks `#if ME_TIER_COMPAT` or `#if ME_BACKEND_WEBGPU`. On Compat `ddx`, `ddy` and `fwidth` are the engine's own versions (`me_tier.slang`), so node libraries use them as usual.
