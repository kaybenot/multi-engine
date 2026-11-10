# Saving data

Components live as long as their world: when the server (or play mode) stops, they are gone. Whatever has to last, the game saves itself, in one of two ways:

| You need | Use | Runs on |
|---|---|---|
| game data that must survive a server restart: accounts, characters, inventories, guilds, world state | **the database**: [Db](api:ServerSystem.Db) | the server |
| local settings: volume, key bindings, the last server, "tutorial seen" | **Prefs**: [Prefs](api:GameSystem.Prefs) | a client (and the server) |

Players can edit files on their own computer, so keep everything that matters to gameplay in the server's database and only settings in Prefs.

## The database

You use the database without writing SQL. A record is a plain C# class with a key; the engine creates tables and columns and writes the queries. The `me.database` module (Package Manager) is on by default, and a server that never uses `Db` pays nothing for it.

### Records

```csharp
// Scripts/Server/PlayerSave.cs
[Persistent("players")]            // table name (without the attribute: the class name)
public sealed class PlayerSave
{
    [Key] public string Account = "";   // the key: string, Guid, int or long (without [Key]: a member named Id)
    [Indexed] public string Name = "";  // fast to search by
    public int Level = 1;
    public Vector3 Position;
    public List<string> Items = new();
    public Stats Stats = new();         // nested classes, lists, dictionaries, enums: anything JSON can hold
}
```

A record is stored as JSON. That is why adding or removing a field **needs no migration**: old records get new fields with the class's default values, and fields that are gone are ignored. Enums are saved by name, so reordering an enum breaks nothing. A field marked [JsonIgnore] is not saved.

### Save, load, delete

```csharp
Db.Save(save);                                          // insert, or replace the record with that key
var save = await Db.LoadAsync<PlayerSave>("kay");       // null if there is none
var save = await Db.LoadOrCreateAsync<PlayerSave>("kay"); // or a new one with that key (Save it later)
bool exists = await Db.ExistsAsync<PlayerSave>("kay");
Db.Delete(save);                                        // or Db.Delete<PlayerSave>("kay")
```

[Save](api:Database.Save) never blocks a tick: it copies the record (changing the object afterwards does not change what gets saved) and returns at once. A background thread writes the collected changes in batches, one transaction each, every *flush interval* (Project Settings → Database, 0.5 s by default). Several saves of one record in that time are one write. A load right after a save already sees it, even before it is written. When the server stops, everything is written.

Loads return a `Task`, so you `await` them. The code after `await` comes back to the server's thread at the start of the next tick and can use `World` and `Net` as usual. If the world stops meanwhile (end of play mode, hot reload), the rest does not run.

### Finding records

```csharp
var top = await Db.Query<PlayerSave>()
    .Where(p => p.Level >= 10 && p.Name.StartsWith("A"))
    .OrderByDescending(p => p.Level)
    .Take(10)
    .ToListAsync();

int strong = await Db.Query<PlayerSave>().Where(p => p.Stats.Strength > 20).CountAsync();
await Db.Query<PlayerSave>().Where(p => p.Level == 1).DeleteAsync();
```

You write conditions in C# and the engine turns them into SQL. Supported: comparisons (`== != < <= > >=`), `&& || !`, `bool` members, `== null`, `StartsWith / EndsWith / Contains / ToLower / ToUpper` on strings, `string.IsNullOrEmpty`, `list.Contains(p.Member)` and nested members (`p.Stats.Strength`). What cannot be translated (e.g. `p.Items.Count`) throws an exception that says so; load the records and filter them in C# then. There is also `FirstOrDefaultAsync`, `AnyAsync` ([Query](api:Database.Query)) and `Skip` / `Take` for paging. A query sees every earlier save: it waits for them to be written first.

Every member can be searched, but [Indexed](api:IndexedAttribute) members have their own column with an index, which is much faster on big tables. Adding `[Indexed]` to an existing member fills the column from the saved records by itself. `[Indexed(Unique = true)]` makes sure no two records share a value (e.g. character names). A save that breaks this is refused, reported in the console and kept in `Saved/Database/rejected.jsonl`; the other saves go through.

### Single values

