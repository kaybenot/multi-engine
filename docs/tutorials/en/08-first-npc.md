# 7. A first NPC walking on a navigation mesh

An NPC appears on the board from the previous parts: it follows the nearest player and walks around obstacles. You do not write path finding or avoidance: the [Navigation](package:me.navigation) package does that. You prepare a **navigation mesh** (the surface NPCs walk on) and tell the NPC where to go.

| Term | What it is |
|---|---|
| **navigation mesh** | the walkable surface, made from the level's geometry (baked in the editor) |
| **agent** | an entity with a `NavAgent` component: the server's navigation system finds its path and moves it |
| **destination** | `Navigation.SetDestination(agent, point)`: the only thing game code does |

## Obstacles

The NPC has something to walk around only if something stands in its way.

1. **Entity → 3D Object → Cube**, name `Wall`, Scale `6, 2, 0.5`, somewhere between where the players start and the middle of the board.
2. **Add Component → Engine → Collider**, **Fit to model**.
3. Make two or three more obstacles (**Ctrl+D** and move the copy).

The navigation mesh is made from **Static** entities with a `Collider`: the part of the level that never moves. Select the floor and the obstacles in the Hierarchy and choose **Mark Static (part of the level, never sent)** from the context menu.

## Bake

**Window → Tools → Navigation** and **Bake**. After a moment the scene view shows the mesh: blue polygons on the floor, with holes around the obstacles (kept an agent's radius away). The window shows tiles, polygons and memory, and below the button notes, e.g. about colliders that are not Static and were left out.

Tick **Auto-bake**: from now on the tiles around anything you move are baked again a moment after the change. The mesh's files are next to the map (`Assets/Maps/<Map>.navmesh/`) and go into game builds.

## The NPC component

In `Scripts/Shared` create a **C# Component** `Npc`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>An NPC that follows the nearest player.</summary>
[Component]
public partial struct Npc : IComponent
{
    public float RepathTimer;   // seconds until it picks its destination again
}
```

No `[Sync]`: only the server knows this state. Clients see the NPC through `Transform` and `Model`, like any other entity.

## The NPC system

In `Scripts/Server` create a **Server System** `NpcSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace FirstGame;

public sealed class NpcSystem : ServerSystem
{
    public override void OnStart()
    {
        if (!World.Query<Npc>().IsEmpty) return;   // already there (the world outlives a hot reload)

        var npc = World.Create();
        World.Add(npc, new Transform { Position = new Vector3(4, 0, 4), Rotation = Quaternion.Identity, Scale = new Vector3(0.6f, 1.2f, 0.6f) });
        World.Add(npc, new Model { Tint = new Color32(230, 120, 40) });
        World.Add(npc, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3f, StoppingDistance = 1.5f });
        World.Add(npc, new Npc());
    }

    public override void OnTick(float dt)
    {
        foreach (var npc in World.Query<Npc>())
        {
            ref var state = ref World.Get<Npc>(npc);
            state.RepathTimer -= dt;
            if (state.RepathTimer > 0) continue;
            state.RepathTimer = 0.5f;   // a new destination twice a second, not every tick

            var position = World.Get<Transform>(npc).Position;
            if (NearestPlayer(position, out var target))
                Navigation.SetDestination(npc, target);
        }
    }

    // The players' characters are the entities with a CharacterController (part 3).
    bool NearestPlayer(Vector3 from, out Vector3 target)
    {
        target = default;
        float best = float.MaxValue;
        foreach (var hero in World.Query<CharacterController, Transform>())
        {
            var p = World.Get<Transform>(hero).Position;
            float d = Vector3.DistanceSquared(from, p);
            if (d < best)
            {
                best = d;
                target = p;
            }
        }
        return best < float.MaxValue;
    }

    [Handler]
    void OnFailed(in NavFailed e) => Log.Warn($"NPC {e.Entity} cannot go: {e.Reason}");
}
```

What happens here:

- `NavAgent` makes the entity an agent. `AgentType` is a type from **Project Settings → Navigation** (the default `Humanoid` has the size of the default `CharacterController`); `StoppingDistance` is how close to the destination counts as arrived — the NPC stops a meter and a half from the player.
- `Navigation.SetDestination` writes the destination into a `NavDestination` component. The server's navigation system (it runs after the C# systems, in the same tick) finds a path, leads the agent around obstacles and avoids other agents.
- The destination is refreshed twice a second: path finding has a fixed budget per tick (Project Settings → Navigation), so a thousand NPCs asking for a new path every tick would wait in a queue.
- `NavFailed` comes when an agent cannot start: there is no navigation mesh (a forgotten bake), or the agent or the destination is far from the mesh. `Reason` says why. A destination that cannot be reached all the way (the player stands on an obstacle nobody can climb) is not a failure: the agent walks as close as it can and ends `Arrived` with the reason `Partial`.

You read an agent's state from `NavAgentState`: `Status` (`Moving`, `Arrived`, ...), `Velocity`, `RemainingDistance`. For example, pick the walking animation by `World.Get<NavAgentState>(npc).Velocity.Length()`.

## Run it

**F5**. The orange NPC walks to your character, goes around the walls and stops next to it. Hide behind an obstacle: it finds the way around.

In the **Scene view** in play mode (the server's world in the Hierarchy) agents have rings in the color of their status. Select the NPC: you see its path (white corners), the velocity it wants (yellow), the velocity after avoiding others (green) and its status. The **Instances** window shows, for every map instance: the agents, how many walk, how many wait for a path and how many milliseconds per tick navigation takes.

Add a few more NPCs (a loop in `OnStart` instead of one `World.Create`) and watch them avoid each other.

## What next

- [From a click to a point in the world](click-to-world.md): a mouse click → a point on the navigation mesh → a destination for a character or an NPC.
- The [Navigation](package:me.navigation) package: areas with costs (mud, road), `NavLink` connections (jumps, ladders), carving obstacles (a cart, a barricade), queries (`Navigation.FindPath`, `Raycast`, `SamplePosition`) and the **Patrol and Chase** and **Crowd** samples to import.
