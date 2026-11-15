# 2. Your first script

You write a `Spinner` component (data: how fast to turn) and a server system that turns every entity with that component. Along the way you see how a change on the server reaches the clients, and how code reloads without stopping the game.

## The component: data

1. In the **Project** window, open the folder `Scripts/Shared`.
2. Right-click → **Create → C# Component**, name it `Spinner`. The file opens in the built-in code editor.
3. Replace its contents:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>Turns the entity around the vertical axis.</summary>
[Component]
public partial struct Spinner : IComponent
{
    /// <summary>How fast to turn (degrees per second in the Inspector).</summary>
    [Degrees] public float Speed;

    public Spinner() { Speed = 1.5f; }   // the value when the component is added
}
```

4. **Ctrl+S**. The editor compiles the scripts by itself (progress in the status bar, errors in the Console).

A component is a `partial struct` with the `[Component]` attribute: data only, no logic. `partial` is needed because the engine's generator writes the rest (saving, networking, the description the Inspector uses). Fields can be numbers, `bool`, `Vector3`, `EntityId`, `AssetRef`, enums and short text (`FixedString64`), but not classes or lists: component data lives in the engine's memory, not in C#.

## Add it to a cube

1. **Entity → 3D Object → Cube**, name it `Spinny` and put it above the floor (Position `0, 1, 0`).
2. In the Inspector, **Add Component → FirstGame → Spinner**. Game components are grouped by namespace; the engine's own are in the **Engine** group.

The cube now *has* a turning speed, but nothing reads it. That is what systems are for.

## The system: logic

1. In `Scripts/Server`, right-click → **Create → C# Server System**, name it `SpinnerSystem`.
2. Contents:

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class SpinnerSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Spinner>())
        {
            float speed = World.Get<Spinner>(e).Speed;
            ref var t = ref World.Get<Transform>(e);
            t.Yaw += speed * dt;   // turn around the vertical axis
        }
    }
}
```

3. **Ctrl+S**, wait for the compile and press **F5**. The cube turns.

What happens here:

- The engine creates one instance of every class derived from `ServerSystem` and calls `OnTick` every server tick (20 times a second by default). Nothing has to be registered.
- `World.Query<Spinner>()` gives every entity with that component (without allocating anything, and the loop may create or destroy entities).
- `Yaw` is the rotation around the vertical axis in radians. The rotation itself is stored as a quaternion (`Transform.Rotation`), so the angle may keep growing: clients see the right rotation.
- `World.Get<T>` returns a **reference** (`ref`) to the data in the engine's memory. Writing through it changes the real state, and on the server that is all it takes for the change to reach the clients.

## What the clients see

While playing, switch the Hierarchy to the client and select `Spinny`:

- `Transform` is there and its rotation changes: the fields of `Transform` have `[Sync]`, so the server sends them to clients.
- `Spinner` is **not** there: none of its fields has `[Sync]`, so the component exists only on the server.

That is replication: you mark the fields a client should know, and the engine sends only what changed, only to the clients that can see the entity.

| Attribute | When |
|---|---|
| `[Sync(SyncMode.Unreliable)]` | values that change all the time (position): a lost packet does no harm, a newer value follows |
| `[Sync(SyncMode.Reliable)]` | rare changes that must not get lost (health, level) |
| `[Sync(SyncMode.OwnerOnly)]` | only for the player the entity belongs to (gold, inventory) |
| no `[Sync]` | server only (AI state, timers, secrets) |

## Live code reload

Without stopping the game, change the multiplier in `SpinnerSystem` to `speed * 3 * dt` and save. After the compile the cube turns faster and the game goes on.

- Changes to **systems** apply at once, while playing.
- Changes to **components** (new fields) apply after you stop the game.
- A system is created anew on every reload, so **keep game state in components, not in system fields**. The code editor underlines a system field that would break this (rule [ME107](rules.md#ME107)).

## Exercise

A turning cube is pure decoration: it does not affect gameplay, yet the server sends its rotation over the network every tick. Decorations are better done on the client:

1. Add **Engine → ClientOnly** to `Spinny`. The server stops creating this entity and every client makes its own copy (like the camera).
2. In `Scripts/Client`, create a **C# Client System** `SpinnerClientSystem : ClientSystem` with the same `OnTick`.

The rotation is smooth every frame (instead of 20 times a second) and uses no bandwidth. A `ClientOnly` entity gets its data straight from the scene, so `Speed` needs no `[Sync]`.

## More

[ComponentAttribute](api:ComponentAttribute), [SyncAttribute](api:SyncAttribute), [ServerSystem](api:ServerSystem), [World.Query](api:World.Query), [World.Get](api:World.Get), [Transform](api:Transform), manual: [C# scripting](scripting.md).

## Next

In the [next part](player.md) you add a character the player controls.