For state that is not a record (the world's day, the date of the last reset, the message of the day):

```csharp
Db.Set("world.day", day);
int day = await Db.GetAsync("world.day", 1);   // 1 when nothing is stored
Db.Remove("motd");
```

### Example: loading and saving a player

The player's live state is in components; the record in the database is a copy of it, refreshed when they leave and every now and then:

```csharp
// Scripts/Shared
[Component] public partial struct Account : IComponent { public FixedString64 Name; }   // no [Sync]: server only
[ServerRpc] public partial record Login(FixedString64 Account);

// Scripts/Server
public sealed class PersistenceSystem : ServerSystem
{
    [Handler]
    async void OnLogin(Player player, Login msg)
    {
        string account = msg.Account;
        var save = await Db.LoadOrCreateAsync<PlayerSave>(account);
        var hero = Net.ViewerOf(player);
        if (!World.IsAlive(hero)) return;              // the player left meanwhile
        World.Add(hero, new Account { Name = account });
        World.Get<Transform>(hero).Position = save.Position;
    }

    public override void OnPlayerDisconnected(Player player) => Save(Net.ViewerOf(player));

    public override void OnTick(float dt)
    {
        if (Net.Tick % (60 * 20) != 0) return;         // every minute at 20 Hz: a crash loses at most a minute
        foreach (var hero in World.Query<Account>()) Save(hero);
    }

    void Save(EntityId hero)
    {
        if (!World.TryGet<Account>(hero, out var account)) return;
        Db.Save(new PlayerSave { Account = account.Name, Position = World.Get<Transform>(hero).Position });
    }
}
```

The engine has no logins or accounts yet (they are planned together with authenticated connections). Until then the account key comes from the client, as in the example.

### Where the data is

Project Settings → **Database** has two profiles: **play mode (editor)** and **game build (dedicated server)**. Each has the kind of database, a connection string and a **Test** button.

| Database | When | Connection string |
|---|---|---|
| **SQLite** (default) | development, small servers: the whole database is one file, nothing to install | `Data Source=Saved/Database/editor.db` |
| **PostgreSQL** | a live game, several servers, backups, replication | `Host=db.example.com;Database=game;Username=game;Password=${GAME_DB_PASSWORD}` |
| **MySQL / MariaDB** | as above, when the hosting offers MySQL | `Server=db.example.com;Database=game;User ID=game;Password=${GAME_DB_PASSWORD}` |

Relative SQLite paths start at the project (play mode) or at the server's folder (builds). Play mode writes to `Saved/` in the project: the editor adds that folder to `.gitignore`, and deleting it starts from scratch.

Passwords do not belong in the project (or in git). Write `${NAME}` and the server puts in the environment variable `NAME`. The server's command line (`--db "..."`, `--db-provider postgres`) and the variables `ME_DB_CONNECTION` / `ME_DB_PROVIDER` replace the build profile, e.g. on a production server:

```
MyGameServer.exe --db-provider postgres --db "Host=10.0.0.5;Database=game;Username=game;Password=${GAME_DB_PASSWORD}"
```

For development SQLite is all you need, with nothing to set up. A live game is better off with a separate database server: PostgreSQL on the same machine as the game server (e.g. in Docker) or a hosted database (Neon, Supabase, AWS RDS and the like). The game code stays the same. Players never connect to the database; only the game server talks to it.

### Looking inside: Window → Database (Ctrl+9)

- the tables with their row counts; tables of records show their C# class and indexed members in a tooltip,
- rows page by page, with a SQL `WHERE` filter and `ORDER BY`,
- editing a row: a record as formatted JSON, its indexed columns follow by themselves; deleting rows, clearing and dropping tables,
- the **SQL** tab: any statement and its result as a table (Ctrl+Enter),
- **Live**: refreshes every second in play mode,
- **Other connection...**: any database, e.g. the production one, **read only** by default (SQL is rolled back then).

### When the database fails

- Writes that cannot be done because the database is unreachable wait in memory and are retried with growing pauses; the console shows the error once, not on every try.
- When the server stops and the database still does not answer, after *Wait at shutdown* whatever is left goes to `Saved/Database/unsaved-*.json` and is written automatically at the next start with a working database.
- A write the database refuses (e.g. a duplicate unique value) does not hold up the others; it goes to `Saved/Database/rejected.jsonl`.
- Killing the process (instead of stopping it) loses at most what was saved since the last *flush interval*.

### Your own SQL

When something cannot be expressed with `Query`, write SQL. Values go in as parameters `@p0`, `@p1`, ..., never pasted into the text:

```csharp
int changed = await Db.ExecuteAsync("UPDATE \"players\" SET \"Level\" = @p0 WHERE \"Level\" > @p1", 50, 50);
var rows = await Db.SqlAsync("SELECT \"Name\", \"Level\" FROM \"players\" ORDER BY \"Level\" DESC LIMIT 5");
```

A record table has the columns: the key (named like the key member), `_data` (the record as JSON), `_saved` (time of the save, ms since 1970) and one for every `[Indexed]` member. MySQL quotes names with `` ` `` instead of `"`.

## Prefs

A world's local settings that survive restarts: Unity's `PlayerPrefs`, but typed.

```csharp
float volume = Prefs.Get("audio.volume", 0.8f);    // the default when nothing is stored
Prefs.Set("audio.volume", 0.5f);
Prefs.Set("lastServer", "192.168.1.10:7777");
Prefs.Delete("lastServer");

// a whole settings class: change its fields, the engine saves them
public sealed class GraphicsSettings { public int Width = 1920; public int Height = 1080; public bool Fullscreen; }
var graphics = Prefs.Section<GraphicsSettings>();
graphics.Fullscreen = true;
```

A value can be anything JSON can hold: numbers, strings, enums, `Vector3`, lists, your own classes. Changes are saved by themselves about a second after the last one and when the game closes ([Save](api:Prefs.Save) writes at once). Writes are atomic and the previous version is kept as `prefs.json.bak`, so a crash in the middle of a write never damages the file.

| Who | Where |
|---|---|
| a client from a game build | the user's folder: `%APPDATA%\Company\Game\prefs.json` (Windows), `~/.config/Company/Game/prefs.json` (Linux). Company and game name come from Project Settings → Player. |
| a "portable" client | Project Settings → Player → **Prefs in the game folder**: `Saved/prefs.json` next to the game |
| any | `--user-data <folder>` on the command line, e.g. several clients on one computer |
| a dedicated server | `Saved/prefs.json` next to the server |
| play mode in the editor | `Saved/Prefs/Server.json`, `Client0.json`, `Client1.json`, ... in the project: every client has its own |

By default it is not the game folder: that may be read-only (Program Files), an update or Steam's "verify files" may wipe it, and several users of one computer would share settings.

**Window → Analysis → Prefs** shows the play mode files as a key / value table you can edit (double-click), add to and delete from, also while playing. The world picks the changes up within two seconds.
