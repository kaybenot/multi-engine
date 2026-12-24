# Maps, instances and an open world with streaming

Design note for the rebuild of the scene system. It describes the starting state, the target architecture,
the stages (each one = a separate commit that builds with `build.bat` and passes `build.bat test`)
and the decisions and deviations from the original task description that follow from what is in the code.

The status of the stages is kept up to date in the [Progress](#progress) section.

---

## 1. Starting state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| Scene | A JSON file with entities, components and fields by name. Only a file format; it does not exist at runtime. | `core/include/me/assets/Scene.h` (`saveWorld/loadWorld/saveEntity/loadEntity`) |
| Server | Loads one scene (`GameConfig::startupScene` or `--scene`) into the only `World`, without `ClientOnly` entities. No scene change during play. | `runtime/server/main.cpp` |
| `ServerHost` | One `World` + one `PhysicsWorld` + one `SpatialGrid` + `HostSystem`s + a listener (C#). Transport, clients, handshake, movement commands, replication: all in one class. | `packages/me.netcode/.../ServerHost.h/.cpp` |
| AOI | One `interestRadius` (+ hysteresis) for everyone. Every tick `replicate()` clears and rebuilds the `SpatialGrid` from **all** entities with a `Transform`, then computes the visible set for each client. | `ServerHost::replicate()` |
| Client | One `World` (local ids from `kFirstLocalEntity = 0x80000000`). From the scene it loads only `ClientOnly` entities and gets the rest through replication. Every tree / rock / building is a server entity replicated through AOI. | `runtime/client/main.cpp`, `ClientHost` |
| PlaySession | A server + N clients in one process, each with its own `World`, a shared immutable `ComponentRegistry`. | `packages/me.netcode/.../PlaySession.h` |
| C# | `WorldContext.Current` is `[ThreadStatic]`; `ServerContext` keeps `ServerHost*` as `NativeHost`. | `managed/Engine.Managed/Runtime/WorldContext.cs`, `CurrentWorld.cs` |
| Precision | `Transform.position` is a `float Vec3`; network position quantization: ±`kWorldExtent` = 16 384 m, 24 bits. `JoltPhysicsWorld.cpp` has `#ifdef JPH_DOUBLE_PRECISION`, the flag is off. | `core/include/me/world/Builtins.h` |
| Terrain | CDLOD, tiles side by side; the `Terrain` component is **AlwaysRelevant and replicated** (every client gets the terrain entities over the network). | `packages/me.terrain` |
| Editor | `EditScene` edits one scene; `startupScene` is set in several places (Content Browser, menu, MCP tools, GameBuild). | `editor/src/*` |

### Things in the code the task description did not account for (and how I account for them)

1. **Physics attaches to the world through `NetcodeHooks::onServerCreated(ServerHost&)`** (me.physics,
   me.animation, me.water and project packages: `tests/sdk_project`). After `MapInstance` is extracted,
   physics and package systems are *per instance*, so the hooks get new calls
   `onInstanceCreated(MapInstance&) / onInstanceDestroyed(MapInstance&)`. `onServerCreated(ServerHost&)`
   stays for process-wide things. Engine packages move to the new hook in stage 3; this is a change to the
   native package API (an SDK package that uses `onServerCreated` for `setPhysics/addSystem` has to
   move to `onInstanceCreated`), described in the me.netcode documentation.
2. **C# calls the server's native API with `ServerHost*`** (`ServerNet`, `Physics`, `Animation`, `Water`,
   `Terrain` through `CurrentWorld.NativeHost`). After stage 3 the server's `NativeHost` is a `MapInstance*`,
   and the `Server*` functions in `NativeApi` take an instance. Game C# code does not change.
3. **Terrain is replicated as AlwaysRelevant today.** The static layer (stage 1) fixes that: terrain
   marked `Static` is loaded locally on both sides and does not go over the network. New terrains
   created in the editor get `Static` automatically. Old scenes work as before.
4. **Position quantization limits the world to ±16 km** (`kWorldExtent`; since 2026-12 the default of Network > World size). Camera-relative rendering
   (stage 10) does not change the network format; larger maps would need cell-relative positions in the
   protocol, recorded as a path for later together with `JPH_DOUBLE_PRECISION`. (Done another way in 2026-12: a longer
   quantized position, [far worlds](far-worlds.md).)
5. **Client physics already creates bodies for all entities with a `Collider` in the client world**, including
   local ones (`ClientOnly`). So static entities loaded locally get collision (prediction) without
   changes to me.physics; cell streaming on the client (stage 9) itself limits how many there are.
6. **The engine has no notion of "a script on an entity"**: gameplay is C# systems, and entities have only data.
   "An entity without scripts" = an entity without components from game code (`Game.*`) and without movement components
   (a non-static `RigidBody`, `CharacterController`). That is how I define a `Static` candidate in the editor.

---

## 2. Target architecture

```
 server process (ServerHost)
 ├── transport, clients (connection, handshake, epoch), routing packets to instances
 ├── global C# systems (GlobalSystem: chat, party, matchmaking, transfers)
 ├── MapRegistry: maps from Project Settings (policy, limits, spawn, streaming)
 └── MapInstance × N   (a self-contained unit; one day a separate process)
     ├── World, PhysicsWorld (static shapes shared within a map), HostSystems
     ├── C# context (ServerContext: systems whose [OnMaps] matches the map)
     ├── InterestGrid (incremental AOI) + SimulationCells (sleeping cells, simulation LOD)
     └── members: client → replication state (known, snapshot history, movement commands, RPCs)
```

### 2.1 Static layer
* A `MultiEngine.Static` tag (the me.netcode package, next to `ServerOnly/ClientOnly/AlwaysRelevant`;
  mirrored in C# as `MultiEngine.Static`).
* Precedence: `ClientOnly` > `ServerOnly` > `Static` (an entity with `ClientOnly` exists only on clients,
  with `ServerOnly` only on the server, even if it also has `Static`).
* Server: loads `Static` entities only if they matter for the simulation (today: `Collider` or
  `Terrain`; in the future a navmesh); the rest (pure decoration) never reaches server memory.
  Static entities keep their ids from the scene, but never go into replication or into the AOI grid.
* Client: loads locally (new ids from the local pool) `ClientOnly` **and** `Static` entities. Components
  unknown to the client (server-only components) are skipped without warnings.
* A static entity has no network identity: the ids on the server and client sides differ. The game does not
  refer to them over the network (what is meant to be interactive is not `Static`).
* Editor: a "Static" chip in the Inspector, an icon in the Hierarchy, a suggestion for candidates with a button,
  a "Mark selection Static" action. New terrains are `Static`. Texts in English with a Polish translation.

### 2.2 Incremental AOI, Relevance, sleeping cells
* `InterestGrid` replaces the `SpatialGrid` rebuilt every tick: an entity stays in the grid permanently and changes
  cell only when it crosses a boundary. New / removed entities and changes to the component set
  are detected by the `World`'s structural change log (`World::trackStructuralChanges`), so the classification
  of an entity (replicated? global? owner?) is computed only for changed entities. Positions are
  checked in one linear pass over the dense `Transform` pool (comparing the cell index).
* The component `MultiEngine.Relevance { float radius; }`: a visibility radius per entity
  (0 = `ServerSettings.interestRadius`). Entities with a radius ≤ the default are in the grid and filtered
  by their own radius; entities with a larger radius go into a short list of "wide" ones checked
  separately (so that every player's queries do not grow to the largest radius).
* `SimulationCells`: simulation cells (size `ServerSettings.simulationCellSize`, default 128 m).
  A cell is *active* when some player's viewer is within `wakeRadius` (default interestRadius + 1 cell);
  otherwise it falls asleep after `sleepDelay` seconds. Entities in sleeping cells:
  NPCs (`CharacterController` without an owner) are not moved, physics bodies are deactivated
  by Jolt naturally. For C#: `Simulation.IsAwake(e)`, `Simulation.Lod(e)` (0 = near a player,
  1 = medium, 2 = far/asleep), `Simulation.Due(e, interval)` (a rarer tick far from players),
  the event `CellWoke { Cell, SleptSeconds }` for catching up (timers computed from `Net.Time`
  timestamps). Settings in Project Settings > Network.

### 2.3 MapInstance and ServerHost
* `MapInstance`: World, PhysicsWorld, InterestGrid, SimulationCells, HostSystems, the C# listener,
  `tick()`, replication, members (replication state per client). It does not know the transport: it sends through
  the `IInstanceHost` interface (ServerHost), so it can be moved to another process.
* `ServerHost`: transport, connections, handshake, epoch, routing messages to the client's instance,
  creating / closing instances, transfers. Today's `ServerHost` API (`world()`, `physics()`,
  `addSystem`, …) delegates to the only instance in a transitional stage, and replication regression tests
  check that the behaviour is identical.
* Entity ids may repeat between instances (a client sees one at a time).

### 2.4 The map asset and the map registry
A `*.map` file (JSON, in `Assets/`, with a `.meta` like other assets):
```json
{ "version": 1,
  "name": "Dungeon_Crypt",
  "scenes": ["Assets/Scenes/Crypt.scene"],
  "instancing": { "policy": "PerParty", "maxPlayers": 5, "emptyLifetime": 300, "persistent": false },
  "spawnPoints": [ { "name": "Entrance", "position": [0, 0, 0], "yaw": 0 } ],
  "streaming": { "enabled": false, "cellSize": 256, "cellsFolder": "Assets/Maps/Crypt.cells" } }
```
* Policies: `Shared` (one instance), `Channels` (a new channel once `maxPlayers` is exceeded),
  `PerParty`, `Personal`, `Manual` (only from code / the Instances window).
* Project Settings > Maps (`ProjectSettings/Maps.json`): a list of maps + `defaultMap`. Replaces
  `startupScene`. **Migration**: a project without `Maps.json` that has a `startupScene` gets, in memory,
  a default map `Main` made from that scene (Shared policy); the `.map` file is created only when the
  user saves the map settings. Old scenes load unchanged. The server's `--scene` still works
  (it creates an ad hoc map).
* Game build: `game.json` gets a maps section; `.map` files and cells go to `Content/`.

### 2.5 Map change protocol
```
server → client  ChangeMap(mapId, instanceId, epoch, mapAsset)   (reliable)
client           clears replicated entities, loading screen, loads ClientOnly + Static of the new map
client → server  Ready(epoch)                                    (reliable)
server           creates / moves the player's entity into the new instance, starts replication
```
* `epoch` (u32, grows with every change) is in the header of every server-to-client message
  (Snapshot/Spawn/…): the client drops packets of the old instance; the server ignores Ack/Input with an old
  epoch. The protocol version goes up.
* The player's entity is moved between instances through `saveEntity/loadEntity` (the same components,
  new ids in the new instance), then `setViewer`.

