using System.Diagnostics;
using System.Numerics;
using System.Text.Json.Nodes;
using MultiEngine;
using MultiEngine.Data;
using MultiEngine.Runtime;

namespace MultiEngine.Tests;

public enum CharClass { Warrior, Mage, Rogue }

public sealed class Stats
{
    public int Strength = 5;
    public float Speed = 1.5f;
}

[Persistent("players")]
public sealed class PlayerSave
{
    [Key] public string Account = "";
    [Indexed] public string Name = "";
    [Indexed] public int Level = 1;
    public CharClass Class;
    public bool Online;
    public Vector3 Position;
    public Stats Stats = new();
    public List<string> Items = new();
    public Guid Guild;
    public string? Title;
    public FixedString64 Tag;
}

public sealed record Counter(long Id, int Value);

[Persistent("evolve")]
public sealed class EvolveV1
{
    [Key] public string Id = "";
    public int Score;
}

[Persistent("evolve")]
public sealed class EvolveV2
{
    [Key] public string Id = "";
    [Indexed] public int Score;
    public string Added = "default";
}

[Persistent("uniq")]
public sealed class UniqueName
{
    [Key] public int Id;
    [Indexed(Unique = true)] public string Name = "";
}

public sealed class GraphicsSettings
{
    public int Width = 1920;
    public bool Fullscreen;
}

internal static partial class Program
{
    private static int s_failed;
    private static int s_passed;
    private static string s_filter = "";

    private static int Main(string[] args)
    {
        s_filter = args.Length > 0 ? args[0] : "";
        string root = Path.Combine(Path.GetTempPath(), "me-tests-" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(root);
        // bin/tests/../managed/Database
        DatabaseDrivers.DirectoryOverride ??= Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "managed", "Database"));

        Test("prefs: values", () => PrefsValues(root));
        Test("prefs: sections, autosave, reload", () => PrefsSections(root));
        Test("display settings: stored choice, resolutions", () => DisplayPrefs(root));
        Test("prefs: another player of the screen", () => PrefsOfOthers(root));
        Test("local players: layout of NativeLocalPlayer, screen parts", LocalPlayerTypes);
        Test("prefs: several worlds of a server share a file", () => PrefsShared(root));
        Test("prefs: damaged file falls back to the backup", () => PrefsBackup(root));
        Test("await: continues on the world's thread, not after Close", AwaitContinuations);
        Test("Work.Yield: a frame's time, jobs in turn, a closed world", WorkInPieces);
        Test("query translation", () => Translation());
        Test("input: buttons, a press and release inside one frame", InputButtons);
        Test("input: hold, tap, multi tap", InputInteractions);
        Test("input: local players (a gamepad each)", InputLocalPlayers);
        Test("input: controls on the screen", InputOnScreen);
        Test("input: rumble", InputRumble);
        Test("input: touch", InputTouch);
        Test("input: composites, dead zone, strongest binding, modifier", InputValues);
        Test("input: simulated actions (MCP play_input)", InputSimulated);
        Test("input: disabled maps, focus, unknown actions, rebinding", InputMapsAndRebinding);
        Test("maps: [OnMaps] patterns, instance names", MapPatterns);
        Test("transform: rotation, yaw / pitch / roll, forward, LookAt", TransformRotation);
        Test("transform: places far from the origin", PlacesFarAway);
        Test("attachment: keeping place, following the parent", AttachmentPlacement);
        Test("camera: ScreenPointToRay matches the projection (perspective, orthographic, limits)", CameraScreenRay);
        Test("world: adding a copy of another entity's component", AddACopyOfAnotherComponent);
        Test("world: queries without allocations, singletons, characters", QueryWithoutAllocations);
        Test("performance: statistics, history, spikes and metrics without allocations", PerformanceWithoutAllocations);
        Test("meshes made by code: weights of layers", LayerWeights);
        Test("blend shapes: names, weights and room of the component", BlendShapeComponent);
        Test("curves: values as in C++, JSON, no allocations", Curves);
        Test("Color32: packing, hex, lerp", ColorValues);
        Test("project settings: the game's sections, settings pages, server-only keys", ProjectSettingsAccess);
        Test("assets: ids in JSON, the game's data files without the engine", AssetRefsInJson);
        Test("systems: who is told of changes", SystemsToldOfChanges);
        Test("auth: settings, profiles, ${NAME}", AuthSettings);
        Test("auth: session tickets", AuthSessionTickets);
        Test("auth: the server's pipeline (providers, bans, admission, duplicates, no blocking)", AuthServerPipeline);
        Test("auth: builds refuse dev accounts, whitelist, duplicate logins", AuthBuildsRefuseDev);
        Test("auth: the client's sign-in", () => AuthClientSignIn(root));
        Test("auth: secure storage, guests, bans on disk", () => AuthStorageAndGuests(root));
        Test("auth: JWT signatures, algorithms, claims", AuthJwt);
        Test("auth: engine tickets (me.auth.ticket) and the account service's client", () => AuthTicketProvider(root));
        Test("auth: OpenID Connect (me.auth.oidc): JWKS, rotation, presets, PKCE, device code", () => AuthOidcProvider(root));
        Test("auth: webhook and PlayFab (me.auth.webhook)", AuthWebhookProvider);
        Test("auth: Steam (me.auth.steam): Web API, tickets, no SDK", AuthSteam);
        Test("social: which address friends join with", SocialAddresses);
        Test("social: status, joining, invitations", SocialJoining);
        Test("discord: the status as Discord takes it, starting the game", DiscordActivities);
        Test("discord: talking to the app", DiscordTalks);
        Test("steam: texts, invitations, game builds", SteamTexts);
        Test("steam: with a stand-in of Steam", SteamWithoutSteam);
        Test("auth: game builds: the client's settings without secrets, provider files", AuthBuildSides);

