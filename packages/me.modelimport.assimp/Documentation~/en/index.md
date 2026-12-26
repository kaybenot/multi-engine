# Model import (assimp)

Brings 3D models into a project: FBX, glTF / GLB, OBJ, DAE, 3DS, PLY and STL files are read with [assimp](https://github.com/assimp/assimp) and converted into the engine's own `.mesh` format in `Library/Imported`. The engine and games only ever load `.mesh` files, so assimp exists only in the editor - a game build has no importer and no model parser.

## Usage example

1. Copy `crate.fbx` into the project's `Assets` folder (Explorer, or drag it onto the Project panel). The editor imports it as soon as it notices the file.
2. Drag the model from the Project panel into the scene view: an entity with a **Model** component that uses it.
3. Select the model file to see the import settings in the Inspector: **Scale**, **Convert units to meters** (FBX from Mixamo or Maya is in centimeters), **Rotate Y** (Mixamo and glTF characters face +Z, the engine's forward is -Z: 180°), for animated models **Root motion**, **Simplified copies** (below), and **Reimport**. **Use these settings for every model in this folder** copies them, e.g. to animations downloaded one per file. Settings are kept in the model's `.meta` file next to it, so they go into version control with the model.

   **Simplified copies** (`lods` in the `.meta`): the import makes up to six copies of the model, each with about half the triangles of the one before it. Far away the model is drawn with the simplest copy that still looks the same: *Project Settings → Rendering → Model detail (pixels)*, for each quality level, says how much its shape may change. Physics, navigation and sound always use the full model. The Inspector sets how many copies there are, how many triangles each keeps and the largest error a copy may have; models under 64 triangles get none.

   - **Keep plants dense** (`thinLeaves`, on): in models made of many loose pieces (leaves, stems, blades) some of the pieces go and the others grow, so that together they cover what all of them did. Off, plants only get fewer leaves and look thin from far away. Models with bones or blend shapes do not use it.
   - **Extra vertices** (`extraVertices`, 1): leaves that grow need vertices of their own, which take graphics memory. This is the most all copies together may add, as a share of the model's vertices. Other models add none.
   - **Compare pictures** (`checkPictures`, on): the import draws each copy next to the full model from several sides, and the copy is used only from the distance where the two look the same. A copy that never does is left out.

   **Exclude nodes** (`excludeNodes` in the `.meta`, MCP tool `model_import`): meshes of nodes with these names (with `*` and `?`) and of their children are left out of the model. Character packs often keep every weapon, shield or helmet variant in one file, parented to the hand: keep the body and attach the chosen item with an `Attachment` to a bone. `model_import` returns `meshNodes` (the nodes with meshes, the excluded ones marked `(excluded)`).

From C#, a model is an [AssetRef](api:AssetRef): put one in your own component, pick the file in the Inspector, and use it for spawned entities:

```csharp
// Scripts/Shared/Spawner.cs
[Component]
public partial struct Spawner : IComponent
{
    public AssetRef Mesh;     // pick crate.fbx in the Inspector
    public float Every;       // seconds
    public float Timer;
}

// Scripts/Server/SpawnerSystem.cs
public sealed class SpawnerSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Spawner>())
        {
            ref var s = ref World.Get<Spawner>(e);
            if ((s.Timer -= dt) > 0) continue;
            s.Timer = s.Every;
            var crate = World.Create();
            World.Add(crate, new Transform { Position = World.Get<Transform>(e).Position });
            World.Add(crate, new Model { Mesh = s.Mesh });
        }
    }
}
```

For whole objects (model + collider + your components) make a **prefab** instead and spawn it with [World.Instantiate](api:World.Instantiate).

## Notes

- **Materials and textures.** A model with textures (embedded in the FBX, as from Mixamo, or next to the file) gets a folder `<model> Materials` with the extracted textures and a `.mat` for every material of the file. They use the shader graph `Assets/Shaders/Standard Lit.shadergraph` (created on the first such import; edit it if you like, see [Shader Graph](package:me.shadergraph)). Every material draws its own part of the mesh. A `Model.Material` set on an entity replaces the materials of the whole model.
- **Which maps.** Color, normal, occlusion, roughness, metallic and emission, with the file's numbers beside them. glTF says exactly what each one is. FBX and OBJ often mention only the color texture: then the import looks for textures next to it that have the same name with another ending, such as `Crate_BaseColor.png`, `Crate_Normal.png`, `Crate_Roughness.png`, `Crate_Metallic.png`, `Crate_AO.png`, `Crate_ORM.png`, `Crate_Emission.png` (the usual endings of texture packs work, `Crate_NormalDX.png` is left out: the engine's normal maps have green up).
- **Glass, lacquer, cloth.** glTF materials with transmission, clearcoat or sheen get that [material type](package:me.shadergraph): glass with its index of refraction, thickness and absorption, clear coat, cloth.
- **One ORM map.** Occlusion, roughness and metallic are read from one texture (red, green, blue). A texture that already is one (glTF, `_ORM`, `_ARM`) is used as it is; separate ones are packed into `<material>_ORM.png`, which is packed again on a reimport when one of them is newer.
- **Your changes stay.** A re-import does not touch a `.mat` you edited. One that still is exactly what an engine up to 0.8 wrote (color, normal map and two numbers) gets the maps it lacks.
- Models without textures keep their material colors baked into the vertices and use the default material; glTF materials that glow, or are glass, lacquer or cloth, get a `.mat` too.
- **Tangents** come with the file, or the import makes them the way MikkTSpace does, so a normal map baked in Blender or Substance looks as it does there. Maps that use a second set of texture coordinates are left out with a warning.
- **Blend shapes** (shape keys, morph targets) come with the model, with their names and starting weights, and their animations become tracks of the clips. Meshes of one file that have a shape of the same name share it, so `smile` moves the face, the teeth and the beard together. See [Rendering](package:me.rendering) for setting them. In-between shapes of an FBX (a second target at 50 %) become shapes of their own.
- Models with a skeleton or animation: see the [Animation](package:me.animation) package.
- The converted `.mesh` is rebuilt when the source file, its `.meta` or the importer version changes. `Library/` is never committed: a fresh clone re-imports everything on first open.
- The importer is an `EditorPackage` asset importer (`importsFile` / `importAssets`): another package can add formats the same way.
