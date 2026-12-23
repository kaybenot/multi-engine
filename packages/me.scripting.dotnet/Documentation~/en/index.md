# C# scripting (.NET)

Runs the game's C# code. The package hosts the .NET 11 runtime inside the engine's processes (server, client, editor), loads the game's three assemblies - `Game.Shared`, `Game.Server`, `Game.Client` from `Scripts/` - and the C# assemblies of the enabled packages, and connects them to the native worlds: components live in C++ memory and C# reads and writes them in place, systems are called every tick, messages and events arrive at `[Handler]` methods.

How to write the scripts themselves is in the manual: [C# scripting](scripting.md). This page is about what the package does and how other packages plug into it.

## Usage example

Nothing to call - write a system and it runs:

```csharp
// Scripts/Server/RegenSystem.cs
public sealed class RegenSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Health>())
        {
            ref var h = ref World.Get<Health>(e);   // the component in the world's memory
            if (h.Current < h.Max) h.Current++;
        }
    }
}
```

Saving a file rebuilds the scripts and **hot reloads** them: the game's assemblies are loaded into a collectible load context, unloaded and loaded again without restarting the editor; component data stays in the worlds.

## C# in packages

A package can bring C# in two ways:

| | Where | Compiled | Good for |
|---|---|---|---|
| source | `Packages/<id>/Scripts/Shared\|Server\|Client/*.cs` | with the game, into `Game.*` | small packages, code the game may read |
| an assembly | `package.json` `"managed": ["MyStudio.Inventory"]`, the DLL in `Plugins/Managed/` (project packages) or next to `Engine.Managed.dll` (engine packages) | before, by the package's author | an API for game code, closed source, native interop |

Assemblies of enabled packages are loaded once, before the game's code, and stay loaded during hot reloads. Their components, systems and events work exactly like the game's. Game scripts reference them automatically: the editor lists them in `Library/Engine.props`.

An optional class gets hooks from the engine:

```csharp
[assembly: PackageAssembly(typeof(InventoryPackage))]

public sealed class InventoryPackage : ManagedPackage
{
    public override string Id => "com.mystudio.inventory";

    // every type of the game and the packages, after each script build: find the game's
    // classes that implement something of this package (this is how C# renderer features are found)
    public override void OnTypesLoaded(IReadOnlyList<Type> types) { }

    // the game's assemblies are going away (hot reload): drop references to their types
    public override void OnTypesUnloading() { }
}
```

A static API acts on the world whose code is running through [CurrentWorld](api:CurrentWorld) - that is how `Physics.Raycast(...)` and `Db.Save(...)` need no world argument:

```csharp
public static class Inventory
{
    public static void Give(EntityId player, string item) => CurrentWorld.Service<InventoryState>().Give(player, item);
}
```

To reach the package's own C++ code, export plain C functions from its native library and call them with `[DllImport("com.mystudio.inventory")]` (the library is `<id>.dll`), as `MultiEngine.Physics` does with `mePhysicsRaycast`.