        var providers = new List<(string Name, string Connection)> { ("sqlite", $"Data Source={Path.Combine(root, "test.db")}") };
        if (Environment.GetEnvironmentVariable("ME_TEST_POSTGRES") is { Length: > 0 } pg) providers.Add(("postgres", pg));
        else Console.WriteLine("(PostgreSQL skipped: set ME_TEST_POSTGRES to a connection string)");
        if (Environment.GetEnvironmentVariable("ME_TEST_MYSQL") is { Length: > 0 } my) providers.Add(("mysql", my));
        else Console.WriteLine("(MySQL / MariaDB skipped: set ME_TEST_MYSQL to a connection string)");

        foreach (var (provider, connection) in providers)
        {
            string dir = Path.Combine(root, provider);
            Directory.CreateDirectory(dir);
            Configure(dir, provider, connection, flushInterval: 30);  // long interval: tests flush explicitly
            Test($"{provider}: reset", () => Reset());
            Test($"{provider}: save and load", () => SaveLoad());
            Test($"{provider}: read your writes before they are written", () => ReadYourWrites());
            Test($"{provider}: queries", () => Queries());
            Test($"{provider}: new [Indexed] member is filled from saved records", () => Evolve());
            Test($"{provider}: refused write does not block the others", () => Rejected(dir));
            Test($"{provider}: global values and numeric keys", () => Values());
            Test($"{provider}: raw SQL", () => RawSql());
            Test($"{provider}: 5000 saves in batches", () => Bulk());
            Test($"{provider}: editor browser", () => Browser(provider, connection));
            Test($"{provider}: await on the world's thread", () => AwaitDatabase());
        }
        Test("sqlite: unsaved writes survive an unreachable database", () => Recovery(root));

