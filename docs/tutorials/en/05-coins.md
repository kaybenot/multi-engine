# 4. Coins

Coins lie around the level. A player walks up and presses **E**; the server checks that they really are close, takes the coin away and adds it to their score. Only the owner sees their score, and other players nearby are told that someone picked something up.

You use all three ways the engine passes information around:

| You need | Use | Here |
|---|---|---|
| state that lasts and should be visible | a **component** (`[Sync]`) | `Coin`, `Score` |
| to tell the other side something (client ↔ server) | an **RPC message** | `PickUp`, `CoinPicked` |
| to tell the rest of the code on the same side something | an **event** | `CoinCollected` |

## Data and messages

In `Scripts/Shared`, create a **C# Component** `Coins` and replace its contents. One file can hold several types:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>A coin to collect.</summary>
[Component]
public partial struct Coin : IComponent
{
    [Sync(SyncMode.Reliable)] public int Value;   // clients need to know it is a coin, too
    public Coin() { Value = 1; }
}

/// <summary>A player's score, on their character.</summary>
[Component]
public partial struct Score : IComponent
{
    [Sync(SyncMode.OwnerOnly)] public int Coins;   // only the owner knows their score
}

/// <summary>Client → server: "I want to pick up this coin".</summary>
[ServerRpc] public partial record PickUp(EntityId Coin);

/// <summary>Server → clients nearby: "someone picked up a coin".</summary>
[ClientRpc] public partial record CoinPicked(EntityId Coin, int Value);
```

You write no serialization, packet ids or registration: the generator makes them from the declarations. The attribute sets the message's direction, and the code editor underlines sending or handling it on the wrong side.

## The coin prefab

1. **Entity → 3D Object → Cube**, name it `Coin`, Scale `0.5, 0.5, 0.5`, Position Y `0.5`, a yellow **Tint**.
2. **Add Component → FirstGame → Coin**.
3. Right-click → **Create prefab**.
4. Place a few coins: select `Coin` and press **Ctrl+D** (duplicate), then move the copy with tool W. You can also drag `Coin.prefab` from the Project window straight onto the floor in the Scene.

## A score on the character

In `PlayerSpawnSystem` (from the previous part), right after `Net.SetViewer(player, hero);`, add:

```csharp
World.Add(hero, new Score());
```

## The pick-up key

1. **Window → General → Input Actions**. Select the `Player` map.
2. **+** next to the actions adds one: name `Interact`, type **Button**.
3. Right-click the action → **Add binding**, then **Listen** and press **E**. You can add a second binding, e.g. a gamepad button.

The changes save themselves to `ProjectSettings/Input.json` and apply at once, even in a running game. After the next script build the code also has its name: `InputActions.Player.Interact`.

## Server: check and collect

In `Scripts/Server`, create a **C# Event** `CoinCollected`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>A coin was collected (server only, not sent over the network).</summary>
[Event]
public partial struct CoinCollected : IEvent
{
    public EntityId Character;
    public int Value;
}
```

And a **C# Server System** `CoinSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class CoinSystem : ServerSystem
{
    const float PickUpRange = 2.5f;

    [Handler]
    void OnPickUp(Player from, PickUp msg)
    {
        // A message from a client is only a request. Check everything it could make up.
        var hero = Net.ViewerOf(from);
        if (!World.IsAlive(msg.Coin) || !World.Has<Coin>(msg.Coin) || !World.Has<Score>(hero)) return;
        var heroPosition = World.Get<Transform>(hero).Position;
        var coinPosition = World.Get<Transform>(msg.Coin).Position;
        if (Vector3.Distance(heroPosition, coinPosition) > PickUpRange) return;   // too far

        int value = World.Get<Coin>(msg.Coin).Value;
        World.Destroy(msg.Coin);                      // disappears on every client
        World.Get<Score>(hero).Coins += value;        // reaches only the owner (OwnerOnly)
        Events.Emit(new CoinCollected { Character = hero, Value = value });
        Net.SendNearby(hero, new CoinPicked(msg.Coin, value));
    }
}
```

`[Handler]` with the parameters `(Player from, PickUp msg)` receives a message from a client. The client is not trusted: it can only *ask* for the coin, and whether it gets it is decided on the server. Everything else is designed the same way: attacks, trading, using items.

## An event: the rest of the server reacts

`CoinSystem` does not know who else cares about coins: quests, achievements, statistics. It only emits an event, and any system on the same side can react. A **C# Server System** `CoinStatsSystem`:

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class CoinStatsSystem : ServerSystem
{
    [Handler]
    void OnCoinCollected(in CoinCollected e)
    {
        var owner = World.OwnerOf(e.Character);
        Log.Info($"{owner} picked up a coin, total: {World.Get<Score>(e.Character).Coins}");
    }
}
```

`[Handler]` with an `in CoinCollected` parameter receives an event. It runs right after the system that emitted the event finishes its method, so it can safely create and destroy entities.

## Client: the request and the feedback

A **C# Client System** `CoinClient`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class CoinClient : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (!Input.Action(InputActions.Player.Interact).Triggered) return;
        var hero = Net.OwnCharacter;
        if (!hero.IsValid || !Net.TryGetInterpolated(hero, out var heroPosition, out _)) return;

        // the nearest coin in range
        EntityId best = EntityId.None;
        float bestDistance = 2.5f;
        foreach (var coin in World.Query<Coin>())
        {
            float d = Vector3.Distance(heroPosition, World.Get<Transform>(coin).Position);
            if (d < bestDistance) { best = coin; bestDistance = d; }
        }
        if (best.IsValid) Net.Send(new PickUp(best));
    }

    [Handler]
    void OnCoinPicked(CoinPicked msg) => Log.Info($"Someone nearby picked up a coin (+{msg.Value})");

    public override void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask)
    {
        if (type.Is<Score>() && Net.IsMine(entity))
            Log.Info($"My coins: {World.Get<Score>(entity).Coins}");
    }
}
```

Run with two clients, walk up to a coin and press **E**. The Console shows:

- for the collector: `My coins: 1` (only they received the new `Score`),
- for both: `Someone nearby picked up a coin` (the `SendNearby` message),
- on the server: `Player1 picked up a coin, total: 1` (the event).

Select the second player's character on the first client: it has a `Score` component, but its fields never arrive (`OwnerOnly`).

> **Window → Analysis → Events** (Ctrl+8) shows every event while playing: who emitted it, who received it and with what values. It can also pause the game when a chosen event fires.

## Exercise

The coins run out. Make a `CoinSpawner` component (the coin prefab and a countdown to the next one) on a server-only marker, and a system that creates a coin with `World.Instantiate` every few seconds while there are fewer than five. Keep the countdown in the component, not in a system field.

## More

[ServerRpcAttribute](api:ServerRpcAttribute), [ClientRpcAttribute](api:ClientRpcAttribute), [HandlerAttribute](api:HandlerAttribute), [ServerNet.SendNearby](api:ServerNet.SendNearby), [EventBus](api:EventBus), [ClientSystem.OnComponentChanged](api:ClientSystem.OnComponentChanged), engine guide: [Events (Event Bus)](engine.md#zdarzenia-event-bus).

## Next

In the [last part](saving-and-build.md) the score survives a server restart, and the game runs without the editor.
