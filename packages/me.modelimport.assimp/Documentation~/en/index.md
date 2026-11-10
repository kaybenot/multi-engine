# Model import (assimp)

Brings 3D models into a project: FBX, glTF / GLB, OBJ, DAE, 3DS, PLY and STL files are read with [assimp](https://github.com/assimp/assimp) and converted into the engine's own `.mesh` format in `Library/Imported`. The engine and games only ever load `.mesh` files, so assimp exists only in the editor - a game build has no importer and no model parser.

## Usage example

1. Copy `crate.fbx` into the project's `Assets` folder (Explorer, or drag it onto the Project panel). The editor imports it as soon as it notices the file.
2. Drag the model from the Project panel into the scene view: an entity with a **Model** component that uses it.
3. Select the model file to see the import settings in the Inspector: **Scale** (e.g. 0.01 for files in centimeters) and **Reimport**. Settings are kept in the model's `.meta` file next to it, so they go into version control with the model.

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

- Meshes keep their vertex colors and UVs; materials come from the engine ([Shader Graph](package:me.shadergraph) materials on the Model), not from the file.
- The converted `.mesh` is rebuilt when the source file, its `.meta` or the importer version changes. `Library/` is never committed: a fresh clone re-imports everything on first open.
- The importer is an `EditorPackage` asset importer (`importsFile` / `importAssets`): another package can add formats the same way.