        try { Directory.Delete(root, true); } catch (IOException) { }
        Console.WriteLine($"\n{s_passed} passed, {s_failed} failed");
        return s_failed == 0 ? 0 : 1;
    }

    // ------------------------------------------------------------------ runner

    private static void Test(string name, Func<Task> body)
    {
        if (s_filter.Length > 0 && !name.Contains(s_filter, StringComparison.OrdinalIgnoreCase)) return;
        var watch = Stopwatch.StartNew();
        try
        {
            body().GetAwaiter().GetResult();
            s_passed++;
            Console.WriteLine($"  ok   {name} ({watch.ElapsedMilliseconds} ms)");
        }
        catch (Exception ex)
        {
            s_failed++;
            Console.WriteLine($"  FAIL {name}: {ex}");
        }
    }

    private static void Test(string name, Action body) => Test(name, () => { body(); return Task.CompletedTask; });

    private static void Check(bool condition, string what)
    {
        if (!condition) throw new Exception("check failed: " + what);
    }

    private static void Equal<T>(T expected, T actual, string what)
    {
        if (!EqualityComparer<T>.Default.Equals(expected, actual)) throw new Exception($"{what}: expected {expected}, got {actual}");
    }

    private static Database s_db = null!;

    private static void Configure(string dir, string provider, string connection, double flushInterval)
    {
        s_db?.Close();
        var settings = new JsonObject
        {
            ["Database"] = new JsonObject
            {
                ["editor"] = new JsonObject { ["provider"] = provider, ["connection"] = connection },
                ["flushInterval"] = flushInterval,
                ["shutdownTimeout"] = 1,
            },
        };
        EngineEnvironment.Set(EngineRole.Editor, dir, settings, new[] { "me.database" });
        s_db = new Database();
    }

    // ------------------------------------------------------------------ prefs

    private static void PrefsValues(string root)
    {
        string file = Path.Combine(root, "prefs1", "prefs.json");
        var prefs = new Prefs(file);
        Equal(0.8f, prefs.Get("volume", 0.8f), "default");
        prefs.Set("volume", 0.25f);
        prefs.Set("name", "Kay");
        prefs.Set("spawn", new Vector3(1, 2, 3));
        prefs.Set("class", CharClass.Mage);
        prefs.Set("recent", new List<string> { "a", "b" });
        Equal(0.25f, prefs.Get("volume", 0f), "float");
        Equal(new Vector3(1, 2, 3), prefs.Get<Vector3>("spawn"), "Vector3");
        Equal(CharClass.Mage, prefs.Get<CharClass>("class"), "enum");
        Equal("b", prefs.Get<List<string>>("recent")![1], "list");
        Equal(0, prefs.Get("name", 0), "wrong type gives the default");
        prefs.Save();
        Check(File.Exists(file), "file written");
        Check(File.ReadAllText(file).Contains("\"Mage\""), "enum saved by name");

        var again = new Prefs(file);
        Equal("Kay", again.Get<string>("name"), "reloaded");
        Check(again.Delete("name") && !again.Has("name"), "delete");
        Equal("class,recent,spawn,volume", string.Join(",", again.Keys), "keys");
        again.DeleteAll();
        Equal(0, again.Keys.Count, "delete all");
    }

    private static void DisplayPrefs(string root)
    {
        string file = Path.Combine(root, "display", "prefs.json");
        var prefs = new Prefs(file);
        Check(DisplaySettings.Load(prefs) is null, "no choice: null (Project Settings > Player)");
        var choice = new DisplayChoice(WindowMode.Fullscreen, new Resolution(1920, 1080), VSync: false);
        DisplaySettings.Store(prefs, choice);
        Check(File.Exists(file), "stored at once");
        var again = new Prefs(file);
        Equal("fullscreen", again.Get<string>(DisplaySettings.WindowModeKey), "mode key as the game client reads it");
        Equal("1920x1080", again.Get<string>(DisplaySettings.ResolutionKey), "resolution key as the game client reads it");
        Equal(choice, DisplaySettings.Load(again), "round trip");
        again.Set(DisplaySettings.WindowModeKey, "huge");
        again.Set(DisplaySettings.ResolutionKey, "12x7");
        var fallback = new DisplayChoice(WindowMode.Borderless, new Resolution(1280, 720), true);
        Equal(new DisplayChoice(WindowMode.Borderless, new Resolution(1280, 720), false), DisplaySettings.Load(again, fallback),
              "wrong values take the fallback's, good ones stay");
        Check(DisplaySettings.LoadFrameRateLimit(again) is null, "no frame rate limit chosen: null");
        again.Set(DisplaySettings.FrameRateLimitKey, 144);
        again.Save();
        Equal<int?>(144, DisplaySettings.LoadFrameRateLimit(new Prefs(file)), "stored frame rate limit");
        again.Set(DisplaySettings.FrameRateLimitKey, -1);
        Check(DisplaySettings.LoadFrameRateLimit(again) is null, "a wrong limit counts as none chosen");
        again.Set(DisplaySettings.FrameRateLimitKey, 0);
        Equal<int?>(0, DisplaySettings.LoadFrameRateLimit(again), "0: the player wants no limit");
        Check(DisplaySettings.LoadHdr(again) is null, "no HDR choice: null");
        DisplaySettings.StoreHdr(again, new HdrChoice(true, PaperWhite: 180f, Peak: 750.5f, UiBrightness: float.NaN));
        Equal<HdrChoice?>(new HdrChoice(true, 180f, 750.5f, 0f), DisplaySettings.LoadHdr(new Prefs(file)), "stored HDR choice, a wrong number follows the display");
        again.Set(DisplaySettings.HdrPeakKey, -100f);
        Equal(0f, DisplaySettings.LoadHdr(again)!.Value.Peak, "a negative peak follows the display");
        DisplaySettings.Reset(again);
        Check(DisplaySettings.LoadHdr(new Prefs(file)) is null, "reset forgets the HDR choice");
        Check(DisplaySettings.LoadFrameRateLimit(new Prefs(file)) is null, "reset forgets the frame rate limit");
        Check(DisplaySettings.Load(new Prefs(file)) is null, "reset forgets the choice");

        Check(Resolution.TryParse(" 2560 x 1440 ", out var r) && r == new Resolution(2560, 1440), "parse with spaces");
        Check(!Resolution.TryParse("1920x", out _) && !Resolution.TryParse("100x100", out _) && !Resolution.TryParse("-1920x1080", out _), "bad sizes");
        Equal("3840x2160", new Resolution(3840, 2160, 60f).ToString(), "to string without the refresh rate");
        Equal(WindowMode.Windowed, DisplaySettings.ParseMode(DisplaySettings.ModeName(WindowMode.Windowed)), "mode names");
    }

    private static void PrefsSections(string root)
    {
        string file = Path.Combine(root, "prefs2", "prefs.json");
        var prefs = new Prefs(file);
        var graphics = prefs.Section<GraphicsSettings>();
        Check(ReferenceEquals(graphics, prefs.Section<GraphicsSettings>()), "same instance");
        graphics.Fullscreen = true;
        graphics.Width = 1280;
        prefs.Save();
        var again = new Prefs(file);
        Equal(1280, again.Section<GraphicsSettings>().Width, "section saved");
        Check(again.Section<GraphicsSettings>().Fullscreen, "section field saved");

        // autosave a second after a change (Update runs every tick)
        again.Set("x", 5);
        again.Update();
        Thread.Sleep(1100);
        again.Update();
        Equal(5, new Prefs(file).Get("x", 0), "autosaved");

        // external edit (editor's Prefs window) picked up
        File.WriteAllText(file, "{ \"x\": 7 }");
        File.SetLastWriteTimeUtc(file, DateTime.UtcNow.AddSeconds(5));
        Thread.Sleep(2100);
        again.Update();
        Equal(7, again.Get("x", 0), "reloaded after an external edit");
    }

    // The second player of a screen: what they never set is the first player's, what they set is theirs alone.
    private static void PrefsOfOthers(string root)
    {
        string mine = Path.Combine(root, "others", "prefs.json"), theirs = Path.Combine(root, "others", "prefs-player2.json");
        var first = new Prefs(mine);
        first.Set("volume", 0.5f);
        first.Set("name", "Ann");
        first.Save();
        var second = new Prefs(theirs, new Prefs(mine));
        Equal(0.5f, second.Get("volume", 1.0f), "the first player's value");
        Check(second.Has("volume") && second.Keys.Contains("name"), "listed too");
        second.Save();
        Check(!File.Exists(theirs), "nothing of their own yet: no file");
        second.Set("volume", 0.25f);
        second.Save();
        Equal(0.25f, second.Get("volume", 1.0f), "their own value");
        Equal(0.5f, new Prefs(mine).Get("volume", 1.0f), "the first player's stays");
        Equal("Ann", new Prefs(theirs, new Prefs(mine)).Get("name", ""), "read back, with the first player's behind");
        Check(!File.ReadAllText(theirs).Contains("Ann"), "only their own values are in the file");
        second.Delete("volume");
        Equal(0.5f, second.Get("volume", 1.0f), "deleted: the first player's again");
    }

    // Two maps of a server change their prefs at the same time: neither loses what the other saved.
    private static void PrefsShared(string root)
    {
        string file = Path.Combine(root, "shared", "prefs.json");
        new Prefs(file).Set("start", 1);
        var town = new Prefs(file);
        town.Set("old", 1);
        town.Save();
        var forest = new Prefs(file);
        var mine = forest.Section<GraphicsSettings>("forest");
        mine.Width = 640;
        town.Set("town", 1);
        town.Delete("old");
        town.Save();
        forest.Set("forest.count", 2);
        forest.Save();
        var read = new Prefs(file);
        Equal("forest,forest.count,town", string.Join(",", read.Keys), "what each changed");
        Check(ReferenceEquals(mine, forest.Section<GraphicsSettings>("forest")), "a section nobody else changed stays the same object");

        // many at once, on the threads of their maps
        var worlds = Enumerable.Range(0, 8).Select(_ => new Prefs(file)).ToArray();
        Parallel.For(0, worlds.Length, i =>
        {
            for (int k = 0; k < 5; k++)
            {
                worlds[i].Set($"w{i}.{k}", k);
                worlds[i].Save();
            }
        });
        Equal(8 * 5 + 3, new Prefs(file).Keys.Count, "all of them are there");
        read = new Prefs(file);
        read.DeleteAll();
        read.Save();
        Equal(0, new Prefs(file).Keys.Count, "delete all");
    }

    private static unsafe void LocalPlayerTypes()
    {
        Equal(40, sizeof(MultiEngine.Interop.NativeLocalPlayer), "as LocalPlayerInfo in NativeApi.h");
        Check(ScreenPart.Full == new ScreenPart(0, 0, 1, 1) && ScreenPart.None.Width == 0, "parts");
        Check(LocalPlayer.AnyGamepad == -1 && LocalPlayer.NoGamepad == -2, "as LocalPlayer in LocalPlayers.h");
    }

    private static void PrefsBackup(string root)
    {
        string file = Path.Combine(root, "prefs3", "prefs.json");
        var prefs = new Prefs(file);
        prefs.Set("a", 1);
        prefs.Save();
        prefs.Set("a", 2);
        prefs.Save();
        Check(File.Exists(file + ".bak"), "backup kept");
        File.WriteAllText(file, "{ broken");
        Equal(1, new Prefs(file).Get("a", 0), "restored from the backup");
    }

    // ------------------------------------------------------------------ await

    private static void AwaitContinuations()
    {
        int main = Environment.CurrentManagedThreadId;
        var sync = new WorldSyncContext();
        int? ranOn = null;
        using (sync.Enter())
        {
            _ = Run();
        }
        async Task Run()
        {
            await Task.Delay(20);
            ranOn = Environment.CurrentManagedThreadId;
        }
        Thread.Sleep(100);
        Check(ranOn is null, "nothing runs before the world's tick");
        // ticks until the delay has finished: a busy CI machine (macOS runners) can fire a 20 ms timer after 100 ms
        for (int i = 0; i < 500 && ranOn is null; ++i)
        {
            sync.Run(ex => throw ex);
            if (ranOn is null) Thread.Sleep(10);
        }
        Equal(main, ranOn, "continued on the world's thread");

        bool ran = false;
        using (sync.Enter())
        {
            _ = Later();
        }
        async Task Later()
        {
            await Task.Delay(20);
            ran = true;
        }
        sync.Close();
        Thread.Sleep(100);
        sync.Run(ex => throw ex);
        Check(!ran, "dropped after Close");
    }

    private static async Task AwaitDatabase()
    {
        s_db.Save(new PlayerSave { Account = "await", Name = "Await" });
        await s_db.FlushAsync();
        int main = Environment.CurrentManagedThreadId;
        var sync = new WorldSyncContext();
        int? ranOn = null;
        string? name = null;
        using (sync.Enter())
        {
            _ = Load();
        }
        async Task Load()
        {
            var p = await s_db.LoadAsync<PlayerSave>("await");
            name = p?.Name;
            ranOn = Environment.CurrentManagedThreadId;
        }
        for (int i = 0; i < 300 && ranOn is null; i++)
        {
            Thread.Sleep(10);
            sync.Run(ex => throw ex);
        }
        Equal("Await", name, "loaded");
        Equal(main, ranOn, "continued on the world's thread");
    }

    // ------------------------------------------------------------------ database

    private static void Translation()
    {
        var binding = RecordBinding.Of(typeof(PlayerSave));
        string Sql(SqlDialect d, System.Linq.Expressions.Expression<Func<PlayerSave, bool>> e)
        {
            var parameters = new List<object?>();
            return new QueryTranslator(d, binding, parameters).Where(e) + " | " + string.Join(",", parameters);
        }
        var sqlite = new SqliteDialect();
        var names = new[] { "a", "b" };
        int min = 3;
        Equal("(\"Level\" > @p0) | 3", Sql(sqlite, p => p.Level > min), "indexed column");
        Equal("(json_extract(\"_data\", '$.\"Stats\".\"Strength\"') >= @p0) | 7", Sql(sqlite, p => p.Stats.Strength >= 7), "nested json");
        Equal("(json_extract(\"_data\", '$.\"Class\"') = @p0) | Mage", Sql(sqlite, p => p.Class == CharClass.Mage), "enum by name");
        Equal("(\"Name\" IN (@p0, @p1)) | a,b", Sql(sqlite, p => names.Contains(p.Name)), "list contains");
        Equal("(json_extract(\"_data\", '$.\"Title\"') IS NULL) | ", Sql(sqlite, p => p.Title == null), "null");
        Equal("(\"Name\" LIKE @p0 ESCAPE '!') | 50!%%", Sql(sqlite, p => p.Name.StartsWith("50%")), "like escaped");
        Equal("(NOT COALESCE((json_extract(\"_data\", '$.\"Online\"') = @p0), FALSE)) | True", Sql(sqlite, p => !p.Online), "bool member");
        Check(Sql(new PostgresDialect(), p => p.Stats.Speed > 2).Contains("::numeric"), "postgres casts numbers");
        Check(Sql(new MySqlDialect(), p => p.Online).Contains("= 'true'"), "mysql bool");
        try
        {
            Sql(sqlite, p => p.Items.Count > 2);
            throw new Exception("expected NotSupportedException");
        }
        catch (NotSupportedException) { }
    }

    private static async Task Reset()
    {
        foreach (var table in new[] { "players", "evolve", "uniq", "Counter", "_me_values", "_me_tables", "bulk" })
        {
            try { await s_db.ExecuteAsync($"DROP TABLE IF EXISTS {Quote(table)}"); }
            catch (Exception ex) { Console.WriteLine($"       ({table}: {ex.Message})"); }
        }
    }

    private static string Quote(string name) => s_db.Provider == "mysql" ? $"`{name}`" : $"\"{name}\"";

    private static async Task SaveLoad()
    {
        var guild = Guid.NewGuid();
        var save = new PlayerSave
        {
            Account = "kay", Name = "Kay", Level = 12, Class = CharClass.Rogue, Online = true, Position = new Vector3(1.5f, 2, -3),
            Items = { "sword", "potion" }, Guild = guild, Tag = "[GM]",
        };
        save.Stats.Strength = 42;
        s_db.Save(save);
        save.Level = 99;  // the snapshot was taken at Save
        await s_db.FlushAsync();
        var loaded = await s_db.LoadAsync<PlayerSave>("kay");
        Check(loaded != null, "loaded");
        Equal(12, loaded!.Level, "level (snapshot)");
        Equal(CharClass.Rogue, loaded.Class, "enum");
        Equal(new Vector3(1.5f, 2, -3), loaded.Position, "Vector3");
        Equal(42, loaded.Stats.Strength, "nested");
        Equal("potion", loaded.Items[1], "list");
        Equal(guild, loaded.Guild, "Guid");
        Equal("[GM]", loaded.Tag.ToString(), "FixedString64");
        Check(await s_db.LoadAsync<PlayerSave>("nobody") is null, "missing is null");
        var created = await s_db.LoadOrCreateAsync<PlayerSave>("new-one");
        Equal("new-one", created.Account, "LoadOrCreate sets the key");
        Equal(1, created.Level, "defaults");
        Check(!await s_db.ExistsAsync<PlayerSave>("new-one"), "created is not saved");
    }

    private static async Task ReadYourWrites()
    {
        s_db.Save(new PlayerSave { Account = "ryw", Name = "Before", Level = 3 });
        Check(s_db.PendingWrites > 0, "still queued (30 s flush interval)");
        Equal("Before", (await s_db.LoadAsync<PlayerSave>("ryw"))!.Name, "load sees the queued save");
        Check(await s_db.ExistsAsync<PlayerSave>("ryw"), "exists sees it");
        s_db.Delete<PlayerSave>("ryw");
        Check(await s_db.LoadAsync<PlayerSave>("ryw") is null, "load sees the queued delete");
        s_db.Save(new PlayerSave { Account = "ryw", Name = "After", Level = 4 });
        s_db.Save(new PlayerSave { Account = "ryw", Name = "Final", Level = 5 });
        Equal(1, await s_db.Query<PlayerSave>().Where(p => p.Account == "ryw").CountAsync(), "query flushes first");
        Equal(0, s_db.PendingWrites, "written");
        Equal("Final", (await s_db.LoadAsync<PlayerSave>("ryw"))!.Name, "last save wins");
    }

    private static async Task Queries()
    {
        await s_db.Query<PlayerSave>().DeleteAsync();
        string[] names = { "Aria", "Bjorn", "Cleo", "Dax", "Eve", "Finn", "100% Gus" };
        for (int i = 0; i < names.Length; i++)
        {
            var p = new PlayerSave
            {
                Account = "acc" + i, Name = names[i], Level = i * 5, Class = (CharClass)(i % 3), Online = i % 2 == 0,
                Title = i == 3 ? null : "T" + i,
            };
            p.Stats.Strength = 10 + i;
            p.Stats.Speed = 1 + i * 0.5f;
            s_db.Save(p);
        }
        var q = s_db.Query<PlayerSave>();
        Equal(7, await q.CountAsync(), "count");
        Equal("100% Gus,Finn,Eve", Names(await q.Where(p => p.Level >= 15).OrderByDescending(p => p.Level).Take(3).ToListAsync()), "indexed + order + take");
        Equal("Cleo,Dax", Names(await q.Where(p => p.Stats.Strength > 11 && p.Stats.Strength < 14).OrderBy(p => p.Name).ToListAsync()), "nested");
        Equal("Bjorn,Eve", Names(await q.Where(p => p.Class == CharClass.Mage).OrderBy(p => p.Name).ToListAsync()), "enum");
        Equal("Aria,Cleo,Eve,100% Gus", Names(await q.Where(p => p.Online).OrderBy(p => p.Level).ToListAsync()), "bool");
        Equal("Bjorn,Dax,Finn", Names(await q.Where(p => !p.Online).OrderBy(p => p.Level).ToListAsync()), "not bool");
        Equal("Dax", Names(await q.Where(p => p.Title == null).ToListAsync()), "null");
        Equal(6, await q.Where(p => p.Title != null).CountAsync(), "not null");
        // a missing value counts as in C#: different from every value, and what is not true is false
        Equal(6, await q.Where(p => p.Title != "T0").CountAsync(), "!= keeps the rows without a value");
        Equal(6, await q.Where(p => !(p.Title == "T0")).CountAsync(), "! keeps the rows without a value");
        Equal(6, await q.Where(p => !p.Title!.StartsWith("T0")).CountAsync(), "! of a text condition too");
        Equal(7, await q.Where(p => p.Title != p.Name).CountAsync(), "two different members");
        var titles = new List<string?> { "T1", null };
        Equal("Bjorn,Dax", Names(await q.Where(p => titles.Contains(p.Title)).OrderBy(p => p.Level).ToListAsync()), "null in the list");
        Equal(5, await q.Where(p => !titles.Contains(p.Title)).CountAsync(), "not in a list with null");
        // enums are saved by name and compared by value
        Equal("Bjorn,Cleo,Eve,Finn", Names(await q.Where(p => p.Class >= CharClass.Mage).OrderBy(p => p.Level).ToListAsync()), "enum order");
        Equal(0, await q.Where(p => p.Class > CharClass.Rogue).CountAsync(), "past the last enum value");
        Equal("Aria", Names(await q.Where(p => p.Name.Equals("aRIA", StringComparison.OrdinalIgnoreCase)).ToListAsync()), "equals, any case");
        Equal("Aria", Names(await q.Where(p => string.Equals(p.Name, "ARIA", StringComparison.OrdinalIgnoreCase)).ToListAsync()), "static equals, any case");
        Equal(0, await q.Where(p => p.Name.Equals("aria", StringComparison.Ordinal)).CountAsync(), "equals, exact");
        Equal("Cleo", Names(await q.Where(p => p.Name.Contains("LEO", StringComparison.OrdinalIgnoreCase)).ToListAsync()), "contains, any case");
        Equal("100% Gus", Names(await q.Where(p => p.Name.StartsWith("100%")).ToListAsync()), "starts with (escaped %)");
        Equal("Cleo", Names(await q.Where(p => p.Name.ToLower().Contains("le")).ToListAsync()), "contains + lower");
        var wanted = new List<string> { "Aria", "Finn" };
        Equal("Aria,Finn", Names(await q.Where(p => wanted.Contains(p.Name)).OrderBy(p => p.Name).ToListAsync()), "list contains");
        Equal("Eve,Finn,100% Gus", Names(await q.Where(p => p.Stats.Speed >= 3).OrderBy(p => p.Stats.Speed).ToListAsync()), "float json");
        Equal("Cleo,Dax", Names(await q.OrderBy(p => p.Level).Skip(2).Take(2).ToListAsync()), "paging");
        Equal("100% Gus", (await q.OrderBy(p => p.Name).FirstOrDefaultAsync())!.Name, "first");
        Check(await q.Where(p => p.Level > 100).FirstOrDefaultAsync() is null, "first none");
        Check(await q.AnyAsync() && !await q.Where(p => p.Level > 100).AnyAsync(), "any");
        Equal("Aria,Bjorn", Names(await q.Where(p => p.Level < 10).Where(p => p.Level >= 0).OrderBy(p => p.Level).ToListAsync()), "two Where");
        Equal(2, await q.Where(p => p.Level >= 25).DeleteAsync(), "delete matching");
        Equal(5, await q.CountAsync(), "after delete");
    }

    private static string Names(List<PlayerSave> list) => string.Join(",", list.Select(p => p.Name));

    private static async Task Evolve()
    {
        for (int i = 0; i < 5; i++) s_db.Save(new EvolveV1 { Id = "e" + i, Score = i * 10 });
        await s_db.FlushAsync();
        // the same table, now with [Indexed] Score and a new field
        var high = await s_db.Query<EvolveV2>().Where(e => e.Score >= 30).OrderBy(e => e.Score).ToListAsync();
        Equal("e3,e4", string.Join(",", high.Select(e => e.Id)), "column filled from the JSON");
        Equal("default", high[0].Added, "new field gets the class default");
        var rows = await s_db.SqlAsync($"SELECT {Quote("Score")} FROM {Quote("evolve")} WHERE {Quote("Id")} = @p0", "e4");
        Equal(40L, Convert.ToInt64(rows[0]["Score"]), "indexed column has the value");
    }

    private static async Task Rejected(string dir)
    {
        s_db.Save(new UniqueName { Id = 1, Name = "Same" });
        await s_db.FlushAsync();
        s_db.Save(new UniqueName { Id = 2, Name = "Same" });   // breaks the unique index
        s_db.Save(new UniqueName { Id = 3, Name = "Other" });
        await s_db.FlushAsync();
        Check(await s_db.LoadAsync<UniqueName>(2) is null, "duplicate refused");
        Equal("Other", (await s_db.LoadAsync<UniqueName>(3))!.Name, "the other write went through");
        Check(File.ReadAllText(Path.Combine(dir, "Saved", "Database", "rejected.jsonl")).Contains("\"Same\""), "refused write kept in rejected.jsonl");
    }

    private static async Task Values()
    {
        s_db.Set("world.day", 41);
        s_db.Set("motd", "Hello");
        Equal(41, await s_db.GetAsync("world.day", 0), "queued value");
        await s_db.FlushAsync();
        Equal(41, await s_db.GetAsync("world.day", 0), "stored value");
        Equal(-1, await s_db.GetAsync("missing", -1), "default");
        s_db.Remove("motd");
        Equal("none", await s_db.GetAsync("motd", "none"), "removed");

        s_db.Save(new Counter(7, 70));
        s_db.Save(new Counter(8, 80));
        Equal(70, (await s_db.LoadAsync<Counter>(7L))!.Value, "long key (record class)");
        Equal(80, (await s_db.LoadAsync<Counter>("8"))!.Value, "key given as text");
        Equal(1, await s_db.Query<Counter>().Where(c => c.Id > 7).CountAsync(), "query on a numeric key");
    }

    private static async Task RawSql()
    {
        int changed = await s_db.ExecuteAsync($"UPDATE {Quote("players")} SET {Quote("Level")} = @p0 WHERE {Quote("Name")} = @p1", 77, "Aria");
        Equal(1, changed, "rows changed");
        var rows = await s_db.SqlAsync($"SELECT {Quote("Name")}, {Quote("Level")} FROM {Quote("players")} WHERE {Quote("Level")} = @p0", 77);
        Equal("Aria", rows[0]["Name"], "row");
    }

    private static async Task Bulk()
    {
        var watch = Stopwatch.StartNew();
        for (int i = 0; i < 5000; i++) s_db.Save(new PlayerSave { Account = "bulk" + i, Name = "Bulk" + i, Level = i });
        long queueMs = watch.ElapsedMilliseconds;
        await s_db.FlushAsync();
        Console.WriteLine($"       5000 saves: {queueMs} ms to queue, {watch.ElapsedMilliseconds} ms until written");
        Equal(5000, await s_db.Query<PlayerSave>().Where(p => p.Name.StartsWith("Bulk")).CountAsync(), "all written");
    }

    private static Task Browser(string provider, string connection)
    {
        JsonObject Ask(JsonObject request)
        {
            var answer = (JsonObject)JsonNode.Parse(DatabaseBrowser.Handle(request.ToJsonString()))!;
            if (answer["ok"]?.GetValue<bool>() != true) throw new Exception("browser: " + answer["error"]);
            return answer;
        }
        var info = Ask(new JsonObject { ["op"] = "info" });
        Console.WriteLine($"       {info["version"]} | {info["connection"]}");
        var tables = Ask(new JsonObject { ["op"] = "tables" })["tables"]!.AsArray();
        var players = tables.First(t => t!["name"]!.GetValue<string>() == "players")!;
        Equal("MultiEngine.Tests.PlayerSave", players["type"]?.GetValue<string>(), "record type registered");

        var rows = Ask(new JsonObject { ["op"] = "rows", ["table"] = "players", ["limit"] = 2, ["offset"] = 1, ["where"] = $"{Quote("Level")} < 1000" });
        Equal("Account", rows["key"]?.GetValue<string>(), "primary key");
        Equal(2, rows["rows"]!.AsArray().Count, "page size");
        Check(rows["total"]!.GetValue<long>() > 5, "total");

        // edit a record's JSON by hand: indexed columns follow
        var json = (JsonObject)JsonNode.Parse(s_db.LoadAsync<PlayerSave>("bulk1").Result is { } p
            ? System.Text.Json.JsonSerializer.Serialize(p, EngineJson.Compact) : "{}")!;
        json["Level"] = 4242;
        Ask(new JsonObject
        {
            ["op"] = "update", ["table"] = "players", ["keyValue"] = "bulk1",
            ["values"] = new JsonObject { ["_data"] = json.ToJsonString() },
        });
        Equal(4242, s_db.Query<PlayerSave>().Where(x => x.Level == 4242).FirstOrDefaultAsync().Result?.Level ?? 0, "index column updated with the JSON");
        Ask(new JsonObject { ["op"] = "update", ["table"] = "players", ["keyValue"] = "bulk2", ["values"] = new JsonObject { ["Level"] = "4343" } });
        Ask(new JsonObject { ["op"] = "delete", ["table"] = "players", ["keyValue"] = "bulk3" });
        Check(s_db.LoadAsync<PlayerSave>("bulk3").Result is null, "deleted from the browser");

        var sql = Ask(new JsonObject { ["op"] = "sql", ["text"] = $"SELECT COUNT(*) AS n FROM {Quote("players")}" });
        Check(sql["rows"]!.AsArray()[0]!.AsArray()[0]!.GetValue<long>() > 100, "sql console");
        var readOnly = Ask(new JsonObject { ["op"] = "sql", ["readOnly"] = true, ["text"] = $"DELETE FROM {Quote("players")}" });
        Check(readOnly["affected"]!.GetValue<int>() > 100, "read-only run reports rows");
        Check(s_db.Query<PlayerSave>().CountAsync().Result > 100, "read-only run rolled back");
        var test = Ask(new JsonObject { ["op"] = "test", ["provider"] = provider, ["connection"] = connection });
        Check(test["version"]!.GetValue<string>().Length > 0, "test connection");
        return Task.CompletedTask;
    }

    private static async Task Recovery(string root)
    {
        string dir = Path.Combine(root, "recovery");
        Directory.CreateDirectory(dir);
        string file = Path.Combine(dir, "game.db");
        // the database file does not exist and may not be created: every write fails
        Configure(dir, "sqlite", $"Data Source={file};Mode=ReadOnly", flushInterval: 0.05);
        s_db.Save(new PlayerSave { Account = "lost?", Name = "Survivor", Level = 9 });
        s_db.Set("world.day", 5);
        await Task.Delay(300);
        var service = s_db.Service;
        s_db.Close();
        _ = service;
        var leftovers = Directory.GetFiles(Path.Combine(dir, "Saved", "Database"), "unsaved-*.json");
        Equal(1, leftovers.Length, "unsaved writes kept in a file");

        Configure(dir, "sqlite", $"Data Source={file}", flushInterval: 0.05);
        var p = await s_db.LoadAsync<PlayerSave>("lost?");
        Equal("Survivor", p?.Name, "replayed at the next start");
        await s_db.FlushAsync();
        Equal(5, await s_db.GetAsync("world.day", 0), "value replayed");
        Check(Directory.GetFiles(Path.Combine(dir, "Saved", "Database"), "unsaved-*.json").Length == 0, "file removed once written");
        s_db.Close();
    }
}