### 2.6 C# API
* `Maps.Transfer(Player, string map, InstanceSelector selector = default)`, `InstanceSelector`
  (`Any`, `New`, `Id(n)`, `Party(id)`, `Personal`).
* `CurrentWorld.Instance` → `MapInstanceInfo { Map, Id, Name }` (e.g. "Dungeon_Crypt#2").
* Events `PlayerEntered { Player }` / `PlayerLeft { Player }` (per instance).
* `[OnMaps("Dungeon_*")]`: a system created only in instances of matching maps (patterns `*`, `?`).
* `GlobalSystem`: process systems without a `World` (chat, party, matchmaking, transfers); their own context
  without a world. Naming: "Instantiate" stays for prefabs; the API uses `MapInstance`.

### 2.7 Cells (World Partition)
* A streaming map is divided into an XZ grid (`cellSize`, default 256 m). Cell `(x, z)` is the file
  `<cellsFolder>/<x>_<z>.cell` in the scene format (the static and dynamic layers in one file,
  distinguished by the `Static` tag), plus `index.json` (the list of cells, bounding boxes, HLOD).
* Editor: the whole map is edited as one `World`; on save, entities are split into cells by
  position (entities without a `Transform` and global ones → `global.cell`). Loading a selected region.
* Server: all cells at startup (collision for everything); server collision streaming comes later.

