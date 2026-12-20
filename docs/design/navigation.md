# Navigation: navmesh and agents (the me.navigation package)

Design note for the `me.navigation` package: a navmesh (Recast/Detour) and agents that walk on it, in
the engine's ECS architecture and in an open world with thousands of NPCs in one map instance. It describes the starting
state checked in the code, the target architecture, file formats, system order, threads,
determinism, memory, the API and the stages. Each stage is a separate commit ("Navigation, stage N: …"), after which
`build.bat test` passes, and the editor and play mode work.

Stage status: the [Progress](#progress) section. Measurements: [navigation-benchmark.md](navigation-benchmark.md).

---

## 1. Starting state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| ECS | `World`: component pools as dense byte arrays (`Pool::dense` + `data` + `index` as an `unordered_map`). `get/add` is a hash lookup; a pointer is valid until the next `add/remove/destroy` of that type. `forEachWith(c, f)` iterates the dense pool, but only in a `const` version. `entitiesWith(c)` returns the dense entity list. | `core/include/me/world/World.h` |
| Change log | `trackStructuralChanges/takeStructuralChanges`: one consumer, the AOI in `MapInstance::syncInterest`. `take` clears the list, so a second consumer would "eat" the AOI's changes. | `World.h`, `MapInstance.cpp` |
| Components | A byte description (`ComponentDesc`, fields with a replication mode). C# has mirrors (`[Component("MultiEngine.X")] partial struct`); `ManagedModule` only checks that the size matches the C++ description. `serverStatic` decides whether the server loads a `Static` entity. | `ComponentRegistry.h`, `ManagedModule.cpp` |
| Events | The world's `EventBus`: types described like components, deferred emission, C# `[Handler]`; event type field names as in C# (`"Trigger"`, `"Entity"`). | `EventBus.h`, `JoltPhysicsWorld.cpp` (TriggerEntered) |
| Packages | `Package` + `NetcodeHooks::onInstanceCreated/onInstanceDestroyed(MapInstance&)`, `onClientCreated`. Native systems: `HostSystem::update(World&, dt)` added through `MapInstance::addSystem`, found with `findSystem<T>()`. | `Package.h`, `NetcodeHooks.h`, `HostSystem.h` |
| Instance tick | `physics.sync` → `SimulationCells` → `moveCharacters` (players from commands; NPCs from `CharacterController.move`, only in awake cells) → C# gameplay → **package systems** → events → `physics.sync + step` → `endFrame` → replication. | `MapInstance::tick` |
| Parallelism | `ServerHost` ticks instances in a private `Workers` pool (`instanceThreads`, 0 = cores). When one instance ticks, the pool is not created at all (`threads = min(most, due.size())`). Jolt has its own `JobSystemThreadPool` (per process, hidden in `JoltPhysicsWorld.cpp`). The engine has no general "parallel for". | `ServerHost.cpp`, `JoltPhysicsWorld.cpp` |
| Simulation cells | `SimulationCells`: `lod(p)` (Near/Far/Asleep), `shouldTick(p, e, tick)`, `woke()` + the event `CellWoke { cellX, cellZ, center, sleptSeconds }`. Sleeping NPCs with a `CharacterController` are not moved. | `SimulationCells.h` |
| Physics | `Collider` (Box/Sphere/Capsule/Mesh; Mesh = the file `Library/Imported/<id>.col`, 0 = the entity's `Model`), layers 0..31, terrain as `.hcol` (heights, z rows, step `cellSize`, position = `Transform.position`, no rotation or scale). The `.col`/`.hcol` readers are header-only (`CollisionMesh.h`, `HeightFieldCollision.h`): they can be used without linking physics. `CharacterController`: `radius 0.4, height 1.8, maxSlope 0.87 rad, stepHeight 0.35`. `Physics.Raycast` in C#. | `me.physics` |
| Water | `WaterSurface` (ocean = an infinite plane at the `Transform` height; lake/river = a box of `size`, rotated by `Transform`), `sampleWater` in C++. | `me.water` |
| Maps | `MapDefinition` (the id of a `.map` asset, or 0 for maps made from a scene alone), `cells` = the `<map>.cells` folder for streaming maps. `IInstanceHost::mapDefinition(map)` works from `onInstanceCreated`. `AssetDatabase` skips `*.cells` folders. A game build (`copyContent`) copies all `Assets/` files (other than models, textures, `.cs`, ...) to the server and the client; `.col`/`.hcol` from `Library/Imported`. | `Maps.h`, `MapCells.h`, `GameBuild.cpp`, `AssetDatabase.cpp` |
| Client | `ClientHost::map()` (a map change = a new name), `CellStreamer` (a Full ring with collisions), `onClientCreated`. | `ClientHost.h`, `CellStreamer.h` |
| Screen → world | `Input.MousePosition` / `Input.ViewSize` (C#, from `InputState`); editor: the mouse position relative to the top-left corner of the Game view image (with aspect letterboxing), size = the render target size (1 pixel per UI unit). Game client: window pixels × SDL pixel density, size in pixels. `Camera.ScreenPointToRay(transform, point, viewSize, ...)`: vertical FOV, `orthographicSize` = half the height, like the renderer's `cameraView()`; the renderer clamps FOV to [1°, 179°] and near to ≥ 0.001, the C# method does not. | `Input.cs`, `GameView.cpp`, `runtime/client/main.cpp`, `Camera.cs`, `WorldView.cpp` |
| Tools | Editor: `EditorPackage` (windows, Project Settings pages, the Scene view overlay, `sceneTool`, inspector, MCP tools `registerTools`). The C# generator (`ProjectNamesGenerator`) makes `PhysicsLayers` from `ProjectSettings/Physics.json` (files added in `Library/Engine.props`). | `EditorPackage.h`, `ProjectNamesGenerator.cs`, `EditorApp.cpp` |

### Assumptions from the task description that the code changes

1. **Recast/Detour not in `cmake/Dependencies.cmake`**: that file is only for builds with graphics
   (`ME_BUILD_GRAPHICS`). The dedicated server (`build.sh release server`) needs Detour, so the dependency
   is in `cmake/DependenciesCore.cmake` (like Jolt and ENet), as a static library `me_recast`
   linked privately into `me.navigation` (not into the core). Recast (bake) is in it too: a few hundred kB,
   and thanks to that the server can one day rebuild tiles (TileCache needs part of Recast).
2. **Detour tile data cannot be shared between `dtNavMesh` objects**: `dtNavMesh::addTile`
   writes links (`dtLink`, `dtPoly::firstLink`) and flags into the tile's buffer. Sharing a navmesh
   between map instances is therefore **one `dtNavMesh` per (map, agent type) per process**, used by
   instances read-only, and per-instance changes go two ways without copying the shared data:
   * enabling / disabling areas (doors, a bridge: `SetAreaEnabled`): the instance's query filter
     (`dtQueryFilter` with `DT_VIRTUAL_QUERYFILTER`) with a set of disabled polygons; the shared navmesh
     stays untouched;
   * carving obstacles (`NavObstacle.carve`): copy on write: at the first such obstacle
     the instance gets its own `dtNavMesh` built from the shared, immutable tile data from the file (a memcpy of
     blocks + `addTile`) and its own `dtTileCache` over the shared compressed layers. Memory cost:
     one navmesh per instance with carvings. Finer sharing would need changes in Detour
     (links outside the tile data): "Open issues".
3. **`dtPathCorridor` is not used as a class**: it allocates its own path array per agent. The corridor
   is our own (position, target, a pointer to a block in the path pool), and the operations use Detour's functions
   `dtMergeCorridorStartMoved / StartShortcut / dtMergeCorridorEndMoved` (the file `DetourPathCorridor.cpp`
   from the DetourCrowd directory is compiled; `dtCrowd` is not).
4. **The order relative to physics needs no new API**: `HostSystem::update` runs after gameplay, before
   `physics.step`. NPCs with a `CharacterController` are moved in `moveCharacters` at the start of the *next*
   tick (from the `move` written now). The "correction after physics" is therefore the first phase of `update` in the next tick:
   `Transform` is then already after the physics step and the character movement. `Direct` agents are not in physics at all.
   Consequence: a `CharacterController` agent reacts to a new target one tick later than a `Direct` one (50 ms at
   20 Hz), the same as any NPC driven from C#.
5. **Parallelism within an instance needs a small me.netcode extension**: the `ServerHost::Workers` pool
   becomes a public class `WorkerPool` (`me/replication/WorkerPool.h`) with a nested
   `parallelFor`: during an instance tick, pool threads that have no more instances to tick help with
   the `parallelFor` work of ticking instances. The calling thread works too. There are no new threads per instance,
   and when all threads tick other instances, `parallelFor` simply runs on the calling
   thread (no oversubscription). The pool is created even with one instance when `instanceThreads ≠ 1`.
6. **Gather without `World::get` in the loop**: `World` gets two small functions: a non-const `forEachWith` (writing to
   components in one pass over the pool) and `denseData(c)` (a pointer to the dense pool's data; element i = `data
   + i × stride`). The system remembers per agent the entity's index in the dense pools of `Transform` / `NavDestination` /
   `NavAgentState` and checks it in O(1) (`entitiesWith(c)[i] == e`); a hash lookup only when the element
   has moved (removing another entity from the pool swaps it with the last one).
7. **The navmesh does not go to `<map>.cells/nav/`**: maps without streaming and maps made from a scene alone have no
   cells folder. All maps have a `<map>.navmesh/` folder next to the `.map` file (a map without a file: next to
   its first scene), and streaming maps split tiles in it into files per map cell. `AssetDatabase`
   skips `*.navmesh` like `*.cells` (one line in the core); a game build copies the folder by itself (`copyContent`).

---

## 2. Target architecture

```
 process (server / client / editor)
 ├── NavMeshLibrary: loaded navmeshes (map × agent type), shared_ptr, read-only
 │     dtNavMesh + raw tile data + (lazily) compressed TileCache layers + the HPA* graph
 └── MapInstance × N
       └── NavigationSystem (HostSystem)
             ├── NavMeshView per agent type: the shared dtNavMesh or a private copy (carvings)
             ├── instance filter: area masks and costs, disabled polygons (SetAreaEnabled)
             ├── agents (SoA, slots sorted by entity id) + a path pool (blocks of 256 polygons)
             ├── a request queue + query slots (a dtNavMeshQuery each) with a node budget per tick
             ├── a spatial hash (4 m) + a double buffer of positions / velocities (avoidance)
             └── gameplay queries (C#: SamplePosition, FindPath, ...): the instance thread
```

### 2.1 Package

* `packages/me.navigation`: `package.json` (contexts server, client, editor), the runtime library
  `me.navigation` (C++), the editor `me.navigation.editor`, C# `MultiEngine.Navigation`, `Documentation~/en`,
  `Samples~`, `locales/pl.json`, `tests/`.
* Dependencies: `me.netcode` (required: `MapInstance`, hooks, cells), optional `me.physics`
  (the `Collider` component and layers), `me.terrain` (`Terrain` → `.hcol`), `me.water` (the Water area). Components of
  other packages are found by name in the registry (as physics finds `Terrain` and `Model`), `.col`/`.hcol`
  files are read with me.physics headers, without linking those packages.
* Hooks: `onInstanceCreated` → a `NavigationSystem` in the instance; `onClientCreated` → the client's navmesh (when
  enabled in the settings).

### 2.2 Project settings (Project Settings > Navigation, `ProjectSettings/Navigation.json`)

| Group | Settings |
|---|---|
| Agent types | name, radius, height, `maxClimb`, `maxSlope`, swimming (with me.water). The default "Humanoid" = the default `CharacterController` (0.4 / 1.8 / 0.35 / 0.87 rad). Each type has a separate navmesh. Up to 16 types. |
| Areas | up to 32: name, cost (a length multiplier), colour (editor). Built-in: 0 Walkable, 1 NotWalkable (never in the navmesh), 2 Water, 3 Jump. |
| Bake | voxel size (XZ, Y), tile size in voxels (default 32 m: a 256 m cell = 8 × 8 tiles), minimum region, simplification error, detail mesh (sample spacing / error), physics layer filter (a mask), auto-bake. |
| Runtime | A* nodes per tick (budget), the number of query slots, tile rebuilds per tick, the shared target threshold (K) and the flow field radius, the long path distance (HPA* graph, 200 m), "Navmesh on the client" (off). |

C#: generated constants `NavAgentTypes.Humanoid`, `NavAreas.Walkable` (like `PhysicsLayers`).

Mapping areas to Detour: the polygon's area field (6 bits) = the area index + 1; 0 = `RC_NULL_AREA`
(NotWalkable: it does not enter the navmesh). The area mask of agents and queries: bit i = area i.

### 2.3 Data and file formats

```
Assets/Maps/Overworld.map
Assets/Maps/Overworld.navmesh/          (a map without .map: Assets/Scenes/Level.navmesh/ next to the first scene)
  navmesh.json                          version, bake settings (hash), agent types, bounds, tiles + input hash
  Humanoid.navtiles                     a map without streaming: all tiles of the agent type in one file
  Humanoid.navlayers                    compressed TileCache layers (carving obstacles)
  Humanoid.navgraph                     the HPA* graph (portals between tiles, edges with costs; "MEGP")
  Humanoid/3_-1.navtiles                a streaming map: the tiles of one map cell (e.g. 8 × 8 tiles)
  Humanoid/3_-1.navlayers
```

* `.navtiles`: `"MENAVT"` + version, the tile count, then per tile `(tx, tz, input hash u64, size)` and
  the `dtCreateNavMeshData` bytes (ready for `addTile`). Little endian. `.navlayers` analogously, `dtTileCacheLayer`
  blocks (compression: our own simple compressor, without extra libraries).
* `navmesh.json`: `{"version":1, "settingsHash":..., "tileSize":32, "cellSize":0.2, "origin":[x,z],
  "agents":[{"name":"Humanoid","radius":0.4,...,"tiles":[[tx,tz,"hash"],...]}], "cellSize":256}`.
* A tile's input hash: the geometry within the tile's bounds + a margin (transformed triangles, modifier
  areas, links, water) and the agent type's bake settings. An incremental bake recomputes only the tiles
  whose hash changed.
* Game build: the `.navmesh` folder is in `Assets/`, so `copyContent` copies it to the server and the client. A client
  without "Navmesh on the client" does not need it: the build then skips it on the client side (a client that does not run a local server).

### 2.4 Bake (editor, in the background)

1. Collecting the input on the main thread (fast, only a copy of the data): entities with a `Collider` (not a trigger, a layer
   in the bake mask, without a moving `RigidBody`, without a `CharacterController`), `Box/Sphere/Capsule` solids as
   triangle meshes, `Mesh` from `.col`; terrains from `.hcol`; `NavModifier` (a solid: an area or a cut);
   `NavLink`; `WaterSurface`. The edited world = the whole map (cells loaded as one scene).
2. A worker thread: a tile grid from the bounds, an input hash per tile, for changed tiles: rasterization
   (`rcRasterizeTriangles`, the area by slope), filling `Box/Sphere/Capsule` solids from bottom to top
   (`rcAddSpan`: the ground inside a building is not walkable), filters, water (spans under the surface → null, the surface
   → Water), the compact heightfield, erosion by the agent radius, `NavModifier` (`rcMarkBoxArea` /
   `rcMarkCylinderArea` / a convex solid), regions (watershed), contours, the polymesh, the detail mesh,
   `dtCreateNavMeshData` (+ off-mesh from `NavLink`), TileCache layers (`rcBuildHeightfieldLayers` +
   `dtBuildTileCacheLayer`). Tiles computed in parallel (`std::async` in the editor: the editor has no server
   pool), progress in the window and the status bar.
3. The HPA* graph: per tile and connected part of a tile, the polygons on edges connected to a neighbour (a portal = part ×
   side), the costs of crossings within the tile (Dijkstra over the tile's polygons), edges to the neighbours' portals; saved as
   `.navgraph`. Built from the whole navmesh tile by tile (one thread, 0.1–0.2 s for 4 × 4 km).
4. Writing the files, `navmesh.json` last (atomically: a temporary file + rename).

Auto-bake: after a scene change (1 s debounce) the tiles whose hash changed are recomputed.

### 2.5 Components (POD, mirrored in C#)

```cpp
struct NavAgent {              // configuration (gameplay), server only (ServerOnly in replication: None fields)
    uint32_t agentType;        // NavAgentTypes.*
    float speed, acceleration, angularSpeed, stoppingDistance;
    uint32_t areaMask;         // bit i = area i
    uint32_t motion;           // Direct | CharacterController
    uint8_t avoidancePriority; // 0 = the most important (others give way), 255 = gives way to everyone
    uint8_t quality;           // None | Separation | Avoidance
    uint8_t autoTraverseLinks; // 1: a link is traversed linearly without waiting for gameplay
    uint8_t reserved;
};
struct NavDestination { Vec3 target; uint32_t version; uint32_t mode; };  // gameplay; mode: Move | Stop
struct NavAgentState {         // written by the system
    uint32_t status;           // Idle, Pending, Moving, Arrived, Failed, OnLink
    uint32_t failReason;
    uint64_t poly;
    Vec3 desiredVelocity, velocity;
    float remainingDistance;
    uint32_t path;             // a handle into the path pool (a 20-bit index + a 12-bit generation)
    uint32_t link;             // OnLink: the NavLink entity
};
struct NavObstacle { uint32_t shape; Vec3 size; uint32_t carve; float moveThreshold; };
struct NavModifier { uint32_t shape; Vec3 size; uint32_t area; uint32_t mode; uint32_t agentTypes; };  // mode: area | cut; runtime
struct NavLink { Vec3 start, end; float width; uint32_t bidirectional, area, agentTypes, autoTraverse; };
```

* All fields are `SyncMode::None` (nothing is replicated: clients see `Transform`). `NavModifier` and
  `NavLink` have `serverStatic` (the server needs them on `Static` entities: `SetAreaEnabled` and links).
* C# mirrors: the same names (`MultiEngine.NavAgent`, ...), the same layout; enums `NavStatus`, `NavMotion`,
  `NavQuality`, `NavFailReason`.

### 2.6 The tick pipeline (per instance, `NavigationSystem::update`)

| Phase | What it does | Parallel |
|---|---|---|
| 0. Commands | `Warp`, `CompleteLink`, `SetAreaEnabled` from C# (a queue, the instance thread). | — |
| 1. Gather | one pass over the dense `NavAgent` pool → agent slots (new, removed → freeing the path); the position from `Transform` through the remembered dense pool index; `NavDestination.version`; LOD from `SimulationCells`. | — |
| 2. Correction | an agent pushed off its polygon (physics, gameplay) → `findNearestPoly`; straying from the corridor further than a threshold → a new request. | yes |
| 3. Requests | a new target / an invalidated path → the queue (priority: LOD, distance from players, waiting time). | — |
| 4. Pathfinding | query slots (a `dtNavMeshQuery` each) get a node allocation from the tick's budget in queue order; sliced A* in the slots in parallel; the result → a block in the pool. Long routes (> 200 m): first a plan over the HPA* graph in the same slot and budget (in portions), remembered with the agent; exact A* only up to a portal 2.5 tiles ahead. A shared target (≥ K agents): a flow field. | yes (slots) |
| 5. Steering | `findCorners` from the corridor → the next corner → the desired velocity (acceleration, turning, braking); every N ticks `optimizePathVisibility` / `Topology`. | yes |
| 6. Avoidance | a 4 m spatial hash from the previous tick's positions and velocities (a double buffer), ORCA (neighbours by entity id), `NavObstacle` without `carve` as circles/segments. LOD 1: separation only. | yes |
| 7. Movement | `Direct`: `moveAlongSurface` + the height from the detail mesh (`getPolyHeight`), the corridor (`dtMergeCorridorStartMoved`). `CharacterController`: `move = v / moveSpeed`. | yes |
| 8. Scatter | `Transform` (Direct), `CharacterController.move`, `NavAgentState`; events `NavArrived`, `NavFailed { reason }`, `NavLinkReached { link }` (in order by entity id). | — |

A removed entity: at gather, a slot without an entity in the `NavAgent` pool frees its path block and query slot.
The system does not use `takeStructuralChanges`.

### 2.7 SimulationCells

* LOD 0 (Near): full steering and avoidance (ORCA).
* LOD 1 (Far): a tick every `farTickInterval` (`SimulationCells::shouldTick`, spread by id), separation only,
  the time step = the slept ticks.
* A sleeping cell: the agent is frozen (it does not move, the path waits). For a `CharacterController` `moveCharacters`
  already does this; for `Direct`, the system.
* `CellWoke`: agents in a woken cell are moved along the corridor by `speed × sleptSeconds` (or to
  the target: `Arrived`), without simulating the slept time.

### 2.8 Threads and determinism

* The shared `dtNavMesh` is read-only; each query slot and each `parallelFor` thread has its own
  `dtNavMeshQuery` (node buffer), created once.
* Work is split into fixed portions of agents (not per thread); each agent reads only the previous tick's state
  (neighbours' positions and velocities from the previous tick's buffer) and writes only its own slot. Slot order =
  entity id. The result does not depend on the thread count. Test: 1 and N threads → identical positions (bitwise).
* The pathfinding budget is allocated sequentially before the parallel phase (the number of slots = a setting, not
  the thread count), so query results do not depend on threads either.
* Events and writes to the `World` only on the instance thread (scatter).

### 2.9 Memory

* Navmesh: shared per map and agent type (reported in the Navigation window / `navmesh_status`).
* Path pool: blocks of 256 × `dtPolyRef` (64 bits: `DT_POLYREF64`, because 4 × 4 km maps have > 2^14 tiles) = 2 kB;
  it grows in pages of 256 blocks and does not shrink (reuse).
* Agent SoA: ~200 B per agent + the corridor in the pool.
* An agent's HPA* plan: a path pool block (up to 256 portals). The graph planner: graph-sized arrays in a query slot
  that has ever planned (a 4 × 4 km map: 82 thousand portals → ~1.3 MB per slot, at most `querySlots`).
* The HPA* graph: ~75 B per portal (4 × 4 km: 6.1 MB), shared like the navmesh.

### 2.10 C# API (`MultiEngine.Navigation`)

```csharp
World.Add(e, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3.5f });
Navigation.SetDestination(e, target);  Navigation.Stop(e);  Navigation.Warp(e, pos);  Navigation.CompleteLink(e);
World.Get<NavAgentState>(e).Status        // NavStatus.Arrived ...
[Handler] void OnArrived(in NavArrived ev) { }
Navigation.SamplePosition(pos, maxDistance, out NavPoint onMesh, agentType, areaMask);
Navigation.RandomPointInRadius(center, radius, out NavPoint p, agentType, areaMask);
Navigation.Raycast(origin, direction, maxDistance, out NavHit hit, agentType, areaMask);  // a 3D ray into the navmesh surface
Navigation.Linecast(a, b, out NavHit hit, agentType, areaMask);                          // Detour's raycast along the surface
int n = Navigation.FindPath(a, b, Span<Vector3> corners, agentType, areaMask);
Navigation.IsReachable(a, b, agentType);
Navigation.SetAreaEnabled(volumeEntity, bool);
```

* Natively: `meNav*` exports from `me.navigation` (`[DllImport("me.navigation")]`), host = `MapInstance*`
  or `ClientHost*` (like me.physics and me.water). On a client without a client navmesh: an
  `InvalidOperationException` describing the setting.
* `Navigation.Raycast` (3D): intersecting the ray with the detail mesh triangles of the polygons of the tiles the ray
  crosses (tile AABBs → the tile's BVH `queryPolygons` along ray segments → detail triangles). The same
  convention as `Physics.Raycast` (the direction normalized, `maxDistance` in metres).

### 2.11 Editor

* The **Navigation** window (Window > Tools): agent types, areas, bake / auto-bake / progress, statistics
  (tiles, polygons, memory, bake time), outdated tiles.
* Scene view overlay: polygons in area colours, tile bounds, links, cuts, outdated tiles.
* Component inspectors (enums, masks), `NavLink` handles (start/end) and `NavModifier`.
* Play: for the selected agent in the chosen instance: path, corners, velocities, status. The Instances window:
  agents, requests, navigation ms per tick (`MapInstance` → system statistics through `findSystem`).
* MCP: `bake_navmesh`, `navmesh_status`, `find_path`.

---

## 3. Stages

| # | Stage | Scope |
|---|---|---|
| 0 | Investigation, design, benchmark | this document, the benchmark scenario |
| 1 | Package, Recast/Detour, bake | the package, the dependency, settings, geometry collection, background bake (incremental), files, loading in an instance (shared), the Navigation window, the overlay, tests |
| 2 | Queries | the C# query API, exports, tests, the screen → world chain |
| 3 | Agents | components, the path pool, a budgeted queue, the corridor, steering, Direct / CharacterController, correction, events, measurements |
| 4 | Avoidance, LOD, threads | ORCA, the hash, the double buffer, `WorkerPool.parallelFor`, SimulationCells, a determinism test, measurements |
| 5 | Areas and links | costs, masks, `NavLink`, `CompleteLink`, `SetAreaEnabled`, gizmo |
| 6 | Dynamic obstacles | TileCache, `NavObstacle`, budgeted rebuilds, path invalidation, a per-instance copy, measurements |
| 7 | Open world | HPA*, flow fields, tiles in cells, client tile streaming, 4 × 4 km measurements |
| 8 | Client, editor, documentation, samples | the client navmesh, Play debugging, Instances, MCP, samples, documentation, tutorial |

---

## 4. Decisions and plan changes along the way

* **Stage 0**: assumptions checked in the code, deviations in section 1 ("Assumptions from the task description that the code
  changes"): Recast in `DependenciesCore.cmake`; a shared `dtNavMesh` per map + an instance filter + copy on
  write for cuts; our own corridor instead of `dtPathCorridor`; the correction after physics as the first phase of
  the next tick; a `WorkerPool` with a nested `parallelFor` in me.netcode; `World::denseData` and a non-const
  `forEachWith`; the `<map>.navmesh/` folder.

* **Stage 1: package and bake**: `packages/me.navigation` (runtime + editor), Recast/Detour v1.6.0 (zlib,
  pinned by SHA256) as `me_recast` with `DT_POLYREF64` and `DT_VIRTUAL_QUERYFILTER`. Files:
  `NavMeshBuild` (collecting the input, tiles with Recast, the input hash), `NavMeshFiles` (the `.navmesh` folder),
  `NavMesh` (`dtNavMesh` from tiles, the process's `NavMeshLibrary`: a `weak_ptr` by folder and the timestamp of
  `navmesh.json`), `NavQuery` (queries, the area filter), `NavigationSystem` (the instance: navmeshes by agent
  type name).
* **Bake input**: only entities with `Static` (as in the task description); the other static colliders are
  counted and shown in the Navigation window as a note ("N colliders do not have Static"). Colliders in the world
  (primitives as triangle meshes, `Mesh` from `.col`, scale as in physics), terrains as height fields (triangles
  generated per tile, not for the whole terrain at once). A map with several scenes: the scene open in the editor +
  the map's other scenes loaded from disk into a temporary `World`.
* **Walkability of both sides of a triangle**: `.col` files from different importers have different winding; a triangle is
  "walkable" when |n.y| > cos(maxSlope). The only side effect (a flat single surface
  facing down over a void becomes walkable from above) is acceptable for level geometry.
* **Water**: after rasterization, spans under the surface deeper than `max(0.5 × agent height, maxClimb)` are
  disabled; agent types with `swim` get a span on the surface (`rcAddSpan`, the Water area); shallow water is
  the Water area on the bottom.
* **TileCache**: the layers (`rcBuildHeightfieldLayers` + `dtBuildTileCacheLayer`) are computed at bake time together with
  the tile and saved in `.navlayers` (compressor = a byte copy; a small size difference versus LZ, without a
  dependency). The server reads them only when an instance gets its first carving obstacle (stage 6).
* **Tiles with nothing walkable** stay in the file with only a hash (no data), so an incremental bake does not
  compute them a second time.
* **Editor**: the Window > Tools > Navigation window, the Project Settings > Navigation page, the overlay (polygons in
  area colours, border edges, links, tile bounds, outdated tiles in orange), the gizmo of
  the selected `NavLink` / `NavModifier` / `NavObstacle`, inspectors. Background bake on a `std::thread` + a
  `bakeNavMesh` thread pool (the editor has no server pool). Outdated tiles: every 2 s (when the window or the overlay is
  visible or auto-bake is on) collecting the input on the main thread and the tile hashes in the background; auto-bake starts
  when two consecutive checks gave the same fingerprint (the scene stopped changing). The MCP tools
  `bake_navmesh` (waits for the bake to end: `ToolCall::defer`), `navmesh_status`, `find_path` exist already
  (plan: stage 8), because they make checking the following stages in the editor easier.
* **Checked in the editor** (a project from a template, through MCP): baking a scene (floor, blocks) → 4 tiles in
  `Assets/Maps/Main.navmesh`, `find_path` goes around a block; play mode (server + 2 clients): the `Main#1` instance
  loads the map's navmesh.

* **Stage 2: queries**: `NavQuery` (C++): `samplePosition`, `randomPointInRadius` (Detour picks a point in
  the whole polygon, so large polygons gave points outside the radius: up to 8 tries, the first inside the circle, otherwise
  the nearest), a 3D `raycast` (ray segments every half tile → `queryPolygons` → detail mesh triangles,
  the nearest hit, the normal pointing up), `linecast` (`dtNavMeshQuery::raycast` along the surface), `findPath`
  (+ a full / partial result), `isReachable`. `meNav*` exports + `meNavError` (a reason that C# turns into
  an `InvalidOperationException`). C#: `Navigation.SamplePosition / RandomPointInRadius / Raycast / Linecast /
  FindPath / IsReachable`, `NavAreaMask`, `NavPoint`, `NavHit`, component and event mirrors.
* **The `NavAgentTypes` / `NavAreas` constants**: `ProjectNamesGenerator` (like `PhysicsLayers`) from
  `ProjectSettings/Navigation.json`; a project that has not saved navigation settings yet gets the defaults in
  Game.Shared (Humanoid; Walkable, NotWalkable, Water, Jump). `Library/Engine.props`
  adds the file only when it exists (`Condition="Exists(...)"`): without that a missing file broke script compilation
  (error CS2001, found in a test in the editor).
* **Navmesh on the client**: `NavigationClient` (a client HostSystem, only with the setting enabled) loads
  the client's map navmesh at every map change (`preUpdate`, before client code) through the same
  `NavMeshLibrary` (in editor play mode the server and clients share one copy). The client had to know the map files:
  `ClientHost::setMaps(const MapRegistry*)` (me.netcode), set by `PlaySession` and the game client. Streaming
  maps on the client: tiles from cells in stage 7.
* **The screen → world chain checked in the code and in the editor**: `Input.MousePosition` in the Game view is the position
  relative to the top-left corner of the image (after aspect letterboxing), `Input.ViewSize` = the render target
  size (1 pixel per UI unit, also at another DPI); in the game client both are in window pixels (cursor ×
  SDL pixel density). With several clients, only the client in the Game view has input (and a view size): the others
  have `ViewSize` = 0. The "highest priority" camera has the same rule in C# and C++ (a tie: the older entity).
  The only discrepancy was in `Camera.ScreenPointToRay`: the renderer clamps FOV to [1°, 179°], near to ≥ 0.001 m and
  `orthographicSize` to ≥ 0.001; the C# method now does the same (a C# test: the screen centre = the camera direction,
  corners consistent with FOV and aspect, a point on the ray projects back onto the pixel, an orthographic camera,
  the limits). The engine has no cameras with a viewport rectangle or render to texture. Checked in play mode
  (test scripts through MCP): a ray from the screen centre in `Navigation.Raycast` hits the navmesh 0.1 m above
  the `Physics.Raycast` point (the navmesh lies one voxel height above the floor).

* **Stage 3: agents**: `NavigationSystem` with agent tables (slots fixed for the agent's lifetime, ordered by entity
  id), `PathPool` (blocks of 256 × `dtPolyRef`, a handle = a 20-bit index + a 12-bit generation, pages of 256 blocks
  that do not move) and the corridor (`NavCorridor`: `dtPathCorridor` operations on a pool block, Detour's
  `dtMergeCorridor*` functions). Gather: one pass over the slots with indices into the dense pools of `NavAgent`, `Transform`,
  `NavDestination`, `NavAgentState`, `CharacterController` (an O(1) check, a lookup only after a move);
  new agents are looked for only when the `NavAgent` pool has more entities than the system knows. The system adds
  `NavAgentState` itself.
* **Requests and budget**: a queue (LOD, then the oldest, then id), `querySlots` search slots (each with
  its own `dtNavMeshQuery` per agent type and its own filter: Detour keeps a pointer to the filter for the whole
  search), the `nodesPerTick` budget split evenly between active slots, and a slot that finishes takes the next request
  in the same tick (a measurement: originally one path per slot per tick clogged the queue).
  Distance from players in the priority: through the LOD (`SimulationCells`: Near = within a player's sight);
  a more precise distance would need viewer positions from `MapInstance` (private): there was no need.
* **Incomplete paths**: a search that ran out of nodes (`DT_OUT_OF_NODES`) or corridor space (256)
  gives a "partial" corridor; when ≤ 6 polygons remain, the agent gets another request (from where it is).
  An unreachable target (another island): the agent walks as close as it can and ends with `Arrived` and `FailReason = Partial`
  (C# `NavFailReason.Partial`): gameplay knows it is not the target.
* **Steering and movement**: corners (`findStraightPath`, up to 4), a visibility shortcut every 4 ticks, topology every 40
  (spread by entity id), braking before the target (speed ≤ √(2·a·d)), acceleration, turning with
  `angularSpeed`. `Direct`: `moveAlongSurface` + the height from the detail mesh, writing `Transform` (position, rotation by
  the movement direction). `CharacterController`: `move = v / moveSpeed`. Correction (the first phase of the tick): an agent moved
  by physics or gameplay (a different `Transform` than the written one) → `moveAlongSurface` of the corridor to that position; further
  than 2 radii (min. 1 m) → a new polygon and a new request.
* **C#**: `Navigation.Warp` (the export `meNavWarp`: `Transform` at once, the path anew in the next tick).
* **Sleeping cells** (already in stage 3, because it is a cheap condition in gather): an agent in a sleeping cell is frozen;
  in a Far cell it ticks every `farTickInterval` with a correspondingly longer step.
* **Checked**: tests (Direct: a ramp, stairs, behind a wall, an island → `Partial`, an unknown type → `NoNavMesh` +
  `NavFailed`, Stop, Warp, a new target midway, removing the entity / `NavAgent` frees the path block, 60 requests within
  the budget; a `CharacterController` with Jolt physics in a `MapInstance` climbs 0.2 m stairs). In the editor (C#): 12
  NPCs (9 Direct, 3 CharacterController) reach their targets, `[Handler] OnArrived` gets the events. A note from the
  test: without a player (viewer) all cells sleep and agents stand: that is by design (`sleepCells`).

* **Stage 4: threads**: `me/replication/WorkerPool.h` (me.netcode) replaced the private `ServerHost::Workers` pool:
  `run(count, job)` (instances) and a static `parallelFor(count, grain, fn(begin, end, worker))`. During
  `run`, threads without instances to tick take chunks of ticking instances' `parallelFor`; the thread that called
  `parallelFor` works only on its own group; a nested `parallelFor` and a call without a pool run on the same
  thread. The pool is now created even with one instance when `instanceThreads ≠ 1` (otherwise one large open world
  instance would have nothing to use). `worker` (0 = the calling thread, 1..N = pool threads) indexes
  per-thread scratch. The benchmark tests and `navigation_tests` use `WorkerPool::Scope`.
* **Parallel phases**: correction (grain 512) and one pass of steering + avoidance + movement (grain 128 agents);
  path searches: slots side by side in each budget round when a slot gets ≥ 256 nodes. Everything
  that is shared is prepared sequentially: path blocks allocated when an agent is added (the pool is not
  thread-safe), area filters in gather, thread scratch before the phases, events and writes to the `World` in
  scatter. Counters (e.g. "moving") per thread, summed after the phase.
* **Avoidance** (`NavAvoidance`): ORCA on the plane (our own implementation of the algorithm by van den Berg et al.: ORCA
  lines, 2D linear programming with a 3D fallback, fixed buffers on the stack), the 10 nearest neighbours within
  max(6 r, v·1.5 s + 2 r) from a 4 m spatial hash (open addressing, a counting sort in agent
  order → the same layout in every run; distance ties by entity id), neighbours at another height (a floor)
  skipped. The neighbour table (positions, velocities) is built at the end of the tick, avoidance in the next one reads only it:
  a double buffer, so the result does not depend on the order or the number of threads. The share of the avoidance from priorities (weight
  (p + 1) / 100: 0 = almost does not give way); an agent that does not avoid in this tick (standing, sleeping, `NavQuality::None`), and
  `NavObstacle` without `carve` have weight 0: for others it is an obstacle avoided entirely. The acceleration
  limit goes into the preferred velocity before ORCA, and the velocity from ORCA is applied without further
  limiting (otherwise the agent could not keep up with its share and the crowd collided). Far from players (LOD Far) and for
  `NavQuality::Separation`: only pushing overlapping neighbours apart.
* **A bug found in the crowd test**: the hash key of cell (−1, −1) was equal to the empty bucket marker (`~0`),
  so agents in that cell were invisible to others (the closest approach in the crowd 0.26 m with a sum of
  radii of 0.8 m). The key is now offset by 2^30: after the fix 0.67 m.
* **Sleeping cells and `CellWoke`**: an agent in a woken cell walks along the corridor (corner by corner) by
  `speed × sleptSeconds` or to the target (`Arrived` + an event), without simulating the slept time; a `CharacterController`
  gets a new position in `Transform` (physics sees a teleport). Each agent once, by the cell in which it slept (the first
  version caught up a second time when the agent moved to a neighbouring, also woken cell: 26.7 m instead of 14 m).
* **Determinism**: a crowd of 24 agents (avoidance, priorities) in `navigation_tests` and 2000 agents in the benchmark: 1 and 8 /
  16 threads → positions identical bit for bit.

* **Stage 5: areas and links**: area costs and agent masks already worked through the filter (`AreaFilter`:
  `passFilter` = mask + disabled polygons, `getCost` = length × the cost of the area of the polygon being entered).
  Agent filters are now per (agent type, mask): polygon references of different navmeshes (agent types) can be
  equal, so the set of disabled polygons is per type too.
* **`NavLink` during play**: an off-mesh corner (always the last from `findCorners`) closer than 1.5 radii →
  `corridorMoveOverLink` (like `dtPathCorridor::moveOverOffmeshConnection`), status `OnLink`, the event
  `NavLinkReached { Entity, Link, Start, End }` (`Link` = the connection's `userId` = the id of the `NavLink` entity from the scene;
  the server loads scenes keeping ids, and `NavLink` is `serverStatic`, so the entity is on the server even as
  `Static`: checked in the editor). Traversal: linearly at the agent's speed (`Transform`; for a `CharacterController`
  as a teleport every tick), or waiting, when `NavAgent.autoTraverseLinks = 0` or `NavLink.autoTraverse = 0`,
  until C# calls `Navigation.CompleteLink(e)` (the agent lands at the end of the link).
* **`SetAreaEnabled(volume, enabled)`**: the polygons of a `NavModifier` solid (an AABB query in each navmesh of an agent
  type from the solid's mask; the polygon centre in the solid and the polygon's area = the solid's area; for cuts without checking the
  area) go into the instance's set of disabled polygons: the shared navmesh does not change, other instances of the
  map see nothing. This instance's C# queries skip them too. After each change, moving agents replan
  their path (within the budget). `IsAreaEnabled` answers at once (the change takes effect from the next tick). A hint in
  the documentation: doors as their own area, so that the solid disables exactly the passage.
* **C#**: `Navigation.CompleteLink`, `SetAreaEnabled`, `IsAreaEnabled` (exports `meNavCompleteLink`,
  `meNavSetAreaEnabled`, `meNavIsAreaEnabled`).
* **Editor**: handles for the start and end of the selected `NavLink` in the scene view (dragging on a horizontal
  plane, Shift: up and down; one undo step), the link's arc and modifier solids as in stage 1.
* **Tests**: mud cost (10) → a path around; cost 1 → straight; a mask without the area → around; a link over a 3 m
  gap (an agent crosses by itself; a second waits `OnLink` until `CompleteLink`; two events with the link entity); doors in
  a wall passage disabled → the agent ends `Partial` in front of the wall, the instance's query does not see the doors, the shared
  navmesh does; enabled → the agent passes.

* **Stage 6: dynamic obstacles**: `NavCarving` (a `CarvedMesh` per agent type in the instance). The first
  carving obstacle in an instance makes a private copy of the navmesh: the shared navmesh's tiles copied in the order of
  their indices, so the new tiles get the same indices and salts: polygon references in agents' corridors stay
  valid. Over the copy a `dtTileCache` with the map's layers (`.navlayers`, read lazily into a `NavMeshSet` and shared by
  instances; the tile cache reads them in place, without a copy). Obstacles: a cylinder (`addObstacle`) or a box
  rotated around Y (`addBoxObstacle`), added / moved (further than `moveThreshold`) / removed by entity; tiles
  rebuilt `tileRebuildsPerTick` per tick (`dtTileCache::update` builds one tile per call). A tile
  that no obstacle touches any more gets back the data from the bake (with the detail mesh), not rebuilt
  layers. A rebuilt tile keeps the baked `NavLink` (`dtTileCacheMeshProcess` adds that tile's off-mesh
  connections).
* **After a rebuild**: searches of that agent type start over (their nodes could point to removed
  polygons); a corridor with an invalid polygon (another salt after the rebuild) → the agent is placed on the navmesh and a new
  request. The same works after an obstacle is removed (the restored tile also has new references), so an agent walking
  around returns to the shorter route. All queries (slots, threads, gameplay) switch to the active navmesh
  (`activeMesh`: the shared one or the copy) on first use after a change.
* **Obstacles without `carve`**: only in avoidance (since stage 4).
* **Tests**: an obstacle on a straight path → tiles rebuilt within the budget (≤ 2 per tick), this instance's query
  does not see the navmesh under the obstacle, a second instance of the same map does (the shared navmesh untouched, zero
  private memory); an agent goes around the obstacle (3.3 m from the straight line); removing the obstacle mid-walk → the agent
  passes through its former place (0.8 m from the straight line), the baked tile returns. From the test: two agents cannot
  stand at the same point (the second comes up to the first and waits): that is intended, the test removes the standing one.
* **A bug found in play mode** (a C# script with an obstacle in a test project): a navmesh loaded from files
  remembered an empty list of TileCache layers (`createNavMeshSet` for a bake without layers), so the instance's copy had
  nothing to rebuild tiles from and the obstacle carved nothing; the C++ tests did not see this, because they took the layers
  from the in-memory bake. Fixed (layers from files read on first need) + a regression test; in the game
  the agent goes around the obstacle 4.3 m from the straight line, and walks straight after it is removed. The tests also got a crash report with
  a stack (DbgHelp) and unbuffered output.

* **Stage 7: open world**. The HPA* graph (`NavHierarchy`): a node = a connected part of a tile × a tile side (the part's polygons
  with a connection to the neighbour on that side), position = the average of their edges' centres; edges: to the neighbour's portal
  (on the other side of the border, in the part the connection leads to) and between portals of one part of the tile
  (Dijkstra over the tile's polygons with area costs). Built at every bake from the whole navmesh (0.1–0.2 s for
  4 × 4 km), saved as `<agent>.navgraph`, read when the instance's system is created (not in the tick).
* **A long path** (further than `longPathDistance`, default 200 m, and further than 3.5 tiles): the query slot first
  plans over the graph (`HierarchyPlanner`: A* in portions within the tick's node budget, arrays with a generation marker:
  no allocations after the first plan), the plan (up to 256 portals) stays with the agent in a path pool block. The exact
  sliced A* goes only to the plan's portal ~2.5 tiles ahead; the corridor is partial, so before its end
  (≤ 6 polygons) the agent asks for the next segment, without replanning over the graph. A new plan: a new target, a plan longer
  than the block (completion), an unreachable portal (a cut, a disabled area: the graph is from the bake). Three segments without
  getting closer to the target → the agent searches without the graph. A start or target in a part of a tile without portals (a roof, a closed courtyard) →
  the plan is dropped at once (an ordinary search will determine that there is no target).
* **The first version planned over the graph for every segment** (a full plan of 1–2 km every ~80 m): on 4 × 4 km 12.7 thousand
  nodes per tick with a budget of 4096, the request phase 2.3 ms (p95 5.6). The plan kept with the agent + planning within the budget: 511
  nodes per tick, the request phase 0.06 ms (p95 0.21). A second fix: the threshold was 3.5 tiles (112 m), so ordinary routes of
  the open1k benchmark (up to 150 m) also went through the graph (2× more nodes); hence the `longPathDistance` setting.
* **A bug found by the long route test**: the start fell inside a building's solid: Recast rasterizes only
  surfaces, so the ground under the roof (clearance > the agent height) was a walkable island, and the planner took the portals of
  the whole tile instead of the start's part, and the agent "arrived" after 16 m of 707 m. Fixes: the planner takes only the portals of
  the start's and target's parts (for a tile rebuilt by a cut, where the part numbering differs: the portals of the sides
  that part reaches); `Box/Sphere/Capsule` solids are filled from bottom to top (`rcAddSpan` with the null
  area, merged with the top face, so the roof stays walkable). The open1k navmesh: 9021 → 7321 polygons (building
  interiors are gone). The test now checks the distance from the target, not only the status.
* **Baking large maps**: baking 4 × 4 km took 66 s and did not speed up with threads (1 thread: 67 s; 2 km: 3.8 s, 3 km:
  18.8 s: more than linear). Cause: the process heap: each tile allocates and frees megabytes (heightfield,
  regions, contours), and finished tiles in memory fragment it. Recast got an allocator with a per-thread block cache
  (power-of-two classes, up to 64 MB per thread; `rcAllocSetCustom`: rcAlloc is used only by the bake), the tile's triangle buffers
  are per thread. 4 × 4 km: 8.8 s on 16 threads.
* **Flow fields**: when the queue has ≥ `sharedTargetAgents` requests with the same type, filter and target (±0.5 m),
  the system computes a Dijkstra from the target once over the polygons within `flowFieldRadius` (a "next polygon towards the
  target" tree) and assembles a corridor for each of them from the chain of parents, without its own A*. A field lives 10 s from its last
  use or until the navmesh changes (a cut). An agent outside the field gets an ordinary search. 1000 agents 40–180 m from
  one point: all paths in 1 tick, 752 nodes (separately: 11 ticks, 45.8 thousand nodes).
* **Tiles in cells**: a streaming map (`mapCellSize` = the map cell size) has tiles in files per cell
  (`<agent>/<x>_<z>.navtiles`, since stage 1). A client with "Navmesh on the client" on such a map (`NavMeshStreamer`) does not
  load the whole thing: it has its own `dtNavMesh` per agent type (room for all the map's tiles, the count from
  `navmesh.json`) and holds in it the tiles of the cells that `CellStreamer` has at the Full level; new cells are read by a background
  thread, cells outside the ring are removed (`removeTile`). The client's C# queries outside the ring find nothing (the
  error message says why). The server loads the whole map (Open issues).
* **Tests**: a flow field (12 agents, all from the field, 12/12 at the target); a long route of 709 m on a 600 m map with
  a budget of 512 nodes per search (a 750 m walk, 0.1 m from the target); the inside of a solid is not walkable;
  the streamer: a loaded cell → a query in it works, outside it does not; swapping cells; an empty list → zero tiles;
  a folder without streaming rejected.

* **Stage 8: client, editor, documentation, samples**. System statistics in the server status: `HostSystem` got
  `describe(json&)` (nothing by default), `MapInstance::describeSystems`, and `ServerAdmin::status` adds to each
  instance `systems: {name: {title, values: [[label, number]]}}`. The Instances window draws it generically (the title and
  labels through `tr()`, translations in the package's `locales/pl.json`): the editor core does not know about navigation, and the dedicated server
  sees the same through the admin protocol. Navigation reports: agents, moving, waiting for a path, ms per
  tick (an exponential average over ~1 s), carving obstacles, the instance's own navmesh.
* **Debugging in play mode** (the package's scene view overlay): the server world: the instance found by `&instance->world() ==
  view.world` (the play mode server ticks synchronously in the editor's `update`, so drawing reads the state without locks);
  agents within 120 m of the camera (up to 4000): a circle in the status colour, a velocity line; the selected one:
  `NavigationSystem::debugAgent` (the corridor's corners, the target, the intended / post-ORCA velocity, the status, how much remains, whether
  the path is partial). The client world of a streaming map: the client navmesh (`NavMeshStreamer`, recomputed for
  drawing when the tile count changes) instead of the baked one, and a cell counter. `navmesh_status` (MCP) got
  the graph (portals, bytes) and the instance state in play mode.
  The client navmesh is drawn in the Scene view when it shows the client world, not in the Game window: Game is the
  player's image without editor overlays (an editor rule, the manual page "Input and cameras").
* **A bug found by the sample**: play mode for a scene outside a map made a `MapDefinition` without `scenes` (the scene goes as JSON with
  unsaved changes), so `navMeshFolder` did not know where the navmesh lies (a bake in the editor puts it next to the
  scene): "map … has no file to keep a navigation mesh next to". The editor now writes the scene path into the map
  definition (the server still loads the scene from JSON). The C++ tests did not see this, because they give the system an in-memory navmesh.
* **Samples** (`Samples~`): a scene with geometry (Static entities with `Collider` and `Model`), C# markers (`Guard`,
  `PatrolPoint`, `Chaseable`, `Runner`; `CrowdSpawner`, `CrowdGate`) with state in components (rule ME107), a server
  system adds `NavAgent` at the first tick (the scene file does not have the C# constructor's defaults). A player without
  a character (a new project) gets a viewer entity in the middle of the scene: a client sees only entities in its viewer's range.
  Checked in the editor (MCP): the guard patrols, chases, searches and catches; 300 passers-by (1.3–1.8 ms per tick in
  a Debug build) gather at the gate through a flow field. The sample code is compiled by `TutorialSnippets` (like
  other packages' samples).
* **Game build**: a client that does not run a local server and has no "Navmesh on clients" does not get the
  `*.navmesh` folders (`copyContent` with a flag; the setting read from the `Navigation` JSON section, without depending on the package).
* **Editor**: the navmesh set for display (`createNavMeshSet` from the bake) now has a `folder`, so the long route graph
  is read from the file also after restarting the editor.
* **Documentation**: the package pages (agents, queries, areas and links, obstacles, open worlds, the editor,
  performance), tutorial 7 "A first NPC walking on a navigation mesh" (code compiled by `TutorialSnippets`), the manual
  page "From a click to a point in the world" (the chain `Input.MousePosition` → `ScreenPointToRay` →
  `Physics.Raycast` / `Navigation.Raycast` → RPC → `SamplePosition` → `SetDestination` / `FindPath`; examples
  compiled in a test project), a section and a row in the package table in the README.

---

## 5. Open issues

* Flying agents (3D voxel navigation): out of scope. Proposal: a separate agent type with a sparse voxel
  grid (SVO) built from the same input data as the bake, A* over SVO nodes, steering as for
  `Direct` without projecting onto the surface.
* A camera replicated from the server (not `ClientOnly`) is drawn from the interpolated position
  (`ClientHost::sampleTransform`), and C# reads the last received one in `World.Get<Transform>`: the ray from
  `ScreenPointToRay` can then be a fraction of a tick off. Cameras are `ClientOnly` in practice. Proposal: C#
  `Net.InterpolatedTransform(e)` (the client's existing sampling) and using it in the examples.
* Sharing tiles between instances with cuts: Detour keeps links in the tile data. Proposal:
  a Detour fork with a link array outside the tile data (per `dtNavMesh`), then an instance would copy only
  the rebuilt tiles.
* Tile streaming on the server: not done: the server loads the navmesh of the whole map (4 × 4 km: 26.7 MB of tiles + 6.1 MB
  of graph, shared by the map's instances, so the cost is once per process). Proposal: a `NavMeshStreamer` in
  `NavigationSystem` with the cells woken in `SimulationCells` (and neighbouring ones), the HPA* graph always whole (it is
  small): planning over the graph works without tiles, exact A* needs tiles of only a few cells ahead of the agent. To
  solve: agents in sleeping cells do not need tiles, but `CellWoke` moves them along the corridor
  (the corridor would have to stay valid or be recomputed after loading), and the map's shared navmesh would stop being
  one per process (instances have different woken cells).
* A second level of the HPA* graph: on 4 × 4 km a graph plan of 1–2 km expands ~17 thousand portals (1.6–2.3 ms, as much as Detour's A*
  over the whole navmesh, because this scene's tiles have ~7 polygons each). Now it is a cost once per agent target and within
  the tick's budget, but the agent waits a few ticks for the plan. Proposal: clusters of 8 × 8 tiles (a map cell) with portals
  on cluster borders and costs from the tile graph; plan over clusters first, then over tiles only in the first
  cluster.
* Closed meshes from `.col` (buildings modelled as a solid from files) are rasterized as surfaces: the ground
  inside stays a walkable island, as before the fix for primitives. For now: a NotWalkable `NavModifier` in the
  interior. Proposal: when importing `.col`, check whether the mesh is closed (every edge in two
  triangles) and save that in the file; the bake would fill such meshes like primitives (for non-convex ones: the parity of
  a vertical line's intersections).
* The HPA* graph does not know about an instance's cuts and disabled areas (it is from the bake): a plan can lead through
  a closed passage; the exact search detects it (an unreachable portal → a new plan, after three segments without
  progress: without the graph). Proposal: graph edge cost × infinity for portals in tiles with disabled
  polygons (per instance: a small override array).
* Agent debugging on a dedicated server: the Instances window shows statistics (the admin protocol), but drawing
  paths and velocities works only for the play mode server in the editor process. Proposal: an admin command
  with the agents in a rectangle (positions, status, the selected one's corners) and the same overlay fed from it.

---

## Progress

- [x] 0. Investigation, design, benchmark
- [x] 1. Package, Recast/Detour, bake
- [x] 2. Queries
- [x] 3. Agents
- [x] 4. Avoidance, LOD, threads
- [x] 5. Areas and links
- [x] 6. Dynamic obstacles
- [x] 7. Open world
- [x] 8. Client, editor, documentation, samples
