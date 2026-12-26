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

A component is a struct with the [Component](api:ComponentAttribute) attribute. It must be `partial` (the generator adds the rest) and hold only data without references: numbers, `bool`, `Vector3`, [EntityId](api:EntityId), [AssetRef](api:AssetRef), [FixedString64](api:FixedString64), [Curve](api:Curve), enums, other such structs.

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

[Sync](api:SyncAttribute) decides what reaches clients ([SyncMode](api:SyncMode)): `Unreliable` for things that change all the time (position), `Reliable` for rare changes that must not be lost (HP), `OwnerOnly` for the owner's private data (gold). Fields without `[Sync]` exist only on the server. [Quantize](api:QuantizeAttribute) sends `float` and `Vector3` with fewer bits (values outside the range are clamped); [Angle](api:AngleAttribute) marks an angle in radians, which is wrapped into the range instead, so a server that keeps adding to it is seen correctly by clients. The code editor hints at floats that change often and are sent in full (rule [ME110](rules.md#ME110)).

When a player's connection has no room for everything, the closest entities and the ones that waited longest go first. A component can say that it matters more, with [NetPriority](api:ComponentAttribute.NetPriority): `[Component(NetPriority = 4)]` for a projectile, `[Component(NetPriority = 0.5f)]` for the state of a decoration (1 is normal).

Component data lives in the world's (C++) memory. [World.Get](api:World.Get) returns a `ref`, so writing through it changes the real state — on the server, that is all replication needs:

```csharp
ref var health = ref World.Get<Health>(target);
health.Current -= 10;
```

The `ref` stays valid until a component of that type is added or removed, or the entity is destroyed. Don't keep it across frames.

### Curves

A [Curve](api:Curve) field is a value that changes along something: damage over distance, a jump's height over time, a price over the level. Draw it in the inspector (click the field) and read it with [Evaluate](api:Curve.Evaluate):

```csharp
[Component]
public partial struct Gun : IComponent
{
    [Sync(SyncMode.Reliable)] public Curve DamageOverDistance;

    public Gun() => DamageOverDistance = Curve.Lines((0, 40), (20, 40), (60, 10));
}

float damage = World.Get<Gun>(gun).DamageOverDistance.Evaluate(distance);
```

`Curve.Lines`, `Curve.Smooth`, `Curve.Steps` and `Curve.EaseInOut` make curves in code, `new Curve(keys, before, after)` takes every detail of the keys ([CurveKey](api:CurveKey)). What a curve does before its first and after its last key is part of it ([CurveWrap](api:CurveWrap)): hold the value, repeat, go back and forth or go straight on, so one curve can be a day's light or a pulse that never ends.

A curve never changes; assign the field another one. It has any number of keys, reading it allocates nothing, and copying it costs as much as copying a number, because equal curves are kept once per process. They stay there until the process ends, so do not make thousands of different curves while playing: scale the time or the value instead. A curve cannot be in a message or inside another struct of a component; send what the curve is read with (the distance, the time).

### Curves in space

A [Spline](api:Spline) is a curve through points in the world: rails that bodies ride on, the way of a camera, a cable, a road. **Entity → Spline** makes one; its points are edited in the scene view with the **Curve points** tool, or in the inspector. [Splines](api:Splines) makes curves in code and finds places along them, on the server and on clients. Distances are in meters along the curve:

```csharp
var way = Splines.Create([new(0, 2, 0), new(10, 3, -5), new(20, 2, 0)]);
var place = Splines.Place(way, 4f);            // position, rotation (looking along it) and direction, 4 m from the start
float length = Splines.Length(way);
float at = Splines.Closest(way, hero);         // how far along the nearest place to a position is
```

Its [Kind](api:SplineKind) says how it goes from point to point:

| Kind | The curve |
|---|---|
| `CatmullRom` (Smooth) | through every point, smooth by itself; the one to start with |
| `Bezier` (With handles) | through every point; each has two handles that say which way and how far it swings. A point's handles are worked out by themselves, in one line, or each their own way for a corner |
| `BSpline` (Smoothest) | near the points, only through the first and the last one: its bend never changes suddenly, for cameras and fast tracks |
| `Linear` (Straight) | straight from point to point |
| `UniformCatmullRom` (Even shares) | through every point, swinging wider where they are unevenly far apart: what roads and rivers of terrains are |

A curve has any number of points: a component holds 32 and `Next` leads to an entity with more, which `Splines` and the editor take care of. The points are in the entity's space, so moving the entity moves the curve. [Tools along a curve](package:me.splines) places models along one, bends a model to it and moves entities on it.

### Groups in the editor

**Add Component** in the inspector (and the **Component** menu) shows the components as a tree: first **Game (C#)** with the game's groups, then the engine's groups (Rendering, Rendering / Lights, Physics, Navigation, Audio, …). A game component's group is the `Category` of its attribute, path parts separated by `/`:

```csharp
[Component(Category = "Combat/Weapons")]   // Game (C#) > Combat > Weapons
public partial struct Ammo : IComponent
{
    [Sync(SyncMode.Reliable)] public int Count;
}
```

Without `Category` a component goes to **Other**. It works the same for components of the project's packages (`Packages/<id>/Scripts`). The category is for the editor only: changing it changes nothing in saved scenes, on the network or in the client / server schema check. Searching in the popup flattens the tree (it matches the component's name, its type name and its group), Enter adds the first result; the arrow keys open and close groups, and which ones are open is remembered.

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

[World.Query](api:World.Query) (with one, two or three components) allocates nothing, and the loop may create and destroy entities: it walks the entities that matched when it started, skipping those that lost a component on the way.

