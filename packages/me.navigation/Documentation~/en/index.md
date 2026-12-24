# Navigation

Navigation meshes and agents that walk on them. A mesh is made from the level's geometry (baked in the editor), the server loads it for every map and shares it between the map's instances, and agents (NPCs) walk on it to destinations game code gives them. Path finding, following corridors, avoiding others and moving are done by the server's navigation system; game code sets destinations and reads the state.

First steps: the tutorial [7. A first NPC walking on a navigation mesh](first-npc.md) and the **Patrol and Chase** and **Crowd** samples (Package Manager → Navigation → Samples).

## Example

```csharp
using System.Numerics;
using MultiEngine;

public sealed class GuardSystem : ServerSystem
{
    public override void OnStart()
    {
        var guard = World.Create();
        World.Add(guard, new Transform { Position = new Vector3(0, 0, 0), Rotation = Quaternion.Identity, Scale = Vector3.One });
        World.Add(guard, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3.5f });
        Navigation.SetDestination(guard, new Vector3(20, 0, 10));
    }

    [Handler]
    void OnArrived(in NavArrived e) => Log.Info($"{e.Entity} arrived");
}
```

## Baking

Window → Tools → **Navigation** → **Bake**. The mesh is made from:

| Source | Notes |
|---|---|
| **Static** entities with a `Collider` | boxes, spheres, capsules and meshes (`Mesh`, `.col` files); only the collision layers ticked in the bake settings; no triggers, moving bodies or characters. Boxes, spheres and capsules are solid (the ground inside them is not walkable); meshes are surfaces — cut the inside of a closed building made of a mesh with a `NavModifier` of area NotWalkable |
| terrains (`Terrain`) | their collision height field (`.hcol`, saved with the terrain) |
| `NavModifier` | a volume (box / cylinder): the mesh inside gets an area or is cut out |
| `NavLink` | a connection the mesh does not have by itself (a jump, a ladder, a gap) |
| `WaterSurface` | the ground under deep water is not walkable; agent types that swim walk on the surface (area Water) |

Baking runs in the background and incrementally: the mesh is made of tiles (32 × 32 m by default) and a tile is built again only when the geometry around it or the settings changed. **Auto-bake** does it by itself a moment after the scene changes. The scene view shows the mesh in the colors of its areas (Gizmos → Show navigation mesh) and tiles out of date (orange frames). The window also shows notes: colliders that are not Static, missing collision files.

The files are next to the map's file: `Assets/Maps/<Map>.navmesh/` (a map without a `.map` file: next to its first scene), so they go to git and into game builds. Streaming maps keep their tiles in files per map cell.

## Ground made while playing

Nobody can bake ground that does not exist yet. On terrain that is generated around the players (a `TerrainWorld`), and wherever game code changes the ground (`Terrain.Raise` and the others), the server makes the tiles of the mesh itself, in the background, for each map instance on its own:

- **Generated terrain**: tiles within *Mesh around players* (100 m) of players and Terrain Anchors, nearest first; those left behind go. Agents farther out have nothing to walk on.
- **Changed ground**: the tiles that touch the change, on baked maps too. The map's shared mesh stays as it is, only this instance walks on its own copy. Agents plan again when a tile on their way comes out different, so an NPC walks around a ditch that was just dug.
- **What is built or torn down**: `Navigation.Rebuild(center, radius)` after spawning or removing `Static` entities with a `Collider`. It also works without generated terrain. For things that come and go often, a `NavObstacle` with `Carve` is cheaper.

```csharp
var wall = World.Instantiate(wallPrefab, position);  // Static, with a Collider
Navigation.Rebuild(position, 6);                     // the mesh follows in a few ticks
```

An agent sent to a place whose tile is still being made waits for it (`Pending`), up to 200 ticks. A tile takes the background about 10 ms per agent type (32 x 32 m, 0.25 m voxels), the tick itself less than a millisecond. Clients have no mesh of such ground: *Navigation mesh on clients* loads what was baked.

## Agents

