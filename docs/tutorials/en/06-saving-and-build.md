# 5. Saving and building

Components live as long as the world: when the server stops, they are gone. Here you save in a database how many coins have been collected on the server since the beginning, then build the game and run it without the editor.

## A database without SQL

The **Database** package (`me.database`, on in new projects) gives the server the `Db` class. By default it is SQLite: one file in the project, nothing to install. In production the same code works with PostgreSQL or MySQL (Project Settings → Database).

In `Scripts/Server`, create a **C# Component** `CoinRecord`:

```csharp
using MultiEngine;

namespace FirstGame;

/// <summary>How many coins were collected on this server since the beginning (server only).</summary>
[Component]
public partial struct CoinRecord : IComponent
{
    public int Total;
    public bool Loaded;   // read from the database already
}
```

And extend `CoinStatsSystem` from the previous part:

```csharp
using MultiEngine;

namespace FirstGame;

public sealed class CoinStatsSystem : ServerSystem
{
    public override async void OnStart()
    {
        if (World.Query<CoinRecord>().Length > 0) return;   // already there (e.g. after a code reload)
        var holder = World.Create();
        World.Add(holder, new CoinRecord());

        int saved = await Db.GetAsync("coins.total", 0);   // code after await is back on the server's thread
        OnLoaded(holder, saved);
    }

    void OnLoaded(EntityId holder, int saved)
    {
        ref var record = ref World.Get<CoinRecord>(holder);
        record.Total += saved;   // += : coins collected while loading are not lost
        record.Loaded = true;
        Db.Set("coins.total", record.Total);
    }

    [Handler]
    void OnCoinCollected(in CoinCollected e)
    {
        var owner = World.OwnerOf(e.Character);
        Log.Info($"{owner} picked up a coin, total: {World.Get<Score>(e.Character).Coins}");

        foreach (var holder in World.Query<CoinRecord>())
        {
            ref var record = ref World.Get<CoinRecord>(holder);
            record.Total += e.Value;
            if (record.Loaded) Db.Set("coins.total", record.Total);
            Log.Info($"Coins collected on this server so far: {record.Total}");
        }
    }
}
```

Why it is written this way:

- **State in a component.** The counter lives in a component on an entity, not in a system field, so it survives a code reload. A component without `[Sync]` never leaves the server.
- **`await` in a system.** `Db.GetAsync` reads the database in the background, and the code after `await` runs at the start of the next tick, on the server's thread, so it can use `World` as usual. If the game stops in the meantime, the rest of the method does not run.
- **`Db.Set` does not block.** The write is queued and done in the background, in batches. A server tick never waits for the database.
- **`ref` and `async`.** C# does not allow a `ref` (e.g. from `World.Get`) in an `async` method, so what happens after loading is in a separate, ordinary method, `OnLoaded`.

Play, collect a few coins, stop and play again: the counter goes on. **Window → Database** (Ctrl+9) shows the tables and values, `coins.total` included, and lets you edit them. Play mode's database file is `Saved/Database/editor.db` in the project. Deleting the `Saved` folder starts from scratch.

### Player data

Data of one player (character, inventory) goes into records: plain C# classes with a key, no tables or queries to write.

```csharp
[Persistent("players")]
public sealed class PlayerSave
{
    [Key] public string Account = "";
    public int Coins;
}

var save = await Db.LoadOrCreateAsync<PlayerSave>(accountId);
save.Coins += 1;
Db.Save(save);
```

The key should be the player's account, which the **Accounts and Sign-in** package provides (`me.auth`: Steam, your own accounts, OpenID). Details: [Saving data](data.md) and the [Database](package:me.database) package page.

On the client, `Prefs` takes the place of a database: the player's local settings (volume, keys, last server), e.g. `Prefs.Set("volume", 0.5f)` in any client system.

## Building the game

1. **File → Build Settings** (Ctrl+Shift+B): platform **Windows**. The game's name and [icon](editor.md#the-games-icon) are in Project Settings → Player.
2. **Build And Run** (Ctrl+B or F7). The editor compiles the scripts, assembles two folders and starts the server and as many clients as Play Settings says, each in its own window, over real UDP.

```
Builds/Windows/FirstGameServer/   dedicated server: no window, with the Scripts/Server code
Builds/Windows/FirstGame/         the client for players: no server code
```

`Scripts/Server` code goes only into the server's folder, so a player who gets the client folder has neither the game logic nor access to the database. To start them by hand:

```
FirstGameServer.exe --port 7777
FirstGame.exe --connect 127.0.0.1:7777
```

Without the command line, two small files say the same, so players and server admins can change them in a text editor: `server.json` next to the server (`{"port": 7777, "bind": "0.0.0.0"}`: the port, and which network interface; `0.0.0.0` is all of them, IPv4 and IPv6) and `client.json` next to the client (`{"server": "127.0.0.1:7777"}`: the server it joins). The build writes them with the port of Project Settings → Network and keeps them as they are when you build again. The command line wins over them.

The built server has its own database (`Saved/game.db` next to the server), so its coin counter starts from zero. A Linux server is built from the same window (through WSL), or runs this very folder in Docker: [A game server in Docker](server-in-docker.md).

## Next

You have a small, complete multiplayer game. From here you can:

- make it a single-player game with a menu, pause and save slots: [6. A single-player game](singleplayer.md),
- show the score on screen: the [UI](package:me.ui) package (a HUD bound to `Score.Coins`, no code),
- give the character a model and animations: [Animation](package:me.animation) and model import from Mixamo,
- add pick-up sounds: [Audio](package:me.audio),
- build a real level: [Terrain](package:me.terrain), [Modeler](package:me.modeler) (graybox right in the editor),
- move players between maps and instances: [C# scripting → Maps and instances](scripting.md#maps-and-instances),
- read the [manual](scripting.md) in order: every topic of these tutorials in more detail.
