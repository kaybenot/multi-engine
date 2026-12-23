# 6. A single-player game

The coin game from the previous parts is a networked game: a dedicated server and clients. Here you turn it into a single-player game with a menu, pausing and saving into slots, and at the end you see how to go back to a multiplayer game. You do not rewrite the game's code: the client starts the server in its own process (a **local server**), and `Scripts/Server` and `Scripts/Client` keep working the same way.

## Game type

**Project Settings → Player**:

1. **Game type**: *Singleplayer (local server)*.
2. **Start mode**: *Menu (the game's code decides)*. With *Auto* the game would start on the default map at once. You build the menu in a moment.

A few things change right away:

- play mode (F5) starts with one client, no simulated lag and the local game's settings: 60 ticks per second, an interpolation of 1.5 ticks (Project Settings → Network → Local game). Clients and the simulated network are in the collapsed **Advanced** section of the Play settings window;
- Project Settings → Network hides the port, the player limit and the handshake: there is no network between players;
- the build is only the client folder, with the server's code inside (the build window warns about it).

## The main menu

The client starts offline, and the game's code decides where to play through [Session](api:Session). In `Scripts/Client` create a **C# Client System** `MainMenu`:

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class MainMenu : ClientSystem
{
    const string Slot = "game";   // one save slot: "Continue" and "New game"

    public override void OnStart()
    {
        // A new client: at the start and after leaving a game it is offline (the menu).
        if (Session.Mode == SessionMode.None) ShowMenu();
    }

    public override void OnTick(float dt)
    {
        if (!Input.HasFocus) return;
        if (Session.Mode == SessionMode.None)
        {
            if (Input.WasPressed(Key.N))
            {
                SaveGames.Delete(Slot);                              // a new game replaces the old one in the slot
                Session.StartLocal(new LocalGame { Save = Slot });
            }
            else if (Input.WasPressed(Key.C) && SaveGames.Exists(Slot))
            {
                Session.StartLocal(new LocalGame { Save = Slot });   // continue the saved one
            }
            else if (Input.WasPressed(Key.J) && Session.CanConnect)
            {
                Session.Connect("127.0.0.1");                        // multiplayer / both only
            }
            return;
        }
        if (Input.WasPressed(Key.P)) Session.RequestPause(!Net.ServerPaused);
        else if (Input.WasPressed(Key.K) && Session.IsLocal) Net.Send(new SaveRequest(Slot));
        else if (Input.WasPressed(Key.Q)) Session.Leave();          // save into the slot, back to the menu
    }

    [Handler]
    void OnSession(in SessionChanged e)
    {
        if (e.Mode == SessionMode.Local) Log.Info("Local game. P: pause, K: save, Q: save and back to the menu");
    }

    [Handler]
    void OnSaved(SaveResult result) => Log.Info(result.Ok ? "Saved" : "Could not save");

    void ShowMenu()
    {
        Log.Info("Menu: N new game" + (SaveGames.Exists(Slot) ? ", C continue" : "") + (Session.CanConnect ? ", J join" : ""));
    }
}
```

What happens here:

- **`Session.StartLocal`** starts the local server with the default map. `Save` is this game's slot: if it holds a save, the game continues it; if not, a new game starts and is saved there. The request is carried out between frames, and `SessionChanged` tells the client's systems that the game has started. The same client (and this system) plays on.
- **`Session.Leave`** first saves the local game into its slot, then stops the server. The client starts again offline: the client's systems start again and `OnStart` shows the menu once more.
- **Keys instead of buttons**: to keep the code short. A real menu with buttons is made with package [UI](package:me.ui), calling the same methods. Do not use F5 (it stops play mode) or Esc (it gives the mouse back to the editor).

The menu is in the Console. Press **F5**, click into the **Game** window and press **N**: the character stands at the start point, and the coins work as before.

## Pause

`Session.RequestPause(true)` asks the server to pause. In a local game the server agrees: server systems, physics and animations stand still, and [Net.ServerPaused](api:ClientNet.ServerPaused) is `true`. The client keeps drawing and running its code, so a pause menu works, while the interpolation and the player's character stop together with the server. Press **P** during the game, and again to resume.

On a dedicated server, or as a friend in someone's local game, a player cannot stop the world for the others: the request is refused by default unless the game's code allows it ([GlobalSystem.OnPauseRequested](api:GlobalSystem.OnPauseRequested)).

## Saving the game

The game's state is on the server, so the server saves it. The client asks with a message. In `Scripts/Shared` create a **C# Message** `SaveMessages`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>Client → server: "save the game into a slot".</summary>
[ServerRpc] public partial record SaveRequest(FixedString64 Slot);

/// <summary>Server → client: whether it worked.</summary>
[ClientRpc] public partial record SaveResult(bool Ok);
```

And a **C# Server System** `SaveSystem`:

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class SaveSystem : ServerSystem
{
    [Handler]
    async void OnSave(Player from, SaveRequest msg)
    {
        // Only the host of a local game: a friend in it or a player of a shared server does not save everybody's world.
        bool ok = Net.IsHost(from) && await SaveGames.SaveAsync((string)msg.Slot, new SaveOptions { Title = "Coins" });
        Net.Send(from, new SaveResult(ok));
    }
}
```

[SaveGames.SaveAsync](api:SaveGames.SaveAsync) saves the whole server: every entity of the map with its id and components (including the player's `Score` and the `CoinRecord` of the previous part), the world of global systems, which entity is whose character, and the game time. The file goes into the user folder next to Prefs (in the editor: `Saved/SaveGames` in the project), and the previous version stays as `.bak`.

Try it: collect two coins, press **K**, then **Q** (leaving saves too), and **C** in the menu. The collected coins do not come back, the score on the character is the same, and the player controls the same character. After loading, the server does not call `OnPlayerConnected` but `OnPlayerArrived` with the saved character, which is why the `PlayerSpawnSystem` of part 3 does not create a second one.

Two things worth remembering when saving:

```csharp
// momentary state (a target, a path, a cache) stays out of saves: after loading it has its default value
[Transient] public EntityId Target;

// a map loaded from a save already has its entities: do not create them a second time
public override void OnStart()
{
    if (!SaveGames.Loaded) SpawnBonusCoins();
}
```

The list of saves for a load menu: `SaveGames.List()` (newest first, with the date, map and title); the newest slot: `SaveGames.Latest`.

## Single-player and multiplayer

The rule: **write a single-player game the same way as a multiplayer game for one player.** Logic on the server, presentation on the client, data in components. The differences are in a few places:

| Topic | Multiplayer game | Single-player game |
|---|---|---|
| Where the logic runs | a dedicated server | a local server in the game's process (the same code) |
| Start | `Session.Connect` or connecting automatically | `Session.StartLocal` or starting automatically |
| Checking messages from the client | required (cheating) | keep it: it costs nothing and the game is ready for co-op |
| `[Sync]`, `OwnerOnly` | save bandwidth and protect data | still decide what the client sees |
| Saving | the database (accounts, progress on the server) | `SaveGames` slots; a database only when needed |
| Pause | usually none, the world goes on | `Session.RequestPause` from a menu |
| Accounts | package `me.auth` | not needed (the player `local`) |
| Tick and latency | 20–30 Hz, interpolation about 100 ms | 60 Hz, about 25 ms |
| Build | server + client | only the client |

Typical mistakes that break a game only in networked mode (worth avoiding in a single-player game too):

- state the logic needs kept in a client system instead of in a component on the server;
- the client assumes it sees every entity (on the network it sees only those in range);
- decisions (a hit, picking up an item) made on the client instead of on the server.

## Back to a multiplayer game

Set **Game type** to *Multiplayer* or *Both*. The code stays the same:

- **Multiplayer**: the build is again a dedicated server and a client without the server's code. With start mode *Auto* the client connects to the server by itself; with *Menu* the **J** key in `MainMenu` calls `Session.Connect`. Nobody is the host there (`Net.IsHost` is `false` for everyone), so `SaveSystem` refuses to save and there is no pause. Lasting data stays in the database of part 5.
- **Both**: the client has both a local server and the connection. In the menu **N**, **C** and **J** work: a local game with saving, or a server on the network.

Play mode in the editor stands in for the built game: for a multiplayer game the play server stands in for the dedicated server (`Net.IsLocal` is `false`), for a single-player game it is the local server.

## Next

- [Single- and multiplayer games](single-and-multiplayer.md): everything about the local server, the session, pausing, saving and the build.
- Package [Netcode](package:me.netcode) has a **Main Menu** sample to import.
- A menu with buttons: package [UI](package:me.ui) and its **Main Menu and HUD** sample.
- Next part: [7. A first NPC walking on a navigation mesh](first-npc.md).