| Component | Written by | What it means |
|---|---|---|
| `NavAgent` | game code | the agent type (`NavAgentTypes.*`), speed, acceleration, turning speed, stopping distance, area mask, `Direct` or `CharacterController` movement, avoidance priority (0 = others give way), quality (`None`, `Separation`, `Avoidance`), crossing links by itself |
| `NavDestination` | game code (`Navigation.SetDestination`, `Stop`) | the destination; a new `Version` = a new request |
| `NavAgentState` | the system | `Status` (`Idle`, `Pending`, `Moving`, `Arrived`, `Failed`, `OnLink`), `FailReason`, the wanted and the actual velocity, `RemainingDistance`, the link it is on |

Events (server, in entity order): `NavArrived`, `NavFailed { Reason }`, `NavLinkReached { Link, Start, End }`.

- **`Direct` movement**: the system moves the `Transform` along the mesh itself (the height from the mesh). The cheapest — for crowds, NPCs without physics.
- **`CharacterController` movement** (the Physics package): the system sets `CharacterController.Move` and physics moves the character (slopes, stairs, pushing crates). It reacts a tick later than `Direct`.
- **Paths have a budget**: all of an instance's requests together get a fixed number of A* nodes per tick (Project Settings → Navigation), so thousands of NPCs changing their destination at once wait in a queue for a moment instead of stalling the server. Do not set a destination every tick — a few times a second is enough.
- **An unreachable destination** is not a failure: the agent walks as close as it can and ends `Arrived` with the reason `Partial`. `Failed` means it could not start (no mesh, the agent or the destination far from it).
- **Avoidance** (`Avoidance`): agents avoid each other and `NavObstacle`s without carving; `Separation` only pushes apart (cheaper), `None` walks straight.
- **Sleeping cells** (maps with simulation cells): an agent in a sleeping cell stands still; when the cell wakes it jumps along its path as far as it would have walked. Far from players (the Far level) it ticks less often.
- `Navigation.Warp(agent, point)` moves an agent (a teleport), `Navigation.Stop(agent)` stops it.

The result does not depend on the number of threads: agents are processed in entity order, and each sees its neighbors from the previous tick.

## Queries

The static class `Navigation` (assembly `MultiEngine.Navigation`), on the server in instance systems, on clients with **Navigation mesh on clients**:

| Method | What it does |
|---|---|
| `SamplePosition(point, distance, out NavPoint)` | the nearest point of the mesh (a click → a point one can stand on) |
| `RandomPointInRadius(center, radius, out NavPoint)` | a random reachable point within a radius (wandering, spawning) |
| `Raycast(origin, direction, distance, out NavHit)` | a 3D ray into the mesh's surface (cursor → mesh) |
| `Linecast(a, b, out NavHit)` | a straight line along the surface: is the way blocked (line of sight "on the ground") |
| `FindPath(a, b, Span<Vector3> corners)` | the corners of a path (a preview, steering of your own) |
| `IsReachable(a, b)` | can one get there |
| `Rebuild(center, radius)` | not a query: makes the mesh there again from what stands there now (server) |

Each takes an agent type (`NavAgentTypes.*`) and an area mask (`NavAreaMask`). On a client without the mesh (or before a bake) they throw `InvalidOperationException` that says what to switch on. The whole chain from a mouse click to a unit's destination: [From a click to a point in the world](click-to-world.md).

## Areas and links

- **Areas** (Project Settings → Navigation, up to 32): the cost multiplies the length — paths go around mud of cost 5 when the detour is shorter than five times the crossing. A `NavModifier` volume gives the mesh inside it an area (or cuts it out). An agent whose mask lacks an area never walks on it (e.g. `NavAreaMask.All.Without(NavAreas.Water)`).
- **Doors, bridges**: `Navigation.SetAreaEnabled(volume, false)` switches off a `NavModifier` volume's mesh in this map instance only; walking agents plan again. Best with an area of its own ("Door"): then the volume switches off exactly the passage.
- **Links** (`NavLink`; its ends are dragged in the scene view with the **Link ends** tool, which a click on an end picks): a jump, a ladder, a gap. An agent with `AutoTraverseLinks` crosses a link by itself (straight); without it, it stops on it with the status `OnLink`, game code plays an animation (the `NavLinkReached` event) and calls `Navigation.CompleteLink(agent)`. A new destination (or `Navigation.Stop`) given while an agent crosses a link takes effect when it lands; `Stop` also releases one that waits for `CompleteLink`, where it stands. Agents that share a flow field follow links too, one-way ones only in their direction.

