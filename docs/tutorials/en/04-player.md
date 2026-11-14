# 3. The player character

Every player who connects gets a character and runs with it (WASD or a gamepad), and the camera follows. The engine has no built-in player character or player camera: you put them together from components and two or three systems. That is why the same engine fits a third-person shooter, an RTS or an MMO.

## The character prefab

A **prefab** is a file with a ready-made entity that the game makes copies of while it runs.

1. **Entity → 3D Object → Cube**, name it `Player`.
2. `Transform` → **Scale** `0.8, 1.8, 0.8` (roughly a person), and pick a clear **Tint** in `Model`.
3. **Add Component → Engine → CharacterController**. It walks up slopes and stairs, jumps and does not go through walls. By default it is 1.8 m tall and runs at 6 m/s.
4. Right-click `Player` in the Hierarchy → **Create prefab**. `Player.prefab` appears in the Project window.
5. Delete `Player` from the scene (Del). Characters are created by the server when someone connects.

## A start point

The server needs to know *where* to create a character and *from what*. That goes into a component on an entity players never see.

1. In `Scripts/Server`, create a **C# Component** `PlayerSpawn`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>Where players appear, and the prefab of their character.</summary>
[Component]
public partial struct PlayerSpawn : IComponent
{
    [AssetType(AssetKind.Prefab)] public AssetRef Prefab;
}
```

2. **Entity → Server-only Marker (spawner, start point, ...)**, name it `PlayerSpawn`, Position `0, 0, 0`. A marker has the `ServerOnly` component: it exists only on the server.
3. **Add Component → FirstGame → PlayerSpawn**, then drag `Player.prefab` from the Project window onto the **Prefab** field (or click the field and pick it). The field takes prefabs only, because `[AssetType]` says so.

The component lives in `Scripts/Server`, so clients do not even know it exists.

## Spawning players (server)

In `Scripts/Server`, create a **C# Server System** `PlayerSpawnSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class PlayerSpawnSystem : ServerSystem
{
    public override void OnPlayerConnected(Player player)
    {
        foreach (var spawn in World.Query<PlayerSpawn>())
        {
            var prefab = World.Get<PlayerSpawn>(spawn).Prefab;
            if (!prefab.IsValid)
            {
                Log.Warn("PlayerSpawn: pick the character prefab in the Inspector");
                return;
            }
            var point = World.Get<Transform>(spawn);
            var offset = new Vector3(player.Id % 4 * 1.5f, 0, 0);   // not all in one spot

            var hero = World.Instantiate(prefab, point.Position + offset, point.Yaw);
            World.SetOwner(hero, player);   // this player controls it
            Net.SetViewer(player, hero);    // and sees the world from where it is
            return;
        }
        Log.Warn("The scene has no entity with a PlayerSpawn component");
    }

    public override void OnPlayerDisconnected(Player player)
    {
        foreach (var e in World.Query<CharacterController>())
            if (World.OwnerOf(e) == player) World.Destroy(e);
    }
}
```

Three calls do all the "network" work:

- `World.Instantiate` creates an entity from the prefab. On the server, every new entity reaches the clients nearby by itself.
- `World.SetOwner` says whose character it is. The owner gets the `OwnerOnly` fields and drives the `CharacterController` with prediction.
- `Net.SetViewer` sets where the player "looks from": the server sends them only the entities within view range of this character (Project Settings → Network). That is how an MMO with thousands of entities does not flood its players.

Press **F5**: a character stands on the start point. It does not move yet.

## Movement (client)

Input exists only on the client, so movement is a client system. The project template already has the actions `Move` (WASD, arrows, left stick), `Look`, `Jump` (Space, the A / Cross button) and `Fire` (Window → General → Input Actions).

First a small helper that finds this client's character. In `Scripts/Client`, create the file `LocalPlayer.cs` (right-click → **Create → C# Client System**, then replace the contents):

```csharp
using MultiEngine;

namespace FirstGame;

static class LocalPlayer
{
    /// <summary>The character this client controls, or EntityId.None until the server has sent it.</summary>
    public static EntityId Find(World world, ClientNet net)
    {
        foreach (var e in world.Query<CharacterController>())
            if (net.IsMine(e)) return e;
        return EntityId.None;
    }
}
```

Now a **C# Client System** `PlayerInput`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class PlayerInput : ClientSystem
{
    public override void OnTick(float dt)
    {
        Vector2 move = Input.Action("Move").Vector;   // X right, Y forward, length 0..1
        bool jump = Input.Action("Jump").Triggered;

        // "forward" is where the camera looks, flattened onto the ground
        Vector3 forward = -Vector3.UnitZ, right = Vector3.UnitX;
        var camera = Camera.FindActive(World);
        if (camera.IsValid)
        {
            var view = World.Get<Transform>(camera);
            forward = Flat(view.Forward);
            right = Flat(view.Right);
        }
        Net.SetMoveIntent(right * move.X + forward * move.Y, jump);
    }

    static Vector3 Flat(Vector3 v)
    {
        v.Y = 0;
        return v.LengthSquared() > 1e-6f ? Vector3.Normalize(v) : Vector3.Zero;
    }
}
```

`Net.SetMoveIntent` is all the networked movement code you write. The engine moves the character on the client at once (no waiting for the server), sends the same input to the server, and the server runs the movement with the same physics code. When the results differ (someone blocked the player, the server teleported them), the client corrects itself and smooths the jump. The server takes nothing on trust: it only receives a direction and computes the position itself.

Press **F5**, click into the **Game** window (so the keyboard goes to the game) and run. **Esc** gives the mouse back to the editor.

## A follow camera

The camera stays where it is, so the character soon runs out of view. A **C# Client System** `FollowCamera`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class FollowCamera : ClientSystem
{
    static readonly Vector3 Offset = new(0, 6, 9);   // behind and above the character

    public override void OnTick(float dt)
    {
        var player = LocalPlayer.Find(World, Net);
        var camera = Camera.FindActive(World);
        if (!player.IsValid || !camera.IsValid) return;

        Net.TryGetInterpolated(player, out var target, out _);   // where the character is drawn this frame
        ref var view = ref World.Get<Transform>(camera);
        view.Position = target + Offset;
        view.LookAt(target + new Vector3(0, 1, 0));
    }
}
```

The camera is a `ClientOnly` entity, so every client moves its own copy and nothing goes over the network. `TryGetInterpolated` gives the position where the character is drawn in this frame (for your own character: the predicted one), so the camera does not jitter.

## Two players

1. **Window → Multiplayer → Play Settings**: **Clients** = 2. Simulated latency and packet loss are here too: try 100 ms and 5% to see how the game behaves on a real network.
2. **F5**. The **Game** window's toolbar picks which client you watch and control.
3. Run with one client, then switch to the other: it sees the first character, smoothly interpolated despite the latency.

By the way: the **Network** window (Window → Multiplayer → Network) shows each client's kB/s, visible entities and prediction corrections.

## More

[World.Instantiate](api:World.Instantiate), [World.SetOwner](api:World.SetOwner), [ServerNet.SetViewer](api:ServerNet.SetViewer), [ClientNet.SetMoveIntent](api:ClientNet.SetMoveIntent), [ClientNet.IsMine](api:ClientNet.IsMine), [CharacterController](api:CharacterController), [Camera](api:Camera), [Input](api:Input), manual: [Input and cameras](input-and-cameras.md), package page [Physics](package:me.physics).

## Next

Players can run, but there is nothing to do. In the [next part](coins.md) you scatter coins to collect.
