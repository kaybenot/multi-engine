# Single-player games on a networked engine: assessment and plan

Status: **implemented** (stages 1–6 from section 5; stage 7, host co-op: first version, section 8). Concerns: `me.netcode`, `runtime/client`, `me.scripting.dotnet`, the editor (play mode, build, new project), templates and documentation. Deviations from this design: section 7.

## 1. Verdict

**The core stays networked and does not need rebuilding.** A single-player game is a client that starts its own server in the same process (a *local server*) and connects to it over an in-memory network, with no latency and no packet loss. The game code is the same: `Scripts/Shared`, `Scripts/Server`, `Scripts/Client`, with no `if (singleplayer)` branches in gameplay.

The engine already has almost all the parts: the editor does exactly this when you press F5 (`PlaySession`: a server and clients in one process, `LoopbackNetwork`). What is missing is what lets such a game be **shipped and played**: a local server in `GameClient`, a choice of game type, a start menu (local game or connect), pause, saving the game state to slots and a build without a dedicated server.

## 2. Current state

| Area | How it is | What it means for a single-player game |
|---|---|---|
| `PlaySession` (me.netcode) | server + N clients in one process, `LoopbackNetwork` with simulated lag | a ready local-server mechanism, only locked inside the editor |
| `ClientHost`, `Offline` phase | client code runs before connecting (the me.auth login screen) | the natural place for a main menu ("New game / Load / Join") |
| Package contexts | `kContextServer` / `kContextClient`; the editor loads both | a client with a local server can load both the same way |
| `GameClient` (`runtime/client/main.cpp`) | always `connectEnet(host, port)`, connects by itself at startup and retries every 3 s | a game cannot run without a separate server |
| Game build | always `GameServer` + `GameClient`; `Game.Server.dll` does not reach players | a single-player game would require the player to start a server |
| Time | the server ticks continuously; no pause or time scale in the C# API | no pause in menus |
| Saving | `me.database` (key → object), `Prefs`; in C++ `saveWorld(world, withIds)` | no saving of the whole game state to a slot (savegame) |
| Latency | 20 Hz tick, 100 ms interpolation; your own character is predicted | NPCs, projectiles and doors appear about 100–150 ms after the server's decision: in a single-player game this feels "sluggish" |

## 3. Approaches considered