### 2.8 Streaming on the client
* `CellStreamer`: rings with hysteresis around the camera: full (objects + collision), reduced
  (lower LOD, no collision), HLOD (one merged mesh per cell), horizon (terrain CDLOD).
  File reading and JSON parsing on a background thread, entity creation / GPU upload limited by a per-frame
  budget, a memory budget in the settings.
* Vegetation: GPU instancing (without entities); to check what exists in me.terrain / the renderer.
* A debug overlay in the Game view: loaded cells, memory, streaming times.

### 2.9 Camera-relative rendering
* `SceneRenderer` computes model matrices relative to the camera position (subtraction in double on the CPU),
  a view matrix without translation. No data format changes; `JPH_DOUBLE_PRECISION` as a CMake option
  (`ME_PHYSICS_DOUBLE_PRECISION`, OFF by default; since 0.8 `ME_PHYSICS_EXACT_POSITIONS`, on): the code does not close that path.

### 2.10 Parallelism and sharing
* Instances ticked in a thread pool (`std::thread` × N, work = instances to tick). Each instance
  has its own C# `WorldContext` (the `[ThreadStatic]` Current already supports that); access to process-wide things
  (transport, sending) through per-instance queues, drained by ServerHost after the tick.
* Empty instances: a tick every `emptyTickDivisor` ticks, closed after `emptyLifetime` (unless persistent).
* Static physics shapes shared within a map: a cache of Jolt shapes (`RefConst<Shape>`)
  per map, passed to instances.

