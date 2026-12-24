# Saving data

Components live as long as their world: when the server (or play mode) stops, they are gone. Whatever has to last, the game saves itself, in one of two ways:

| You need | Use | Runs on |
|---|---|---|
| game data that must survive a server restart: accounts, characters, inventories, guilds, world state | **the database**: [Db](api:Db) | the server |
| local settings: volume, key bindings, the last server, "tutorial seen" | **Prefs**: [Prefs](api:GameSystem.Prefs) | a client (and the server) |

Players can edit files on their own computer, so keep everything that matters to gameplay in the server's database and only settings in Prefs.

What the game *is made of* (item definitions, recipes, quests, loot tables) is neither: it is content, the same for everybody and changed only by you. Keep it as [data files](#data-files) in the project.

## The database

The database is the [Database](package:me.database) package (`me.database`, on by default): records as plain C# classes, `Db.Save` / `await Db.LoadAsync` / `Db.Query<T>().Where(...)`, SQLite in development, PostgreSQL or MySQL on live servers, and Window → Database to look inside. Its page has the whole guide and an example.

## Prefs

A world's local, typed settings that survive restarts.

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

A value can be anything JSON can hold: numbers, strings, enums, `Vector3`, lists, your own classes. Changes are saved by themselves about a second after the last one and when the game closes ([Save](api:Prefs.Save) writes at once). Writes are atomic and the previous version is kept as `prefs.json.bak`, so a crash in the middle of a write never damages the file. On a server with several map instances each has its own [Prefs](api:Prefs) on the same file: a save writes only the keys that map changed, and the others see them within a few seconds.

| Who | Where |
|---|---|
| a client from a game build | the user's folder: `%APPDATA%\Company\Game\prefs.json` (Windows), `~/.config/Company/Game/prefs.json` (Linux and macOS: .NET's `ApplicationData` there). Company and game name come from Project Settings → Player. |
| a "portable" client | Project Settings → Player → **Prefs in the game folder**: `Saved/prefs.json` next to the game |
| any | `--user-data <folder>` on the command line, e.g. several clients on one computer |
| a dedicated server | `Saved/prefs.json` next to the server |
| play mode in the editor | `Saved/Prefs/Server.json`, `Client0.json`, `Client1.json`, ... in the project: every client has its own |

By default it is not the game folder: that may be read-only (Program Files), an update or Steam's "verify files" may wipe it, and several users of one computer would share settings.

**Window → Analysis → Prefs** shows the play mode files as a key / value table you can edit (double-click), add to and delete from, also while playing. The world picks the changes up within two seconds.

## Data files

Definitions the game reads but never changes while it runs live as text files under `Assets/`: usually one JSON file per item, recipe or quest in a folder of their own (`Assets/Items/Sword.json`). [Assets](api:Assets) reads them in every process, the same way in play mode, on the dedicated server and in the game client (a build carries `Assets/` in its `Content` folder):

```csharp
public sealed class ItemDefinition { public string Name = ""; public int Width = 1, Height = 1; public AssetRef Icon; }

public static class Items
{
    static Dictionary<AssetRef, ItemDefinition>? s_all;

    public static ItemDefinition? Find(AssetRef item) => (s_all ??= Load()).GetValueOrDefault(item);

    static Dictionary<AssetRef, ItemDefinition> Load()
    {
        var all = new Dictionary<AssetRef, ItemDefinition>();
        var options = new JsonSerializerOptions { IncludeFields = true };
        foreach (AssetRef file in Assets.All(AssetKind.Text, "Assets/Items"))
            if (Assets.ReadText(file) is { } json && JsonSerializer.Deserialize<ItemDefinition>(json, options) is { } item)
                all[file] = item;
        return all;
    }
}
```

| | |
|---|---|
| `Assets.All(kind, folder)` | every asset of a kind in a folder and the folders in it, sorted by path |
| `Assets.ReadText(asset)` | the content of a text asset (.txt, .json, .csv, .xml, .md), or null |
| `Assets.PathOf(asset)`, `Assets.Find(path)` | between an asset and its file ("Assets/Items/Sword.json") |
| `Assets.KindOf(asset)`, `Assets.Exists(asset)` | what an `AssetRef` points at |

- **The file's `AssetRef` is the definition's id.** It never changes when the file is renamed or moved and fits everywhere an id is needed: a `[Sync]` field of a component, a message, a database record (`item.Id` as a number, `item.ToString()` as text).
- **Read once, keep the result.** `ReadText` goes to the disk. A static table like the one above is fine: it holds content, not game state.
- **Text assets reach players.** They ship with the client, so everybody can read them. Rules only the server may know (drop chances, anti-cheat limits) belong in a project settings section marked [server-only](08-editor.md) or in the server's code.
- **Edit them in the editor.** A window of the game's editor code lists, creates, changes and deletes the files with `EditorAssets` ([Editor extensions](08-editor.md)); asset ids and `.meta` files stay right.
