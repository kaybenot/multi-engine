# C# scripting

A Multi Engine game is data and systems (ECS). An **entity** is an id ([EntityId](api:EntityId)), a **component** is data of an entity, a **system** is code that processes the entities with certain components every tick. The server is authoritative: it runs all the game logic, and clients receive what they can see and present it to the player.

Scripts live in three C# projects in the game's `Scripts/` folder:

| Folder | Project | What goes there | Who gets it |
|---|---|---|---|
| `Scripts/Shared` | `Game.Shared` | components, messages, events used by both sides | server and client |
| `Scripts/Server` | `Game.Server` | game logic ([ServerSystem](api:ServerSystem)) | server only |
| `Scripts/Client` | `Game.Client` | presentation, input, UI ([ClientSystem](api:ClientSystem)) | client only |

Create a script in the editor (Project → Create) or as a plain file. In the code editor you can also type `component`, `serversystem`, `clientsystem`, `serverrpc`, `clientrpc` or `event` and pick the ready-made template from the completion list.

## Components

A component is a struct with the [Component](api:ComponentAttribute) attribute. It must be `partial` (the generator adds the rest) and hold only data without references: numbers, `bool`, `Vector3`, [EntityId](api:EntityId), [AssetRef](api:AssetRef), [FixedString64](api:FixedString64), enums, other such structs.

```csharp
[Component]
public partial struct Health : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;   // clients see it
    [Sync(SyncMode.Reliable)] public int Max;
    public float RegenTimer;                        // server only

    public Health() { Current = Max = 100; }        // defaults shown in the editor
}
```

[Sync](api:SyncAttribute) decides what reaches clients ([SyncMode](api:SyncMode)): `Unreliable` for things that change all the time (position), `Reliable` for rare changes that must not be lost (HP), `OwnerOnly` for the owner's private data (gold). Fields without `[Sync]` exist only on the server. [Quantize](api:QuantizeAttribute) sends `float` and `Vector3` with fewer bits.

Component data lives in the world's (C++) memory. [World.Get](api:World.Get) returns a `ref`, so writing through it changes the real state — on the server, that is all replication needs:

```csharp
ref var health = ref World.Get<Health>(target);
health.Current -= 10;
```

The `ref` stays valid until a component of that type is added or removed, or the entity is destroyed. Don't keep it across frames.

## Systems

A system is a class deriving from [ServerSystem](api:ServerSystem) or [ClientSystem](api:ClientSystem). The engine creates one instance per world and calls it:

```csharp
public sealed class RegenSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Health>())
        {
            ref var h = ref World.Get<Health>(e);
            if (h.Current < h.Max) h.Current++;
        }
    }
}
```

The main entry points: [OnStart](api:GameSystem.OnStart), [OnTick](api:GameSystem.OnTick), [OnPlayerConnected](api:ServerSystem.OnPlayerConnected) (server), [OnEntitySpawned](api:ClientSystem.OnEntitySpawned) and [OnComponentChanged](api:ClientSystem.OnComponentChanged) (client). [UpdateOrder](api:UpdateOrderAttribute) sets the order of systems.

Keep game state in components, not in system fields: a hot reload re-creates systems and only component data survives (the analyzer reminds you with rule [ME107](rules.md#ME107)). `World`, `Net` and the rest are set after the system is created, so use them from `OnStart` on, not in a constructor ([ME106](rules.md#ME106)).

Systems may use `async` / `await` (e.g. to load from the [database](data.md)). The code after an `await` comes back to the world's thread at the start of the next tick (server) or frame (client), so it can use `World` and `Net` as usual. If the world stops or the code is hot reloaded meanwhile, it does not continue. The one exception is `ConfigureAwait(false)`: the code after it runs on another thread ([ME109](rules.md#ME109)).

## Messages (RPC)

A message is a `partial record` with [ServerRpc](api:ServerRpcAttribute) (client → server) or [ClientRpc](api:ClientRpcAttribute) (server → clients). The generator writes the serialization.

```csharp
[ServerRpc] public partial record CastHeal(EntityId Target);
[ClientRpc] public partial record Healed(EntityId Target, int Amount);
```

Sending: [ClientNet.Send](api:ClientNet.Send) on a client; [ServerNet.Send](api:ServerNet.Send), [SendNearby](api:ServerNet.SendNearby) or [Broadcast](api:ServerNet.Broadcast) on the server. Receiving: a [Handler](api:HandlerAttribute) method in a system of the receiving side:

```csharp
// server
[Handler] void OnCastHeal(Player from, CastHeal msg) { ... }

// client
[Handler] void OnHealed(Healed msg) { ... }
```

The analyzer checks handler shapes and message directions as you type ([ME101–ME104](rules.md)). Treat what a client sends as untrusted: always validate it on the server.

## Events

An event ([Event](api:EventAttribute)) tells the other systems **of the same world** that something happened. It never travels over the network.

```csharp
[Event]
public partial struct Died : IEvent { public EntityId Entity; }

Events.Emit(new Died { Entity = e });                         // emit
[Handler] void OnDied(in Died e) { ... }                      // handle (push)
foreach (ref readonly var d in Events.Read<Died>()) { ... }   // read (pull)
```

Details: [EventBus](api:EventBus).

## Hot reload

Saving a file in `Scripts/` compiles the scripts and reloads them without closing the editor. In play mode, changes to systems apply right away, changes to component layouts after you stop. `[Handler]` subscriptions are re-bound automatically; repeat what you do in `OnStart` in [OnReload](api:GameSystem.OnReload).