### 2.11 Inspection and management
* A **Maps** window (list of maps, settings), an **Instances** window (Window > Server): a tree Process → Map →
  Instance → Players, statistics (players, entities, tick time, memory), actions (move a player,
  create / close / lock an instance, kick). Works in Play Mode and when connected to a dedicated server
  through the admin channel.
* Choosing the instance in the Scene view and the Hierarchy; the Game view shows its own client.
* Play Settings: a start map per test client.
* A cell map in the editor, a server view (active / sleeping cells, players, tick cost per region).
* An admin channel (a separate port, a token from a file / environment variable), server console commands,
  MCP tools: `list_instances`, `transfer_player`, `create_instance`, `close_instance`.
* Logs and the profiler with an instance prefix (`[Dungeon_Crypt#2]`).

---

## 3. Stages

| # | Stage | Scope |
|---|---|---|
| 1 | Static layer | `Static`, loading on both sides, skipping in replication, editor (chip, icon, suggestion), `Static` terrain, tests |
| 2 | Incremental AOI, Relevance, sleeping cells | the `World` change log, `InterestGrid`, `Relevance`, `SimulationCells`, C# `Simulation`, tests |
| 3 | MapInstance | extraction from ServerHost, per-instance hooks, NativeApi, replication regression tests |
| 4 | Map asset and registry | `.map`, `MapRegistry`, policies, Project Settings > Maps, `startupScene` migration, game build |
| 5 | Map change | `ChangeMap/Ready/epoch`, reloading the map on the client, moving the player, tests |
| 6 | C# API | `Maps.Transfer`, `CurrentWorld.Instance`, `PlayerEntered/Left`, `[OnMaps]`, `GlobalSystem`, docs |
| 7 | Editor: multiple instances | PlaySession with instances, the Maps / Instances windows, instance choice, Play Settings per client |
| 8 | Cells | cell format, per-cell saving in the editor, loading a region, cell map |
| 9 | Client streaming | async, rings, HLOD, vegetation, debug overlay |
| 10 | Camera-relative rendering | camera-relative matrices, a CMake option for double-precision physics |
| 11 | Parallelism | thread pool, putting empty instances to sleep, shared static shapes |
| 12 | Admin + MCP | admin channel, server console, MCP tools, per-instance logs / profiler |

---

## 4. Decisions and plan changes along the way

* **Static in me.netcode, not in core**: `ServerOnly/ClientOnly/AlwaysRelevant` are there too, and the meaning
  of `Static` concerns replication.
* **The server does not keep static decoration** (`Static` entities without `Collider`/`Terrain`): memory savings
  in an open world; this changes the server's `entityCount()` compared with today only
  for scenes that use `Static`.
* **Which components the server needs on static entities is declared by packages**: a new flag
  `ComponentDesc::serverStatic` (`ComponentRegistry::setServerStatic`), set for `Collider`
  (me.physics), `Terrain` (me.terrain) and `WaterSurface` (me.water, swimming). me.netcode does not know
  other packages' component names.
* **Scene loading**: `withoutClientOnly` / `loadClientOnlyEntities` replaced by
  `serverPart(scene, registry)` and `loadClientPart(world, scene)` (+ `sceneLayer(entity)`).
* **A Static candidate in the editor**: has a `Transform` and a `Model`/`Collider`/`Terrain`, has no
  game components (outside `MultiEngine.*`), `CharacterController`, camera, moving `RigidBody` or
  components with Unreliable fields (other than `Transform`).
* **Stage 2, AOI**: `SpatialGrid` removed, replaced by `InterestGrid` (entities permanently in cells,
  a cell change only when crossing a boundary, a per-entity radius in the grid element). `World`
  got `trackStructuralChanges/takeStructuralChanges` (creation, removal, adding/removing a
  component, an owner change) and `forEachWith` (iteration over the dense pool). ServerHost keeps an index
  of replicated entities (`Grid` / `Wide` / `Global` + owner) and recomputes it only for changed
  entities; `Relevance` radii are checked in a separate pass over the `Relevance` pool (it is an ordinary field),
  positions in one pass over the dense `Transform` pool.