## Obstacles

`NavObstacle` (a box or a cylinder, its size times `Transform.Scale`):

- without `Carve`: agents only avoid it while walking (a moving cart);
- with `Carve`: the mesh's tiles around the obstacle are rebuilt (a budget of tiles per tick in the settings) and paths go around it (a barricade, a collapsed passage). Moving it farther than `MoveThreshold` rebuilds the tiles again. The instance with the first such obstacle gets its own copy of the map's mesh; other instances keep sharing the common one.

## Settings (Project Settings → Navigation)

* **Agent types**: name, radius, height, highest step, steepest slope, swimming. Every type has its own mesh. The default "Humanoid" has the size of the default `CharacterController`. C# gets the constants `NavAgentTypes.<Name>` and `NavAreas.<Name>`.
* **Areas** (up to 32): cost (how much walking a meter of it counts), color. Built in: Walkable, NotWalkable, Water, Jump.
* **Bake**: voxel and tile size, precision, collision layers.
* **Run time**: the path finding budget per tick (A* nodes of all of an instance's requests together), searches at once, the size of one search, shared target (from how many agents going to one place a flow field is made) and the field's radius, long path distance, tiles made while playing and how far around players, the mesh on clients.

The server loads a map's mesh when it creates an instance. Every instance of the same map in a process shares one copy (read only).

## Open worlds

* **Long paths** (farther than "Long path distance", 200 m by default): planned over the graph of tiles first (saved by the bake, `<agent>.navgraph`), then searched exactly only a few tiles ahead — the next stretches on the way. It is paid from the same budget per tick as other searches, and one search's memory does not grow with the length of the way. An agent sent a few kilometers away starts walking after a few ticks (the plan is computed a slice at a time).
* **Shared target**: when many agents (the "Shared target" setting) wait in the queue for the same place, their paths come from one flow field (one search from the target, within the field's radius) instead of a search each — a crowd running to one point does not clog the queue.
* **Streaming maps**: the mesh is saved in files per map cell. The server loads all of it. A client with "Navigation mesh on clients" keeps only the tiles of the cells around the camera (the Full ring of cell streaming) — client queries beyond that ring find nothing.

* **Far from the origin**: meshes, paths and agents are exact at any distance. Positions in the API ([Navigation](api:Navigation), `NavDestination.Target`) are [WorldPosition](api:WorldPosition): keep them as such in very large worlds, a `Vector3` works too and rounds. Meshes baked by an older version still load; the next bake makes all of their tiles again.

## In the editor

- **The Navigation window**: bake, auto-bake, progress, statistics per agent type, notes, the overlay (mesh, tile borders, agent type).
- **Play mode**: in the scene view (the server's world) agents have rings in the color of their status and a velocity line; the selected agent shows its path (the corners of its corridor), the wanted velocity (yellow) and the velocity after avoidance (green), its status and how far it still has to go. On a client's world of a streaming map you see the tiles that client has. The switch: Navigation window → Agents in play mode.
- **The Instances window**: for every map instance the agents, how many walk, how many wait for a path, ms of navigation per tick (averaged), carving obstacles, tiles made while playing.
- **AI assistants (MCP)**: `bake_navmesh` (bake and statistics), `navmesh_status` (files, tiles, the graph, in play mode the instances' state), `find_path` (a path between two points).

## Performance

Measured (Release, AMD Ryzen 7 5800X, 8 cores / 16 threads): 2000 `Direct` agents with full avoidance on a 1 × 1 km map — about 0.95 ms per instance tick with 8 threads; 5000 — about 1.8 ms with 16. Long ways on a 4 × 4 km map (200 agents, destinations 1–2 km away): 0.37 ms per tick. Baking 4 × 4 km: about 9 s on 16 threads. Details and the method: `docs/design/navigation-benchmark.md` in the engine's repository.

Threads: the agents' work goes in batches to the server threads that are not ticking other instances at the moment (Project Settings → Network → Instance threads); without free threads it runs on the instance's thread.