Keep game state in components, not in system fields: a hot reload re-creates systems and only component data survives (the analyzer reminds you with rule [ME107](rules.md#ME107)). State of the whole game (a round timer, a spawner's settings) goes into a component of one entity: [World.GetSingleton](api:World.GetSingleton) returns it. `World`, `Net` and the rest are set after the system is created, so use them from `OnStart` on, not in a constructor ([ME106](rules.md#ME106)).

Systems may use `async` / `await` (e.g. to load from the [database](data.md)), in every method and in `[Handler]` methods of messages and events alike. The code after an `await` comes back to the world's thread at the start of the next tick (server) or frame (client), so it can use `World` and `Net` as usual. If the world stops or the code is hot reloaded meanwhile, it does not continue. The one exception is `ConfigureAwait(false)`: the code after it runs on another thread ([ME109](rules.md#ME109)).

## Places far from the origin

[Transform.Position](api:Transform) is a [WorldPosition](api:WorldPosition). It has `X`, `Y`, `Z` and works like a `Vector3`: assign one, add a step, pass it where a `Vector3` is expected. Next to the three floats it keeps what rounding them left out, so it is exact at any distance. A plain float has steps of 1 mm at 16 km, 8 mm at 100 km and 6 cm at 1000 km, and slow things would stutter or stop there.

In a small world nothing needs care. In a very large one, keep places as `WorldPosition` and turn them into a `Vector3` only when they are near each other:

```csharp
WorldPosition home = World.Get<Transform>(house).Position;    // exact: WorldPosition, not Vector3
Vector3 way = World.Get<Transform>(player).Position - home;   // the difference of two places is a Vector3, and exact
float distance = WorldPosition.Distance(home, World.Get<Transform>(player).Position);
```

`Vector3 p = transform.Position` still compiles and rounds to the nearest float. Only a condition that mixes the two types needs help, because the compiler cannot choose between them (error CS0172, for example in a project from engine 0.7). Give both sides the same type:

```csharp
var at = World.IsAlive(target) ? World.Get<Transform>(target).Position : WorldPosition.Zero;    // not Vector3.Zero
```

`WorldPosition.FromDoubles` and `ToDoubles` are for your own maths and files. A component field of type `WorldPosition` is saved and replicated like any other. How far out positions are sent over the network is Project Settings → Network → World size (16 km by default).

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

## Maps and instances

A server runs **maps** (Project Settings → Maps): each is one or more scenes plus how many copies of it run (one shared world, channels, a copy per party or per player). A running copy is a **map instance** with its own world, and every [ServerSystem](api:ServerSystem) exists once per instance. Players start in the default map; game code moves them with [Maps.Transfer](api:Maps.Transfer). The client loads the new map (behind a [loading screen](loading-screens.md)) and the player's entity — the one they own and see from ([SetViewer](api:ServerNet.SetViewer)) — goes along, with everything attached to it (a weapon in its hand, see [Attachment](api:Attachment)):

```csharp
public sealed class PortalSystem : ServerSystem
{
    [Handler]
    void OnEnterPortal(Player from, EnterPortal msg) =>
        Maps.Transfer(from, "Dungeon_Crypt", InstanceSelector.Party(msg.Party), spawnPoint: "Entrance");

    public override void OnPlayerLeaving(Player player) { /* the entity still exists here */ }
    public override void OnPlayerArrived(Player player, EntityId entity) { /* came from another map */ }
}

[OnMaps("Dungeon_*")]                 // created only in instances of the dungeons
public sealed class TrapSystem : ServerSystem { /* ... */ }
```

| Want | Use |
|---|---|
| where this code runs | [CurrentWorld.Instance](api:CurrentWorld.Instance) / [Maps.Current](api:Maps.Current) ("Dungeon_Crypt#3") |
| who came and went | the events [PlayerEntered](api:PlayerEntered) and [PlayerLeft](api:PlayerLeft) (`[Handler] void OnEntered(in PlayerEntered e)`) |
| a system in some maps only | [OnMaps](api:OnMapsAttribute) with `*` / `?` patterns (client systems run only while their client is in such a map) |
| the client changed maps | the event [MapChanged](api:MapChanged) |
| a player sees the map after the loading screen | the event [PlayerLoaded](api:PlayerLoaded), [Net.IsLoading](api:ServerNet.IsLoading) |
| all instances, open / close / lock one | [Maps.Instances](api:Maps.Instances), [Maps.Open](api:Maps.Open), [Maps.Close](api:Maps.Close), [Maps.SetLocked](api:Maps.SetLocked) |
| a spawn point of a map | [Maps.GetSpawnPoint](api:Maps.GetSpawnPoint) |

**Global systems** ([GlobalSystem](api:GlobalSystem)) belong to the whole server process instead of a map: chat across maps, parties, matchmaking. There is one of each, whatever the number of instances; they hear about every player and every message, and send to players wherever they are ([GlobalNet](api:GlobalNet)). Their `World` is the process's own and is never replicated.

**Instances tick side by side** on several threads (Project Settings → Network → Map instances), each on one thread at a time, while global systems run before them on the server's thread. So a server system should keep to its own world: `static` fields shared by instances need a lock, or belong in a global system. What a server system asks of the process — [Maps.Transfer](api:Maps.Transfer), [Maps.Open](api:Maps.Open), [Maps.Close](api:Maps.Close), [Maps.SetLocked](api:Maps.SetLocked), kicks, messages to players elsewhere — happens after its instance's tick, in the same order whatever the number of threads; until then the player is still here. An instance without players ticks less often (every Nth tick, the same setting): its time runs slower until someone comes.

## Hot reload

Saving a file in `Scripts/` compiles the scripts and reloads them without closing the editor. In play mode, changes to systems apply right away, changes to component layouts after you stop. `[Handler]` subscriptions are re-bound automatically; repeat what you do in `OnStart` in [OnReload](api:GameSystem.OnReload).
