# Netcode

The multiplayer core of the engine. The **server is authoritative**: it runs the game logic and owns the state; clients send what the player wants to do and receive what they can see. Everything that travels between them goes through this package:

- **Replication** of components: fields marked [Sync](api:SyncAttribute) reach clients automatically, only for entities within the *view distance* of the player (interest management), as deltas against what the client already has, quantized ([Quantize](api:QuantizeAttribute)) and packed into a per-tick budget.
- **Messages (RPC)**: [ServerRpc](api:ServerRpcAttribute) from a client to the server, [ClientRpc](api:ClientRpcAttribute) from the server to clients, received by [Handler](api:HandlerAttribute) methods.
- **Prediction** of the player's own character: the client moves it at once, the server confirms or corrects (with smoothing).
- **Play mode**: the editor runs a server and several clients in one process over an in-memory network with simulated latency, jitter and packet loss (Play settings panel).

The transport is separate: [UDP transport (ENet)](package:me.net.enet) in game builds, the in-memory one in the editor.

## Usage example

A chat in three files (the **Chat** sample below has it ready to import). Messages are partial records; the source generator writes their serialization:

```csharp
// Scripts/Shared/ChatMessages.cs
[ServerRpc] public partial record SayRequest(FixedString64 Text);       // client -> server
[ClientRpc] public partial record ChatLine(Player From, FixedString64 Text); // server -> clients
```

The server validates what a client sends (never trust a client) and broadcasts it:

```csharp
// Scripts/Server/ChatServerSystem.cs
public sealed class ChatServerSystem : ServerSystem
{
    [Handler]
    void OnSay(Player from, SayRequest msg)
    {
        string text = ((string)msg.Text).Trim();
        if (text.Length > 0) Net.Broadcast(new ChatLine(from, text));
    }
}
```

A client sends on a key press and logs what arrives:

```csharp
// Scripts/Client/ChatClientSystem.cs
public sealed class ChatClientSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.WasPressed(Key.T)) Net.Send(new SayRequest("hello"));
    }

    [Handler] void OnChatLine(ChatLine line) => Log.Info($"<{line.From}> {line.Text}");
}
```

State that everybody should see is a component, not a message:

```csharp
[Component]
public partial struct Health : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;  // every client that sees the entity gets it
    [Sync(SyncMode.OwnerOnly)] public int Gold;    // only the owning player's client
    public float RegenTimer;                       // server only
}
```

Change it on the server through `ref` ([World.Get](api:World.Get)); replication picks the change up by itself.

## Maps and instances

A **map** is one or more scenes plus how the server runs copies of it. Each map is a file in the project's `Assets` (`Assets/Maps/Dungeon_Crypt.map`; the map is called by the file's name), and **Project Settings → Maps** lists the project's maps and the default one, where players start. A running copy is a **map instance**, with its own world; the map's **policy** decides how many there are:

| Policy | Instances |
|---|---|
| Shared | one world for everybody |
| Channels | a new channel whenever the open ones are full (max players; 100 when 0) |
| PerParty | one per party |
| Personal | one per player |
| Manual | only the ones game code or the editor opens |

A map also has spawn points, whether its instances stay open when empty (persistent) or close after a while, and whether it streams (an open world split into cells). The game server takes `--map Name` to start players in another map, or `--scene Assets/Scenes/X.scene` to run one scene as a map. Projects from before maps run their startup scene as the map "Main" until the maps are saved in Project Settings.

**Open worlds.** A map with streaming on is split into square cells (Project Settings → Maps → Open world): its entities are kept per cell next to the map file (`Assets/Maps/<map>.cells/`), the editor edits all of them or a region (the cell map in the map's settings) and saves every cell back. The server loads every cell; a client loads the cells around its camera in the background: near ones with colliders, farther ones without, far ones as a baked HLOD (one merged, simplified mesh per cell: **Build HLODs**); the terrain covers the horizon. F3 in the game client (Play Settings → Streaming overlay in the editor) shows the loaded cells, their memory and loading times.

## Settings

Project Settings → **Network**: UDP port, tick rate (20 Hz by default), view distance, maximum players, snapshot budget (bytes per client per tick), the interpolation delay of clients and sleeping cells (cell size, how long a cell stays awake after the last player left, how often far cells tick). Project Settings → **Prediction**: when and how smoothly a client corrects its predicted character.

| You want | Use |
|---|---|
| send to one player / everybody near an entity / everybody | [ServerNet.Send](api:ServerNet.Send), [SendNearby](api:ServerNet.SendNearby), [Broadcast](api:ServerNet.Broadcast) |
| which entity a player looks from (view distance center) | [ServerNet.SetViewer](api:ServerNet.SetViewer) |
| an entity sent to everybody regardless of distance | the [AlwaysRelevant](api:AlwaysRelevant) component |
| a different view distance for one entity (a landmark seen from afar, a pebble only up close) | the [Relevance](api:Relevance) component: its radius instead of the view distance (server only; a change counts from the next tick) |
| skip work where no player is (sleeping cells) | [Simulation.ShouldTick](api:Simulation.ShouldTick) / [Simulation.Lod](api:Simulation.Lod); catch up in a handler of the [CellWoke](api:CellWoke) event. NPC characters in sleeping cells stand still by themselves |
| a scene entity on the server only (spawner, start point) | the `ServerOnly` component (Entity → Server-only Marker) |
| a scene entity on clients only, each with its own copy (camera, decoration, effects) | the `ClientOnly` component (Entity → Camera adds it): the server does not create it, every client creates it with a local id before the game code starts |
| level geometry that never moves and has no game data (terrain, rocks, buildings, trees) | the [Static](api:Static) component (Inspector → **Mark Static**, Hierarchy → **Select Static candidates**; new terrains have it): never replicated, so it costs no bandwidth. The server and every client load it from the scene themselves; the server keeps only what it simulates with (colliders, terrain, water), clients keep everything, with local ids |
| move the player's character with prediction | [ClientNet.SetMoveIntent](api:ClientNet.SetMoveIntent) + a CharacterController ([Physics](package:me.physics)) |
| a smooth position of a remote entity between snapshots | [ClientNet.TryGetInterpolated](api:ClientNet.TryGetInterpolated) |

## In C++: hooking into server and client worlds

A native package hears about every map instance (a server world) and client world created in its process by also deriving from `me::NetcodeHooks` (`onServerCreated` is for the server process as a whole) - that is how [Physics](package:me.physics) gives each world its simulation:

```cpp
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/MapInstance.h"

class StatsPackage final : public me::Package, public me::NetcodeHooks {
    // a server runs any number of map instances (channels, dungeons): each has its own World
    void onInstanceCreated(me::MapInstance& instance) override { me::logInfo("{} up", instance.name()); }
    void onClientCreated(me::ClientHost& client) override { /* attach something to the client */ }
};
```

The package lists `"me.netcode"` in its `dependencies`, so it is loaded after it and the hooks are called in dependency order.