* **Stage 2, sleeping cells**: `SimulationCells` (me.netcode), settings in Project Settings >
  Network (`sleepCells`, `simulationCellSize`, `sleepDelay`, `farTickInterval`). The server does not move
  NPCs (`CharacterController` without a player) in sleeping cells; C# gets `Simulation.Lod/LodAt/
  IsAwake/ShouldTick` and the `CellWoke` event through `NativeApi` v11 (`serverSimulationLod`). Physics
  bodies (Jolt) go to sleep by themselves, with no changes to me.physics. Sleeping is on by default; cells
  without players sleep from server start (the first `CellWoke` has `SleptSeconds` = the time since start).

* **Stage 3, MapInstance**: `me/replication/MapInstance.h`: World, physics, native systems, the listener
  (game code), `InterestGrid`, `SimulationCells`, members (replication state per player). It sends only
  through `IInstanceHost` (`send`, `kick`). `ServerHost`: transport, connections, handshake, routing
  Ack/Input/RPC to the player's instance, `createInstance` / `closeInstance` (players get kicked) /
  `closeAllInstances` (process shutdown, no kicks), `defaultInstance()` (where new players go),
  `setInstanceCallbacks(setup, teardown)`: in it the process (PlaySession, dedicated server) prepares
  the instance: package hooks, scene, listener, `start()`. The id type: `MapInstanceId` (not `InstanceId`:
  that name already exists in me.audio).
* **API for packages**: `NetcodeHooks::onInstanceCreated/onInstanceDestroyed(MapInstance&)` (physics,
  animation and water moved from `onServerCreated`), `IGameModule::createServerListener(MapInstance&)`;
  `kPackageAbiVersion` 4 → 5. The server handle in `NativeApi` and in package exports (`CurrentWorld.NativeHost`)
  is now a `MapInstance*`: signatures unchanged, game C# code unchanged.
* **Regression**: the "replication regression" test compares the bytes, snapshots and entities of a deterministic session
  (the native demo, 3 clients, 60 ms) with the numbers measured before the split: identical. With jitter and
  packet loss the numbers differ, because players are now in the map by `ClientId` (previously by
  `ConnectionId`), so the send order, and with it the simulated network's random draws, is different; replication
  convergence on such a network is still checked by `testReplicationConverges`.
* **The editor** shows `EditorApp::viewedInstance()` in Play Mode (the default instance for now; the choice comes in stage 7).

* **Stage 4, the user's decisions** (asked, because this is the project file format): maps as `.map` files in
  `Assets/` (an asset with an id, `AssetType::Map`) + `ProjectSettings/Maps.json` (`maps`: a list of ids, `defaultMap`);
  the `startupScene` migration **in memory** (a project without a Maps section gets a "Main" map from the startup scene,
  nothing is saved, `startupScene` stays in `.meproject` for older editors); a map is named
  after its file (`Dungeon_Crypt.map` → "Dungeon_Crypt").
* **Stage 4, code**: `me/maps/Maps.h` (me.netcode): `MapDefinition` (file format, value clamping),
  `MapSettings`, `MapRegistry` (loading through `AssetDatabase`, migration, ad hoc maps), `loadMapScenes`.
  `ServerHost::setMaps` / `placeFor(map, client, group)`: the policies Shared / Channels (limit, default
  100) / PerParty (`group` = party; without a party, a one-person party) / Personal / Manual, instance
  locking (`setLocked`), closing empty ones after `emptyLifetime` (`persistent` maps never; default
  `persistent = true`). New players → `placeFor(defaultMap)`. Dedicated server: `--map`, `--scene` as
  an ad hoc map; the default map's Shared/Channels instance starts at once. `GameRuntime::maps()` (server and
  client). `PlaySettings`: `maps` (`PlayMap`: definition + scenes as JSON) and `startMap` instead of `sceneJson`;
  the editor plays the open scene's map (with unsaved changes) or an ad hoc map from the scene alone.
* **Stage 4, editor**: Project Settings > Maps (list, a new map from the open scene, adding an existing
  `.map`, scenes, policy, limits, lifetime, spawn points, streaming), an inspector for the `.map` asset, "Set as
  startup scene" sets the first scene of the default map (a project from before maps: `startupScene`), new
  projects get `Assets/Maps/Main.map` right away. The Maps window (stage 7) will use the same page.
  Until stage 5 the client always loads the client part of the default map (the map change protocol comes in stage 5).

* **Stage 5, protocol 3**: `Welcome` (id, tickRate) → `ChangeMap(epoch, map name, asset id, instance id,
  instance tick)` → the client: removes replicated entities (`onEntityDespawned`), clears the replication and
  prediction state, swaps the map's client part (`ClientHost::setMapLoader`; the same map = no reload),
  `onMapChanged` → `Ready(epoch)` (in the reliable queue after the RPCs for the old map, which the server drops).
  Entering the game for the first time is the same sequence (epoch 1). `Epoch` is the first record of every unreliable
  packet in both directions; reliable ones are ordered, so they do not need it. `ClientHost::mapReady()`
  (the loading screen in the game client: until the first state of the new instance or 1 s).
* **Stage 5, transfers**: `ServerHost::transfer(player, map, group, spawn)` / `transferTo(player, instance,
  spawn)`. The player's entity = their viewer, if the player owns it: `onPlayerLeft` (the entity still
  exists) → `saveEntityTree` (the entity and everything attached to it through `Attachment`) + `destroy` → after `Ready`:
  `loadPrefabEntities` (new ids, `Attachment::parent` remapped to the new ones), owner, spawn point
  (empty = the first; a map without points = position unchanged) → `MapInstance::arrive` → `onPlayerEntered(player,
  entity)`. The first entry → `onClientConnected` as before. A disconnect during a transfer loses the carried
  entity (the game can save it in `onPlayerLeft`). The "replication fingerprint" test has new numbers (entry waits
  for Ready, the epoch record).
* **Stage 6, C# API**: `Maps.Transfer(player, map, InstanceSelector.ByPolicy | Party(id) | Exactly(instance),
  spawnPoint)`, `Maps.Instances / Open / Close / SetLocked / GetSpawnPoint / Current`, `CurrentWorld.Instance`
  (`MapInstanceInfo`: map, id, players, lock, group) and `CurrentWorld.IsGlobal`; the events `PlayerEntered`,
  `PlayerLeft` (emitted natively by `MapInstance`) and `MapChanged` (client); `ServerSystem.OnPlayerArrived` /
  `OnPlayerLeaving` (synchronous: events are deferred, and the transferred player's entity disappears at once);
  `[OnMaps("Dungeon_*")]` (`*`, `?`, case-insensitive): a server system is not created in other
  maps, a client system runs only on matching maps (checked in `ForEach`, RPC and event handlers).
* **Stage 6, global systems**: `GlobalSystem` + `GlobalNet` (the process's players, sending to a player in any
  map, kick). Natively: `IProcessListener` in `ServerHost` (start, a tick before the instances, connection after the
  handshake, disconnection, every RPC, which the player's instance gets as well) and the process world (`processWorld()`, never
  replicated; the task description said "without a World": a world is needed for the events and state of global
  systems, but it contains no map entities). `CurrentWorld.NativeHost` in global code = 0 (native packages
  check for an empty host); `IsServer` = true (e.g. `Db` works).
* **Stage 6, the instance boundary**: `IInstanceHost` extended with process services (`transfer`, `transferTo`,
  `instanceSummaries`, `openInstance`, `closeInstance`, `setLocked`, `mapDefinition`, `clients`, `sendRpcTo`):
  an instance still knows the process only through this interface. `NativeApi` v12, exports `CreateGlobalWorld`,
  `PlayerMoved`. The server context's name in logs is the instance name ("Dungeon_Crypt#3").
* **Stage 7, editor**: choosing the server instance in the Hierarchy world menu and (new) in the Scene view toolbar
  (`viewedInstanceId_`; the Inspector shows the chosen instance's entities, the Game view still its own client). The windows
  Window > Server > **Maps** (the same page as Project Settings > Maps) and **Instances** (Process → Map →
  Instance → Players: players, entities, awake cells, tick time, memory; actions: show, lock, close,
  new instance, move player, kick), for now for the Play mode server; a dedicated server through the admin
  channel in stage 12. Play Settings: a start map per client ("Map" or "Map#2": a second instance,
  opened when needed; `PlaySettings::clientStartMaps`, `ServerHost::setJoinPlacement`); the client loads
  its start map in advance. `MapInstance::Stats` has the tick time, `World::approximateBytes()` the memory.
* **Stage 8, cells**: `me/maps/MapCells.h`: `<map>.cells/` next to the `.map` file (`MapDefinition::cells`,
  set by `MapRegistry`), `global.cell` + `x_z.cell` (scene format) + `index.json` (cell size,
  entity count and bounds per cell). The global part gets entities without a `Transform`, with `AlwaysRelevant`,
  with an `alwaysRelevant` component (terrain, sun, water), and the camera / UI / audio listener (client things for the whole
  map). `AssetDatabase` skips `*.cells` folders (they are map data, not assets: no `.meta`). The server
  (`loadMapScenes`) loads the map's scenes and all cells.
* **Stage 8, editor**: `EditScene::loadCells(folder, cellSize, region)`: cells (all or a region) as
  one edited scene; `saveFile` saves per cell (empty cells of the region disappear, an entity moved
  into an unloaded cell is appended to its file), "Save As" saves an ordinary scene. In Project Settings >
  Maps (and the Maps window), for a streaming map: a cell map (cells with entities, loaded ones highlighted,
  selecting a region by dragging), "Edit all cells", "Edit the region", "Add the open scene to the cells".
  Play mode uses the unsaved state of the edited cells (+ cells outside the region from disk).
* **Stage 9, client streaming**: `me/maps/CellStreamer.h` (me.netcode): rings Full (with collision, for
  prediction) / Reduced (without `Collider`) / Hlod / nothing, with hysteresis; reading and parsing on a worker thread
  (nearest first, stale requests dropped by a generation number), entity creation on the client
  thread limited by `entitiesPerFrame`, a cell's old level stays until the new one is complete; a memory budget
  (an estimate from the JSON size): requests only within the budget; above it, the farthest cells drop out.
  Sources: a folder (`cellsFromFolder`, build) or memory (`cellsFromMemory`, Play mode with unsaved changes:
  `PlayMap::cells`). The client loads the map's scenes and `global.cell` right away and streams the rest
  (`ClientHost::setCellStreamer`, center = the highest-priority camera or the player's own character; `MapLoader`
  gets `ClientHost&`). The server still keeps all cells.
* **Stage 9, HLOD**: "Build HLODs" in the cells section: a cell's static models → one mesh (vertices
  relative to the cell center, color from the tint) simplified by vertex clustering (step = cell size / 64)
  → `Library/Imported/<id>.mesh` (a fixed id per cell; the game build copies all `.mesh` files anyway), the id in
  `index.json` (`hlod`; saving cells keeps the id; rebuild after changes). Impostors on the horizon
  are not done: the horizon is covered by the (global) CDLOD terrain.
* **Stage 9, vegetation**: a `Foliage` component (me.rendering, mirrored in C#) + a `.foliage` file
  (`AssetType::Foliage`): instances of one mesh without entities; `WorldView` turns them into DrawItems, which the
  renderer merges into one instanced call anyway (culled beyond `maxDistance` from the active camera,
  a file cache with refreshing). In the editor: Hierarchy → "Convert to Foliage". Placing with a brush on
  terrain: later.
* **Stage 9, overlay**: `render::drawStreamingOverlay` (a header in me.render.universal): cells around the camera
  per level, loading, memory, times; game client F3, editor Play Settings > Streaming overlay.
* **Stage 10, a plan change (camera-relative rendering)**: instead of recomputing every model's matrix relative to the
  camera in double, `SceneRenderer::render` shifts the whole frame by a **render origin**: the camera position
  rounded to 1000 m on the XZ plane (height stays). Reasons: positions in the engine are floats anyway
  (`Vec3`, `SceneInstance::position`), so double on the CPU would gain nothing; subtracting a multiple of 1000 m is
  exact, and vertices near the camera reach the GPU as small numbers (shader and depth precision); a fixed
  origin between steps does not break TAA/motion vectors, and a 1000 m step does not move the editor's grid lines.
  Shifting the origin clears the previous instance matrices (like a camera cut). With origin 0 (maps up to ~500 m)
  the path is exactly the same as before. Shifted: the view matrix, the camera position, DrawItems, lights,
  fog volumes, water, terrain. VFX effects keep particles in world space (they live longer than an origin step), so their
  shaders subtract `meFrame.origin` themselves (particle center, trails, particle lights, depth collisions, sorting).
  Terrain, water (ocean), fog and cloud noise is computed from the world position (`meAbsoluteWorld`), so it does not jump.
  In Shader Graph "World" = render space (camera-relative), "Absolute World" = the world
  (`Position` and `Transform` add the origin). The CMake option is called `ME_PHYSICS_DOUBLE_PRECISION` (OFF; it turns on
  Jolt's `DOUBLE_PRECISION` = `JPH_DOUBLE_PRECISION`); it is not enabled or built in CI. A render_tests test:
  the same scene 50 km from the center gives the same image.
* **Stage 11, parallel instances**: `ServerHost::tick` ticks instances in a thread pool (`ServerSettings::instanceThreads`,
  in the project Network > Map instances; 0 = CPU cores, 1 = one after another; the calling thread works too). Instead of
  per-instance send queues from the plan: **everything an instance asks the process for** (packets, transfer, transferTo,
  openInstance, closeInstance, setLocked, kick, sendRpcTo) goes into that instance's queue during the tick and is
  executed after all ticks, instance by instance. That way the process state does not change during the tick
  (reads: instance lists, players, maps are safe from any thread), and the result does not depend on the number
  of threads (test: 4 instances, 1 and 4 threads → the same bytes at the clients). A semantic change: a transfer from a
  server system returns "accepted" (the player and the map exist), and the move happens after the tick; if it then
  fails (Manual without an open instance), it is logged. `openInstance` during a tick reserves the id at once
  (atomically) and the instance is created after the tick: the ids of instances opened in the same tick by different instances
  can depend on thread order. A C++ exception from an instance tick is logged and does not kill the process.
* **Stage 11, empty instances**: an instance without players ticks every `emptyTickInterval` ticks (Network > Empty
  instance tick interval, default 4; in `ServerSettings` default 1, so that the library without settings works as
  before), spread by id. Its time (tick, `time()`) runs slower: a deliberate choice instead of a tick with a
  larger step (physics and prediction assume a fixed step). Closing after `emptyLifetime` already existed (stage 4).
* **Stage 11, shared static physics**: the code already shared mesh and height field shapes across the whole process (better than
  "per map" from the plan) (a cache by collision file, with a mutex). Added: a cache of primitives
  (box / sphere / capsule by size and scale, limit 4096), so identical colliders in all instances of a map
  share one Jolt shape. The shared `JobSystemThreadPool` got more barriers (256) and jobs, because several physics
  worlds run `Update` at once (each has its own `TempAllocator`).
* **Stage 11, C#**: static dictionaries read during a tick (`EventRouter`, `ComponentTypes`, profiler
  names, the world registry in `Bootstrap`) are concurrent; `WorldContext.Current` was already `[ThreadStatic]`.
  Documentation: server system code should not share `static` fields between instances without a lock.
* **Stage 12, admin**: `me/replication/ServerAdmin.h` (me.netcode): commands as JSON (`status` / `list_instances`,
  `transfer_player`, `create_instance`, `close_instance`, `lock_instance`, `kick`, `help`) executed on the
  server thread between ticks: one source for three inputs: the dedicated server console (stdin, read on a separate
  thread: `status`, `transfer 3 #4`, `open Arena`, `close #4`, `lock`/`unlock`, `kick`, `quit`), the admin channel and
  the editor. The admin channel is HTTP (`POST /admin` with a command, `GET /admin` = status) on a separate port
  (`--admin-port`, `--admin-bind` default 127.0.0.1) with an `Authorization: Bearer` token: `ME_ADMIN_TOKEN`, otherwise
  the file `admin.token` next to the server (`--admin-token-file`), and when neither exists, a random token written to that file.
  HTTP instead of a new protocol over ENet, because it works with curl and scripts, and the editor already had an HTTP server (MCP):
  moved from `editor/src/mcp` to me.netcode (`me/net/HttpServer.h`, the listen address as a parameter) and extended
  with a simple `httpRequest` client (with timeouts for connecting and for the response). No TLS: localhost only by default;
  with `--admin-bind 0.0.0.0` the token goes in plain text (for a trusted network / tunnel), as noted in the documentation.
* **Stage 12, editor**: the Instances window draws the status in the admin format from two sources: play mode (directly) or
  a dedicated server (address, port, a token kept only in memory; requests in the background, status every second, commands
  queued). The MCP tools `list_instances`, `transfer_player`, `create_instance`, `close_instance` (names from the
  task, without an area prefix) work on the server the window shows (the dedicated one when connected and chosen, or
  when play mode is not running).
* **Stage 12, logs and the profiler**: `LogContext` (core): a thread prefix `[Map#2] ` for everything instance code
  logs (tick, RPCs, players entering/leaving, start); C# messages that already start with that name do not
  get it a second time. The profiler zone of an instance tick is called `[Map#2] tick`.

---

## Progress

- [x] 1. Static layer
- [x] 2. Incremental AOI, Relevance, sleeping cells
- [x] 3. MapInstance
- [x] 4. Map asset and registry
- [x] 5. Map change
- [x] 6. C# API
- [x] 7. Editor: multiple instances
- [x] 8. Cells
- [x] 9. Client streaming
- [x] 10. Camera-relative rendering
- [x] 11. Parallelism
- [x] 12. Admin + MCP