| | A. Local server (recommended) | B. One shared world | C. Client-only game |
|---|---|---|---|
| What it is | the client starts a `ServerHost` in its process, in-memory connection | server and client systems run on one `World`, without replication | all logic in `ClientSystem`, the client stays in the `Offline` phase |
| Game code | unchanged | unchanged in theory, different behaviour in practice | a different programming model |
| Co-op later | almost free (the local server gets a second transport, ENet) | you have to go back to A | a rewrite |
| Fit with the engine's rules | full (`ServerOnly` / `ClientOnly`, `[Sync]`, `OnEntitySpawned`, interpolation, prediction) | breaks them: the client sees server components, `ClientOnly` and `Static` entities exist twice, replication events make no sense | no authoritative physics, maps or server-side database |
| Runtime cost | two worlds (component data; meshes and textures are only in the client), serialization with one player is negligible | the smallest | the smallest |
| Risk | small: this path runs every day in the editor's play mode and in tests | large: bugs that exist only in single-player or only in multiplayer | games that later want multiplayer have no way there |
| Engine work | medium | very large (ClientHost, ServerHost, C# API, analyzer, tests) | small, but without support for the rest of the features |

**Choice: A.** One code path matters more than saving the memory of a second world. The same code is tested in play mode, in network tests and in single-player games, and AI assistants and people write in one style.

## 4. Design

### 4.1 Game type (Project Settings → Player)

```json
// ProjectSettings/Player.json
"gameType": "multiplayer" | "singleplayer" | "both"
```

| Type | Build | Client start | Notes |
|---|---|---|---|
| `multiplayer` | dedicated server + client | connects by itself (as today) or a game menu | `Game.Server.dll` does not reach players |
| `singleplayer` | the client alone with a local server | a local game right away or a game menu | `Game.Server.dll` is in the client |
| `both` | client with a local server + dedicated server | game menu | as above; secrets are not kept in server code, only in the dedicated server's configuration |

A second setting, `startMode`: `auto` (multiplayer: connect to the address from the configuration, singleplayer: start a local game with the start map) or `menu` (the client stays in the `Offline` phase and the game code decides what comes next).

### 4.2 Local server (`LocalServer`, me.netcode)

- Extract the "server + maps + `LoopbackNetwork`" part of `PlaySession` into a `LocalServer` class. `PlaySession` keeps using it (the editor's play mode = a local server + N test clients), so there is one implementation.
- With `gameType != multiplayer`, `GameClient` loads packages with the `server | client` context and `Game.Server.dll` (like the editor).
- First version: the server ticks on the client thread, before the client update (like `PlaySession::update`), which gives a deterministic order and simple debugging. Optionally a separate thread later.
- The local player has a fixed account `local` (without me.auth), so after loading a save the character returns to them.
- A later stage: "Open game to friends": `LocalServer` adds an ENet transport next to the in-memory loop (host co-op).

### 4.3 Session: game code decides where to play (C# API, client)

```csharp
// Scripts/Client/MainMenuSystem.cs (API design, does not exist yet)
public sealed class MainMenuSystem : ClientSystem
{
    void OnNewGame()  => Session.StartLocal(new LocalGame { Map = MapNames.Village, Save = "slot1" });
    void OnContinue() => Session.StartLocal(new LocalGame { Save = SaveGames.Latest });
    void OnJoin(string address) => Session.Connect(address);   // multiplayer / both only
    void OnQuitToMenu() => Session.Leave();                    // local game: save and stop the server
}
```

- `Session.Mode`: `None` (menu), `Local`, `Remote`; `Session.IsLocal`.
- On the server side: `Net.IsLocal` in `ServerNet` / `GlobalNet` (e.g. pause allowed only locally, no anti-spam limits).
- The editor's play mode plays the built game (added during implementation): with `startMode = auto` test clients are in the game right away as `Local` (singleplayer) or `Remote` (multiplayer, both: the built client would connect), with `menu` they stay offline. `Net.IsLocal` of the play-mode server: singleplayer `true`, multiplayer `false` (the play-mode server stands in for the dedicated one), both: according to the client's last request. If play mode always returned `Local`, a multiplayer game tested in the editor would take a different code path than after building (e.g. a save button available only locally). `Connect` in play mode connects to the play-mode server (the address is ignored), `Leave` restarts that test client offline, and the server keeps running.

### 4.4 Time: pause and scale

- `Simulation.Paused` and `Simulation.TimeScale` (server). Pause = the server does not tick (game events stop, physics stops), the client keeps drawing and handling UI.
- The client asks through a `ServerRpc` (`Session.RequestPause(true)`), the server decides: locally always yes, in multiplayer according to game code (e.g. admins only).
- `ClientNet.ServerPaused` for UI; interpolation stops together with the server.

### 4.5 Saved games (slots)

- `SaveGames.SaveAsync(slot)`, `LoadAsync(slot)`, `List()`, `Delete(slot)` (server). Saves all map instances, the global world, the assignment of players to entities and the simulation time. Basis: `saveWorld(world, withIds = true)` + a header (schema version, date, map, a thumbnail from the client).
- `[Transient]` on a component or field: do not save (transient state, caches).
- Files in the user folder, next to Prefs: `%APPDATA%\Company\Game\Saves\<slot>.mesave`, an atomic write with a `.bak` copy (like Prefs).
- Versioning: a hash of the component schema in the header; on a mismatch it loads by field names (like scenes) and skips unknown fields with a warning.
- `me.database` still works (e.g. SQLite in the user folder); the documentation explains when to use save slots and when a database (account progress, leaderboards).
- Added during implementation: `LocalGame.Save` is that game's slot: if it holds a save, the game continues it, if not, it starts a new one and saves it there on exit (`Session.Leave`, another game, closing the client). A loaded player returns to their entity through `OnPlayerArrived` (instead of `OnPlayerConnected`), and `SaveGames.Loaded` tells the instance that its world comes from a save (do not spawn the starting objects a second time). File: the first line is a JSON header (the slot list reads only that), the second the state. `[Transient]` is read when components are registered (reflection), so the generator did not need to change. Pause does not block `await`: a paused server gives worlds an "idle" frame for continuations.

### 4.6 Latency in local mode

Separate settings for the local server (Project Settings → Network → *Local*), because in memory there is no bandwidth limit and no lag:

| Setting | Network | Local (default) |
|---|---|---|
| tickRate | 20 | 60 |
| interpolationDelay | 0.1 s | 1.5 ticks (about 25 ms) |
| snapshotBudgetBytes | 1200 | no limit |
| own-character prediction | yes | yes (negligible cost, the same code as over the network) |

A later stage, if action games need it: the local server runs a tick right after the player's commands in the same frame, and the client draws the newest state without an interpolation buffer.

### 4.7 Game build

- `singleplayer`: only the client folder (`Builds/Windows/<Game>/`) with `Game.Server.dll`, the packages' server libraries and the server version of the maps.
- `both`: the client as above + `<Game>Server` as today.
- The build settings show what reaches players (a warning: "server code is in the client").

### 4.8 Editor and templates

- New project: choice of game type. `AGENTS.md` in two variants (the first sentence and the saving rules).
- Play mode with `singleplayer`: 1 client by default, no simulated lag, the Network panel under "advanced".
- Project Settings → Network hide what does not matter with `singleplayer` (port, maxClients, handshake timeouts).
- The MCP tool `play_run` gets the game type, and `project_info` returns it.

### 4.9 What not to change

- The `Scripts/Shared | Server | Client` split. It stays in single-player games too: a game can get co-op later without a rewrite, and the engine's rules (analyzer, AGENTS.md) are the same.
- Replication, AOI, sleeping cells, prediction. They work the same; in memory they are simply faster.

## 5. Stages

1. `LocalServer` extracted from `PlaySession`; `GameClient` with a local server; `gameType` and `startMode`; the `singleplayer` build. Test: a single-player game starts without `GameServer`, a `local server` test in `engine_tests`.
2. The `Session` API (StartLocal / Connect / Leave / Mode), `Net.IsLocal`, a "Main Menu" sample.
3. Pause and time scale.
4. Saved games in slots + `[Transient]` + a sample.
5. Editor: new project, play mode, settings, `AGENTS.md` templates.
6. Documentation: a manual page "Single-player and multiplayer games" and a tutorial (the tutorial code compiled in `build.bat test`, like the others).
7. Later: host co-op (local server + ENet).

## 6. Tutorial draft: single-player versus multiplayer

The rule: **write a single-player game the same way as a multiplayer game for one player.** Logic on the server, presentation on the client, data in components. The differences are in a few places:

| Topic | Multiplayer game | Single-player game |
|---|---|---|
| Where the logic runs | dedicated server | a local server in the game process (the same code) |
| Start | `Session.Connect` or automatic connection | `Session.StartLocal` or automatic start |
| Validating messages from the client | mandatory (cheating) | keep it: it costs nothing, and the game is ready for co-op |
| `[Sync]`, `OwnerOnly` | save bandwidth and protect data | still decide what the client sees; security does not matter |
| Saving | `me.database` (accounts, progress on the server) | `SaveGames` slots; a database only when needed |
| Pause | usually none, the world keeps living | `Simulation.Paused` from the menu |
| Accounts | `me.auth` | not needed |
| Tick and latency | 20–30 Hz, interpolation about 100 ms | 60 Hz, about 25 ms |
| Build | server + client | the client alone |

Typical mistakes that break a game only in multiplayer (worth avoiding in single-player games too):

- state the logic needs kept in a client system instead of in a component on the server;
- the client assumes it sees every entity (over the network it only sees those within AOI range);
- decisions (a hit, picking up an item) made on the client instead of on the server.

## 7. Implementation: deviations and additions

User documentation: the manual page [Single-player and multiplayer games](../manual/en/09-single-and-multiplayer.md) and the tutorial [6. A single-player game](../tutorials/en/07-singleplayer.md).

- **`GameSession` (me.netcode).** The game client's session (one `ClientHost` and, in a local game, a `LocalServer`) is an engine class, not code in `runtime/client/main.cpp`. That way the same path (local start, menu, exit, saving on exit) is tested in `engine_tests` without a window. Requests from C# go through the `ISessionControl` interface, implemented by `GameSession` (the game client) and `PlaySession` (play mode).
- **A menu without a new client phase.** An offline client waits for a target thanks to a gate on the credential source (`gatedCredentials`), so the menu works with and without `me.auth`. `Leave` gives a new client (world and systems from scratch), because `ClientHost` does not come back from the `Closed` phase. Entering the game from the menu keeps the client.
- **The editor's play mode plays the build** (4.3): `Session.Mode` is `Local` only in a single-player game, `Remote` in a multiplayer one, and `Net.IsLocal` of the play-mode server follows from the game type. If play mode were always "local", a multiplayer game tested in the editor would take a different code path than after building.
- **Pause.** The player's request is a protocol message (`PauseRequest`, answered by `SimulationState`), not a game `ServerRpc`. So it works without game code and also while the server is stopped. In a multiplayer game `GlobalSystem.OnPauseRequested` decides. `TimeScale` does not change the movement of player characters (their movement is predicted in the client in real time). A paused server gives worlds an "idle" frame, so code after `await` (e.g. saving the game) runs during pause.
- **Saved games** (4.5): `LocalGame.Save` is the game's slot (a continuation, or a new game saved there on exit and on closing), a loaded player gets their entity through `OnPlayerArrived`, and `SaveGames.Loaded` tells the instance that the world comes from a save. Folder: `Saves/` next to Prefs (the user folder, `Saved/` for a portable game and for the server), `Saved/SaveGames` in the editor. A `.mesave` file is two JSON lines (header, state), so the slot list reads only the headers. `[Transient]` is read when components are registered (reflection), with no changes to the generator. The thumbnail is a PNG supplied by game code (`SaveOptions.Thumbnail`); the engine does not take a screenshot by itself.
- **Local game settings** (4.6) are in the `Network` section (`"local": {...}`), not in a separate section. `snapshotBudgetBytes = 0` means no limit.
- **`play_run`** did not get separate game-type information: `project_info` returns `gameType` and `startMode`, and play mode picks the settings by itself (4.8).

## 8. Stage 7: host co-op (first version)

A player opens their local game to friends (`Session.OpenToNetwork(port)`, `CloseToNetwork`, `IsOpenToNetwork`). Friends connect with the usual `Session.Connect`.

- **`JoinedTransport` (me.netcode).** `ServerHost` reads one transport, so from the start `LocalServer` gives it a transport made of two: the in-memory network (always there) and a second transport that can be attached and detached while the game runs (`LocalServer::openToNetwork` / `closeToNetwork`). Connection ids of the second transport have the top bit set (`kRemoteBit`), so they never clash. Detaching gives the server a `Disconnected` event for every network connection, and so does a disconnect by the server (a kick), as with the in-memory network.
- **ENet only in `GameClient`.** `GameSession::Setup::listenRemote` opens the port (`listenEnet` in the game client, port `0` = the Network section's port, as many friends as Network > Local game > Max friends allows, 32 by default). me.netcode does not depend on me.net.enet; the `engine_tests` case uses a second in-memory network instead.
- **Accounts.** Without me.auth the player in memory has the account `local` (a saved game finds them again) and friends get guest accounts `guest-<client id>`. With me.auth the game's authentication decides, as on a dedicated server.
- **Snapshot budget per connection.** `IInstanceHost::snapshotBudget(client, fallback)`; `LocalServer` sets `ServerHost::setConnectionBudget`: no limit in memory (the local setting), `Network.snapshotBudgetBytes` over the network. The server keeps its local tick rate (60 Hz); the friends' clients interpolate with their own network settings.
- **Game type `both`.** A friend needs `Session.Connect`, which a single-player game does not have, so `OpenToNetwork` refuses in a `singleplayer` game.
- **The editor's play mode** does not open the game (`ISessionControl::openToNetwork` refuses by default): test clients are in one game anyway.
- Main Menu sample: key O opens and closes the game to friends.

### Open questions (guessed in the first version)

Questions 1, 2 and 6 are answered by stage 8 (section 9), question 3 by section 10.

1. ~~**A stable account for a friend.**~~ Done: a guest id kept by the friend's client (9.1).
2. ~~**Game type.**~~ Done: Player > Host co-op for `singleplayer` games (9.2).
3. ~~**`Net.IsLocal` while open** stays `true`: any player's pause request is granted and "local only" cheats are available to friends too.~~ Done: `Net.IsHost(player)` (section 10).
4. **Connection limit** (64) and a 60 Hz tick over the network: no measurements, rough values.
5. **NAT.** The host asks its router to forward the port (NAT-PMP, UPnP), and with a rendezvous service friends join with a
   code: hole punching, or the service's relay (`docs/design/network-security.md`, sections 6.1 and 6.2).
6. ~~A separate thread for the local server and a server tick right after the player's commands.~~ Done (9.3, 9.4).

## 9. Stage 8: host co-op, stage 2

ROADMAP item 1: stable accounts for friends, co-op in single-player games, the local server on its own thread and a server
tick right after the player's commands.

### 9.1 Stable guest accounts

- **Decision.** Without package me.auth a game that allows host co-op keeps a random id for its player (32 hex digits in
  `guest-id.txt` next to `prefs.json`, so `--user-data` gives a second copy on one PC its own) and sends it in the Hello as
  the credential of provider `guest` (`guestCredentials`). The host's `LocalAuthenticator` turns it into the account
  `guest:<20 hex digits of BLAKE2b(id)>`; a client without an id still gets `guest-<client id>`.
- **Why a hash.** Whoever knows a guest id can play as that guest, and game code may show account ids to other players. The
  host sees the id anyway (it is the credential), so the hash protects the id from other players, not from the host. Nothing
  proves an id belongs to its friend; that is the same trade-off as me.auth's `guest` provider (its accounts are
  `guest:<SHA-256 prefix>`; the two never meet, a game uses one or the other).
- **Considered.** Keeping the id in C# Prefs (the proposal of section 8): the engine writes `prefs.json` only through C#, and
  a C++ write next to it would race with `Prefs.Save`; a separate file avoids that. A key pair with a signature (a real
  identity): more than friends' co-op needs, and me.auth exists for that.
- **Duplicates.** A second connection with an id that is already in the game is refused (`duplicate_login`), otherwise two
  players would share one entry of a saved game.
- **Reach.** The id is sent only by games that allow host co-op and only when no me.auth credential source exists. A
  dedicated server without me.auth ignores credentials, so `both` games lose nothing.

### 9.2 Co-op in single-player games

- **Decision.** Player > **Host co-op** (`hostCoop`, off by default, shown for `singleplayer`): `Session.OpenToNetwork` works,
  and so does `Session.Connect` (to join a friend's game). The build stays a client alone, start mode `auto` still starts a
  local game. `both` keeps allowing it without the switch.
- **Considered.** Allowing it in every `singleplayer` game: a game whose author never thought of other players (a pause that
  stops everyone, cheats in server code) would get a co-op button by accident. Telling authors to switch to `both`: that also
  builds a dedicated server they do not want.
- `ProjectSettings::PlayerSettings::allowsHostCoop()` / `connectsOverNetwork()`, `ISessionControl::canOpenToNetwork()`
  (C# `Session.CanOpenToNetwork`, bit 4 of the session caps, so a menu shows the button only when it can work). Play mode
  answers like the build, and its `OpenToNetwork` still refuses. Project Settings > Network shows the network settings for
  such a game (friends come over the network).

### 9.3 The local server on its own thread

- **Decision.** Network > Local game > **Server loop** `thread`: `LocalServer::startThread()` ticks the server by the clock on
  a thread of its own (it sleeps until the next tick is due, catches up at most 8 ticks like `update`). `GameSession` starts it
  after a saved game is restored. Opt-in: `frame` stays the default.
- **Locking.** One mutex in `LocalServer` is held while the thread ticks and by every call that touches the server from the
  client's thread (`openToNetwork`, `closeToNetwork`, `remoteConnections`, `saveLocalGame` through `lock()`). Play mode
  does not use the thread. The in-memory
  network (`LoopbackNetwork`) has its own lock now (recursive: endpoints call back into it); the order is always the server's
  lock, then a network's, never the other way.
- **Questions do not wait.** `openToNetworkActive`, `remoteConnections` and `networkReach` (C# `Session.IsOpenToNetwork`, the
  status line) are asked every frame. They took the same lock, so a game open to friends waited for whole ticks: The Road's
  frames still took up to 9.8 ms. Now they answer from what the last tick left (networkReach: from the last answer while a tick
  runs). Measured on its test ground in the cloud, 80 FPS, the game's part of a frame: 6.4 ms with `frame` (2.5 to 9.2 ms at the
  10th and 90th percentile), 3.4 ms with `thread` before (2.4 to 5.5), 2.8 ms after (2.3 to 3.4).
- **Why opt-in.** Game code of the client and of the server now runs at the same time. Worlds are separate and C#'s
  `WorldContext` is per thread already (map instances tick on worker threads), but static fields in `Scripts/Shared` are
  shared; a game that has them would break in ways that are hard to debug. Pause, saving from game code and `await` run on
  the server's thread as before.
- **Considered.** Running the server on the job system: its tick already uses workers for map instances; a dedicated thread
  keeps the tick's own order and its timing.

### 9.4 A server tick right after the player's commands

- **Decision.** Server loop `afterCommands`: `GameSession::update` runs the client first (input, game code, commands and RPCs go
  out), then the server's ticks, then `ClientHost::receive()` takes what they sent and shows the newest tick before the frame is
  drawn. The local client's interpolation delay is 0 (and lag compensation's too), so it draws the newest state.
- **Result** (`engine_tests`, "server loops"): with `frame` an RPC's answer arrives one frame after the request and other
  entities are drawn 0.5–1.5 ticks behind; with `afterCommands` every answer arrives in the frame of its request and the render
  lag is 0.
- **Cost.** Without an interpolation buffer, entities the client does not predict move in steps of the tick rate (60 Hz by
  default) and a frame without a tick shows the previous one; games that want this raise the local tick rate.
  `receive()` runs no game code: events it causes reach game code in the next update.
- **Considered.** Ticking the server once per frame with a variable `dt`: breaks the fixed tick that physics, prediction and
  the input stream rely on. Extrapolating instead of no interpolation: wrong positions after every change of direction.
- Play mode of a `singleplayer` game ticks after the commands too (`PlaySettings::ticksAfterCommands`), so the game feels the same
  under F5; with `thread` it ticks in the frame (its clients share one thread, and the editor's tools expect the order).

## 10. Telling the host from friends

- **Decision.** `Net.IsHost(player)` (`ServerNet`, `GlobalNet`; C++ `IInstanceHost::isHost`): true for the player at the
  computer the local game runs on, false for friends and for everyone on a dedicated server. `Net.IsLocal` keeps its meaning: it
  is about the server.
- **How.** `ServerHost::setHostConnection` is asked once, when a connection opens. `LocalServer` answers by the transport (in
  memory: the host), so neither an account nor anything a client sends can claim it, with or without me.auth. The answer still
  holds while game code hears that the player left.
- **Pause.** Without an answer from `GlobalSystem.OnPauseRequested` only the host's request is granted (pausing and resuming).
  A game that wants the old rule returns `Net.IsLocal` there; no project setting, because the hook already allows any rule.
- **Play mode.** Every test client is in memory, so the host is the first one that starts a local game (all of them do with
  start mode `auto` in a single-player game; the rest stand in for friends). In a `both` game a `Connect` while a local game
  runs joins it and no longer turns `Net.IsLocal` off, so host co-op rules can be tried with two test clients.
- **Considered.** `Net.IsRemotePlayer(player)`: rights are given to the host, so the check would always be negated, and on a
  dedicated server it needs an `IsLocal` check next to it. Making `IsLocal` false while friends are in: the server would change
  its kind in the middle of a game, and the host would lose their own rights.
