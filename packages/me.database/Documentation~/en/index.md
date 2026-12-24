# Database

Game data that must outlive the server process - accounts, characters, inventories, guilds, world state - saved from C# **without writing SQL**. A record is a plain C# class with a key; the engine creates the tables and columns, translates C# conditions into SQL and writes in the background, in batches, so a save never blocks a tick. SQLite works out of the box (one file, nothing to install); PostgreSQL and MySQL / MariaDB are for live servers. The editor gets **Window → Database** to look inside.

The package runs on the server (and in the editor): clients never talk to the database. A server that never uses `Db` loads nothing. Local settings of a client (volume, key bindings) are not database data: they are [Prefs](data.md#prefs), part of the core.

## Usage example

Components live as long as their world; whatever has to survive a server restart goes to the database. The **Visit Counter** sample below is the shortest complete example; this one is the typical case:

```csharp
// Scripts/Server
public sealed class PersistenceSystem : ServerSystem
{
    static readonly AssetRef s_hero = new(0x5e1f0c2a7b3d4e01);  // Hero.prefab
    readonly Dictionary<EntityId, string> _accounts = new();   // hero -> AccountId

    public override async void OnPlayerConnected(Player player)
    {
        // Who the player is was verified in the handshake (package me.auth): never a name the client sends.
        if (player.Account is not { } account) return;  // a project without me.auth has no accounts
        var save = await Db.LoadOrCreateAsync<PlayerSave>(account.AccountId);
        var hero = World.Instantiate(s_hero, save.Position);
        World.SetOwner(hero, player);
        Net.SetViewer(player, hero);
        _accounts[hero] = account.AccountId;
    }

    public override void OnPlayerDisconnected(Player player)
    {
        var hero = Net.ViewerOf(player);
        Save(hero);
        _accounts.Remove(hero);
    }

    public override void OnTick(float dt)
    {
        if (Net.Tick % (60 * 20) != 0) return;         // every minute at 20 Hz: a crash loses at most a minute
        foreach (var hero in _accounts.Keys) Save(hero);
    }

    void Save(EntityId hero)
    {
        if (!_accounts.TryGetValue(hero, out var account) || !World.IsAlive(hero)) return;
        Db.Save(new PlayerSave { Account = account, Position = World.Get<Transform>(hero).Position });
    }
}
```

`PlayerSave` is the record class shown under [Records](#records).

The key is `player.Account.AccountId` (package [me.auth](package:me.auth)): stable for the same person and the same way of signing in (`steam:7656...`, `me:<guid>`, in play mode `dev:1`, `dev:2`, ...). It is still set in `OnPlayerDisconnected`, so that is where the player's data is saved.

**One table, one owner.** A table is written either by the game server (through `Db`) or by something else (a website, the account service of [me.auth](package:me.auth)), never by both: `Db` writes whole records in the background, so it would overwrite changes made from outside meanwhile. The game server may read a table someone else owns (raw SQL, or a record class it never saves).

## Records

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

## Save, load, delete

```csharp
Db.Save(save);                                          // insert, or replace the record with that key
var save = await Db.LoadAsync<PlayerSave>("kay");       // null if there is none
var save = await Db.LoadOrCreateAsync<PlayerSave>("kay"); // or a new one with that key (Save it later)
bool exists = await Db.ExistsAsync<PlayerSave>("kay");
Db.Delete(save);                                        // or Db.Delete<PlayerSave>("kay")
```

[Save](api:Database.Save) never blocks a tick: it copies the record (changing the object afterwards does not change what gets saved) and returns at once. A background thread writes the collected changes in batches, one transaction each, every *flush interval* (Project Settings → Database, 0.5 s by default). Several saves of one record in that time are one write. A load right after a save already sees it, even before it is written. When the server stops, everything is written.

Loads return a `Task`, so you `await` them. The code after `await` comes back to the server's thread at the start of the next tick and can use `World` and `Net` as usual. If the world stops meanwhile (end of play mode, hot reload), the rest does not run.

## Finding records

```csharp
var top = await Db.Query<PlayerSave>()
    .Where(p => p.Level >= 10 && p.Name.StartsWith("A"))
    .OrderByDescending(p => p.Level)
    .Take(10)
    .ToListAsync();

int strong = await Db.Query<PlayerSave>().Where(p => p.Stats.Strength > 20).CountAsync();
await Db.Query<PlayerSave>().Where(p => p.Level == 1).DeleteAsync();
```

You write conditions in C# and the engine turns them into SQL. Supported: comparisons (`== != < <= > >=`), `&& || !`, `bool` members, `== null`, `StartsWith / EndsWith / Contains / ToLower / ToUpper` on strings, `string.IsNullOrEmpty`, `list.Contains(p.Member)` and nested members (`p.Stats.Strength`). A missing value (`null`) counts as in C#: `p.Title != "x"` also finds the records without a title. Enums compare by value. For text in any case, pass `StringComparison.OrdinalIgnoreCase` (or use `ToLower`): without it, `StartsWith / EndsWith / Contains` tell upper and lower case apart on PostgreSQL but not on SQLite and MySQL. What cannot be translated (e.g. `p.Items.Count`) throws an exception that says so; load the records and filter them in C# then. There is also `FirstOrDefaultAsync`, `AnyAsync` ([Query](api:Database.Query)) and `Skip` / `Take` for paging. A query sees every earlier save: it waits for them to be written first.

Every member can be searched, but [Indexed](api:IndexedAttribute) members have their own column with an index, which is much faster on big tables. Adding `[Indexed]` to an existing member fills the column from the saved records by itself. `[Indexed(Unique = true)]` makes sure no two records share a value (e.g. character names). A save that breaks this is refused, reported in the console and kept in `Saved/Database/rejected.jsonl`; the other saves go through.

## Single values

For state that is not a record (the world's day, the date of the last reset, the message of the day):

```csharp
Db.Set("world.day", day);
int day = await Db.GetAsync("world.day", 1);   // 1 when nothing is stored
Db.Remove("motd");
```

## Where the data is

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

## Looking inside: Window → Database (Ctrl+9)

- the tables with their row counts; tables of records show their C# class and indexed members in a tooltip,
- rows page by page, with a SQL `WHERE` filter and `ORDER BY`,
- editing a row: a record as formatted JSON, its indexed columns follow by themselves; deleting rows, clearing and dropping tables,
- the **SQL** tab: any statement and its result as a table (Ctrl+Enter),
- **Live**: refreshes every second in play mode,
- **Other connection...**: any database, e.g. the production one, **read only** by default (SQL is rolled back then).

## When the database fails

- Writes that cannot be done because the database is unreachable wait in memory and are retried with growing pauses; the console shows the error once, not on every try.
- When the server stops and the database still does not answer, after *Wait at shutdown* whatever is left goes to `Saved/Database/unsaved-*.json` and is written automatically at the next start with a working database.
- A write the database refuses (e.g. a duplicate unique value) does not hold up the others; it goes to `Saved/Database/rejected.jsonl`.
- Killing the process (instead of stopping it) loses at most what was saved since the last *flush interval*.

## Your own SQL

When something cannot be expressed with `Query`, write SQL. Values go in as parameters `@p0`, `@p1`, ..., never pasted into the text:

```csharp
int changed = await Db.ExecuteAsync("UPDATE \"players\" SET \"Level\" = @p0 WHERE \"Level\" > @p1", 50, 50);
var rows = await Db.SqlAsync("SELECT \"Name\", \"Level\" FROM \"players\" ORDER BY \"Level\" DESC LIMIT 5");
```

A record table has the columns: the key (named like the key member), `_data` (the record as JSON), `_saved` (time of the save, ms since 1970) and one for every `[Indexed]` member. MySQL quotes names with `` ` `` instead of `"`.
