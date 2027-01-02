# Single- and multiplayer games

Multi Engine has a client–server architecture: the server is authoritative and runs the game logic, the client shows the world and collects the player's input. A single-player game works the same way. Its client runs the server in its own process (a **local server**) and connects to it through an in-memory network, with no latency and no packet loss. The game's code is the same: `Scripts/Shared`, `Scripts/Server`, `Scripts/Client`, with no `if (singleplayer)` branches in the gameplay.

## How the local server works

| | Multiplayer game | Single-player game |
|---|---|---|
| Where the logic runs | a dedicated server (`<Game>Server`) | a local server inside the client process (the same code) |
| Connection | UDP (ENet) | in-memory network |
| Server tick | Network → Tick rate (20 Hz by default) | Network → Local game (60 Hz by default) |
| Interpolation | Network → Interpolation delay (about 100 ms) | 1.5 ticks (about 25 ms) |
| Snapshot budget | about 1200 bytes per tick to start with, then what each player's connection takes | no limit |
| Prediction of the own character | yes | yes (the same code, negligible cost) |
| Player account | package `me.auth` | without `me.auth`: the fixed account `local` |

The local server is the same `ServerHost` a dedicated server runs: maps, instances, packages, replication, interest management and sleeping cells work the same way, they are just faster in memory. Play mode in the editor (F5) has always done the same: a server and clients in one process.

**When the server ticks** (Project Settings → Network → Local game → **Server loop**):

| Server loop | What happens in a frame | For |
|---|---|---|
| **In the frame** (`frame`, the default) | the server's ticks on the game's thread, then the client (input, game code, commands out) | most games: a fixed order, simple debugging |
| **Own thread** (`thread`) | the server ticks at its rate on a thread of its own, the frame only runs the client | heavy simulations: a slow frame (rendering, loading) does not slow the server, and the server's work does not lengthen the frame |
| **Right after the player's commands** (`afterCommands`) | the client (its commands go out), then the server's ticks, then the client takes the new state, all before drawing; no interpolation | action games: what the player did is on screen in the same frame |

- *In the frame*, a command reaches the server in the next frame and other entities are drawn 1.5 ticks (about 25 ms) behind the server. *Right after the player's commands* removes both: the frame shows the tick that handled this frame's input. Other entities then move in steps of the tick rate (60 Hz by default); raise **Local tick rate** for smoother motion. **Local interpolation** is not used in this mode.
- *In the frame* only some frames carry a tick when the game draws more than 60 a second. Ticks of several milliseconds then make long and short frames take turns, which looks like a lower frame rate than the counter says (F3 twice: *neighbours differ*, *Motion error*). Choose *Own thread* for such a game.
- With *Own thread* the client's and the server's code run at the same time. Server and client systems never share a world, but static fields in `Scripts/Shared` (caches, counters) are then reached from two threads: keep them out of shared code or make them thread-safe. Saving on leaving and opening the game to friends wait for the server's thread by themselves.
- Play mode in the editor ticks *right after the player's commands* like the build when that loop is chosen (a single-player game), and *in the frame* for *Own thread* (its test clients share one thread), so check a game that relies on its own thread in a build. Web builds have no threads and tick *in the frame* too.

## Game type

**Project Settings → Player → Game type**:

| Type | Build | Client start |
|---|---|---|
| **Multiplayer** (`multiplayer`, the default) | dedicated server + client; `Game.Server.dll` never reaches players | connects to the server |
| **Singleplayer** (`singleplayer`) | only the client, with a local server | a local game on the default map |
| **Both** (`both`) | client with a local server + dedicated server | like multiplayer (or the game's menu) |

**Start mode**: `auto` does what the table says, `menu` leaves the client offline and the game's code decides (below).

For a single-player game, Project Settings → Network hides what concerns the network between players (port, player limit, handshake), and play mode starts with one client, no simulated lag and the local game's settings, just like the built game. Clients and the simulated network are then under **Advanced** in the Play settings window.

## Session: the game's code decides where to play

[Session](api:Session) is a client API:

```csharp
public sealed class MainMenuSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Session.Mode != SessionMode.None) return;               // already in a game
        if (Input.WasPressed(Key.N)) Session.StartLocal(new LocalGame { Map = "Village", Save = "slot1" });
        if (Input.WasPressed(Key.C) && SaveGames.Latest is { } slot) Session.StartLocal(new LocalGame { Save = slot });
        if (Input.WasPressed(Key.J) && Session.CanConnect) Session.Connect("play.example.com");
    }

    [Handler]
    void OnSession(in SessionChanged e) => Log.Info($"now {e.Mode}, before {e.Previous}");
}
```

- `Session.Mode`: `None` (the client is offline, e.g. a menu), `Local` (a local game), `Remote` (a server on the network). `Session.IsLocal`, `CanStartLocal`, `CanConnect`.
- `StartLocal(new LocalGame { Map, Save })`: starts the local server. `Map` is the start map (empty: the default one), `Save` is this game's slot (below).
- `Connect("host:port")`: connects to a server (multiplayer or both).
- `Leave()`: ends the game. A local game first saves itself into its slot, then the server stops. The client starts again offline: its systems start again (`OnStart`) and `Mode` is `None`, so the game's code shows its menu.
- `Quit()`: closes the game client (the menu's Quit) after this frame. The editor's play mode keeps running and only notes it in the console.
- For a debug overlay: `Net.RoundTripMs` (the round trip to the server, measured on the own character's commands), `Simulation.AwakeCells` and `Simulation.TickMs` (server: the map instance), `GraphicsSettings.LastFrame` (GPU time, draw calls, triangles of the last frame).
- Requests are carried out between frames, never while game code runs. Going from the menu into a game keeps the client and its systems, and [SessionChanged](api:SessionChanged) tells them about the change.

On the server, [Net.IsLocal](api:ServerNet.IsLocal) says the server runs inside the client (a local game). It says nothing about who asks: with friends in the game it is `true` for their messages too. [Net.IsHost](api:ServerNet.IsHost)`(player)` is `true` only for the player at that computer, e.g. to allow cheats or saving only to them.

**In the editor's play mode** the session stands in for the built game: with start mode `auto` the test clients are in the game at once (`Local` for a single-player game, `Remote` otherwise), with `menu` they stay offline. `Connect` joins the test client to the play server (the address is ignored), `Leave` starts that client again offline while the play server keeps running (Stop ends play mode). `Net.IsLocal` of the play server: `true` for a single-player game, `false` for a multiplayer one (the play server stands in for the dedicated server), for both it follows the last request of a test client (`Connect` while another test client plays a local game joins that game, so it stays `true`). `Net.IsHost` is `true` for the first test client that starts a local game; the others stand in for friends, so two test clients are enough to try who may do what.

## Co-op with a host

A player can open their local game to friends: the local server then gets a second transport (ENet, UDP) next to the in-memory network. Friends join with `Session.Connect("address:port")` like any server, and the game's code does not change.

```csharp
// the host's client, in a local game
if (Input.WasPressed(Key.O) && Session.IsLocal)
    if (Session.IsOpenToNetwork) Session.CloseToNetwork(); else Session.OpenToNetwork();
```

- [Session.OpenToNetwork](api:Session.OpenToNetwork)`(port)`: only in a local game (`Session.IsLocal`) of a game of type `both`, or `singleplayer` with **Project Settings → Player → Host co-op** on (friends need `Session.Connect`, which such a game then has too). [Session.CanOpenToNetwork](api:Session.CanOpenToNetwork) says whether the game allows it (for a menu button). Port `0` is the port of Project Settings → Network. Returns `false` (with a warning in the log) when the port is taken.
- **A single-player game with co-op** stays a single-player build (only the client) and starts like one; the player opens their game to friends from the game's menu, and the friends' copies of the same game join it with `Session.Connect`.
- `Session.CloseToNetwork()` disconnects the friends; the host's game goes on. The host leaving the game (`Leave`, quitting) disconnects them too.
- Without package me.auth the host has the account `local` and friends are guests with **stable accounts**: a game that allows host co-op keeps a random guest id for the player (`guest-id.txt` next to their Prefs; `--user-data` gives a second copy on one PC its own) and sends it when joining a friend's game. The friend's account is `guest:<hash of the id>`, the same every time, so a server keyed by [Account.AccountId](api:Account.AccountId) knows them again after a reconnect, and a saved game the host loads later gives them their character back ([OnPlayerArrived](api:ServerSystem.OnPlayerArrived)). A second connection with the same id while the first is in the game is refused. Nothing proves an id belongs to that friend, as with the `guest` provider of me.auth. A client too old to send an id gets `guest-<n>`, new for every connection. With me.auth authentication decides as usual.
- **How many friends:** Network → Local game → **Max friends**, 32 by default. Set any number, or 0 for no limit; the engine does not stop a game with cheap logic from hosting a hundred. The local tick rate is free as well. What a game really carries depends on what it does and on the host's computer and upload.
- Players in memory have no snapshot limit; friends get the `snapshotBudgetBytes` limit of the Network section, which adapts to each friend's connection. The server keeps its local tick rate (60 Hz by default), and the friends' clients interpolate as over the network.
- **Host or friend.** `Net.IsLocal` stays `true` while friends are in the game. What only the host may do (cheats, saving, kicking) asks [Net.IsHost](api:ServerNet.IsHost)`(player)`, which is `false` for friends and for everyone on a dedicated server:

  ```csharp
  [Handler]
  void OnCheat(Player from, GiveGoldRequest msg)
  {
      if (!Net.IsHost(from)) return;
      World.Get<Wallet>(Net.CharacterOf(from)).Gold += msg.Amount;
  }
  ```

- **Pause** listens only to the host by default. To let friends pause too, or to decide any other way, answer in a global system: `public override bool? OnPauseRequested(Player player, bool pause) => Net.IsLocal;` (see [Pause and time scale](#pause-and-time-scale)).
- The port must be reachable by friends. On a LAN it is; for friends on the internet the game asks the host's router to forward the port (NAT-PMP, then UPnP; Project Settings → Network → Local game → **Forward the port on the router**, on by default). [Session.PublicAddress](api:Session.PublicAddress) then holds the address to give them (`198.51.100.4:7777`), and the log says it too, or why it failed. Routers with both turned off and carrier-grade NAT (some mobile and fiber providers) need a join code (below), port forwarding by hand or a VPN.
- Friends' connections are encrypted, with a new host key every time (see [UDP transport](package:me.net.enet)). Friends who join with a code check the host's key, which they get from the rendezvous service.
- In the editor's play mode `OpenToNetwork` returns `false`: test clients join the play server anyway.
- **Join buttons on Steam and Discord.** With package [me.steam](package:me.steam) or [me.discord](package:me.discord) friends join from the platform, without typing an address, and on Steam without open ports: the game is then also open over Steam's network ([Session.PlatformAddress](api:Session.PlatformAddress), beside UDP). What friends see, and how a game asks before it leaves, is on the page of [me.social](package:me.social).

### Joining with a code (over the internet)

With a **rendezvous service** (Project Settings → Network → Local game → Rendezvous service: `host[:port]` of the program `MultiEngineRendezvous`, which you run on a server with a public address), a game opened to the network gets a short code, and friends join with it, without any port forwarding:

```csharp
// the host: show the code once the service has answered (a second or two after OpenToNetwork)
if (Session.IsOpenToNetwork && Session.JoinCode is string code) inviteLabel.Text = $"Code: {code}";

// a friend: type it in
Session.ConnectWithCode(codeField.Text);   // the same as Session.Connect("code:K7QM2X")
```

- The service tells the host and the friend each other's public address, and both send packets to each other at once, which opens a path through both routers (UDP hole punching). That works for most home routers. When both players have IPv6, they meet over it, whatever their routers do with IPv4.
- When it does not (symmetric NAT, carrier-grade NAT on both sides, one player with only IPv4 and the other with only IPv6), the friend plays through the service's **relay** (Relay when there is no direct path, on by default): the service forwards the game's packets. They stay encrypted end to end; the relay costs the service's bandwidth (at most 512 KiB/s per friend by default).
- The service keeps nothing on disk and needs no game files, so one can serve all of a studio's games. Running it, its options and its limits, and a connection test for two players without a game: [UDP transport](package:me.net.enet).

## Several people on one screen

Two friends on one couch can play together, alone or with others online, each on their own account. [LocalPlayers](api:LocalPlayers) puts another person on this screen: they get a **client of their own** (a connection to the server, an account, a world and a copy of the game's client systems) and a part of the screen. The game's code stays what it is for one player: in each copy `Input`, `Net.Self`, the camera, the UI and `Prefs` are that player's.

```csharp
// Scripts/Client/JoinSystem.cs: "press Start to join"
public sealed class JoinSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (!LocalPlayers.Me.IsFirst)
        {
            if (Input.IsDown(GamepadButton.Back)) LocalPlayers.Me.Remove();   // the others may leave on their own
            return;
        }
        for (int slot = 0; slot < Input.MaxPlayers; slot++)
        {
            bool taken = LocalPlayers.All.Any(p => !p.IsFirst && p.Gamepad == slot);
            if (!taken && Input.Gamepad(slot).WasPressed(GamepadButton.Start)) LocalPlayers.Add(slot);
        }
    }
}
```

- **Who goes where.** The first player (`Number` 0) has a client from the start: their copy of the code runs the menu. The others may join in the menu or in the middle of a game. They get their clients when a game starts (`Session.StartLocal`, `Session.Connect`) and lose them when it ends. `Session.Leave()` in the first player's code ends the game for the whole screen; in another player's code it takes only that player out. A player whose connection is lost is tried again without the others.
- **Devices.** `LocalPlayers.Add()` picks a free gamepad; `Add(slot)` names one, and `Add(LocalPlayer.NoGamepad, keyboardAndMouse: true)` puts two people at one keyboard (one on WASD, one on the arrows). `Gamepad` and `KeyboardAndMouse` can change at any time. The first player has every gamepad nobody else took, the keyboard, the mouse and the touch screen. Each player's code reads their gamepad as the only one, and the pointer and `Input.ViewSize` are those of their part of the screen.
- **The screen.** `LocalPlayers.Layout` divides it: `SideBySide` (the default) or `Stacked`, a grid with more than two. A player's `View` places them by hand, `ResetView()` gives them back to the layout, and `ScreenPart.None` draws nothing of them, for games where one camera shows everybody.
- **Accounts.** With package me.auth every player signs in on their own; when that needs a login screen, it shows in their part of the screen. The game remembers each player number's sign-in, so "player 2" is signed in again the next time; `Auth.LogoutAsync` lets another person sign in there. Steam has one signed-in user, so only the first player can use it. Without me.auth the players of a local game are `local`, `local:2`, `local:3`, ..., the same every time, so a saved game knows them again; in a friend's game each has a guest account of their own.
- **On the server** every one of them is a player like any other. A local game's `Net.IsHost` is `true` for everybody on the host's screen.
- **Prefs** are each player's own (`prefs-player2.json`, ...). What a player never set reads as the first player's value, so the volume and the key bindings do not start over.
- **Sound** is heard from every player's listener. What happens in one place in the worlds of several of them plays once, from the listener that hears it best.
- **How many.** There is no limit in the engine: a gamepad each for up to 16, more on keyboards. Each player's world is received, simulated and drawn on its own, so two players cost about what two game clients do, without loading the assets twice. A server that limits connections per address (Project Settings → Network → Security, 16 by default) counts each of them, and **Max friends** of a host counts each friend on a shared screen.
- **In the editor's play mode** the people who join a test client's screen show in its Game view, and the Hierarchy and the Clients list show each of them as one more client.

`Input.Player(i)` with several cameras ([Split screen](input-and-cameras.md#split-screen-and-picture-in-picture)) is the lighter alternative: one client, one connection, one account and one world for everybody at the screen, and the game's code tells the players apart.

## Pause and time scale

```csharp
// client: pause from the menu
if (Input.WasPressed(Key.P)) Session.RequestPause(!Net.ServerPaused);

// server: slow motion
Simulation.TimeScale = 0.25f;
```

- [Simulation.Paused](api:Simulation.Paused): the server does not tick. Server and global systems, physics and animations stand still, and `Net.Tick` does not change. Message handlers keep working and what they send reaches the clients. Code after `await` goes on too, so saving works while paused.
- Clients keep drawing and running their code (a pause menu). Their interpolation and the prediction of the own character stop together with the server: [ClientNet.ServerPaused](api:ClientNet.ServerPaused).
- `Session.RequestPause(bool)`: [GlobalSystem.OnPauseRequested](api:GlobalSystem.OnPauseRequested) decides (return `true`, `false`, or `null` for the default). By default the server agrees for the host of a local game and refuses friends in it and players of a dedicated server, because the others keep playing. The same goes for resuming.
- [Simulation.TimeScale](api:Simulation.TimeScale): scales the `dt` of server systems, package systems (animation) and physics. The tick rate does not change, so clients interpolate as usual. Players' characters keep their speed because their movement is predicted on the client.

## Saved games in slots

[SaveGames](api:SaveGames) saves the whole state of the server into one file per slot: every map instance (entities with their ids and components), the global world, which entity is whose character and who owns what, and the simulated time.

```csharp
// server: a message from the pause menu
[Handler]
async void OnSave(Player from, SaveRequest msg)
{
    if (!Net.IsHost(from)) return;                  // not a friend in the game, not on a shared server
    bool ok = await SaveGames.SaveAsync((string)msg.Slot, new SaveOptions { Title = CurrentWorld.Instance.Map });
    Net.Send(from, new SaveResult(ok));
}

// server: do not spawn again what the save has
public override void OnStart()
{
    if (!SaveGames.Loaded) SpawnStartingEnemies();
}

// client: the load menu
foreach (var save in SaveGames.List()) Log.Info($"{save.Slot}: {save.Title}, {save.Date:g}, {save.Map}");
```

- **The slot of a local game.** `LocalGame.Save` is this game's slot: if it holds a save, the game continues it; if not, a new game starts and is saved there on leaving (`Leave`, another game, closing the window). A new game in a used slot: `SaveGames.Delete(slot)` first.
- **A player after loading** gets their entity back. The server calls [OnPlayerArrived](api:ServerSystem.OnPlayerArrived) with it instead of `OnPlayerConnected`. Players are recognized by their account (in a local game without `me.auth` it is always `local`).
- **What not to save**: the [Transient](api:TransientAttribute) attribute on a component or a field (momentary state, caches). After loading the component is missing and the field has its default value. Scenes and prefabs save everything: they are editor data, not game state.
- **`LoadAsync(slot)`** during a game (e.g. from a `GlobalSystem`) replaces the game with the saved one: instances close (their code after `await` does not run any more), the saved ones start and players return to their places.
- **Files**: `Saves/<slot>.mesave` next to the player's Prefs (their user folder, e.g. `%APPDATA%\Company\Game\Saves`), in `Saved/Saves` of a portable game and of a dedicated server, in `Saved/SaveGames` of the project in the editor ([SaveGames.Folder](api:SaveGames.Folder)). Writing is atomic and the previous version stays as `.bak`: a damaged file loads the copy. When neither can be loaded (e.g. a save of a newer version of the game), a new game starts and the old file is kept as `<slot>.mesave.unreadable`.
- **Another version of the game**: the header has a hash of the component schema. When it differs, components and fields are matched by name (as in scenes), unknown ones are skipped, missing ones get their defaults, and the log shows warnings ([SaveGameInfo.SameVersion](api:SaveGameInfo)).

## SaveGames or the database

| You need | Use |
|---|---|
| to save and load one playthrough when the player wants (slots, "Continue") | **SaveGames** |
| data that lives on the server across playthroughs and players: accounts, progress in an online game, rankings, MMO inventories | **the database** ([Saving data](data.md), package [Database](package:me.database)) |
| the player's settings: volume, keys | **Prefs** |

A single-player game can use both: slots for the state of the world, an SQLite database in the user folder for statistics or achievements.

## Build

**File → Build Settings** shows what is built:

- **singleplayer**: only the client folder `Builds/<Platform>/<Game>/` with `Game.Server.dll`, the server parts of the packages (and database drivers when `me.database` is enabled). There is no server folder, and **Build And Run** starts only the client.
- **both**: the same client + `<Game>Server` as before.
- **multiplayer**: unchanged, `Game.Server.dll` does not go into the client.

For singleplayer and both the build window warns that the server's code goes to the players. Anyone can read it, so secrets (API keys, passwords) do not belong in the code but in the dedicated server's configuration.

## What not to change in the game's code

- **The `Scripts/Shared | Server | Client` split stays**, also in a single-player game. The game can get co-op later without a rewrite, and the engine's rules (the analyzer, AGENTS.md) are the same.
- **Logic on the server, presentation on the client, state in components.** What breaks a game only on the network is worth avoiding from the start: state the logic needs kept in a client system, assuming the client sees every entity (it sees only those in range), decisions (a hit, picking up an item) made on the client.
- **Checking messages from the client stays.** It costs nothing and the game is ready for co-op.
- **`[Sync]` and `OwnerOnly` still decide** what the client sees. In a single-player game this is not about security but about the code working the same way in both modes.

Step by step: [6. A single-player game](singleplayer.md). A sample to import: package [Netcode](package:me.netcode) → **Main Menu**.
