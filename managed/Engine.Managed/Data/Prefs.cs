using System.Collections.Concurrent;
using System.Diagnostics.CodeAnalysis;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// Small local settings that survive restarts: volume, key bindings, the last server address,
/// "tutorial seen". Typed: any value or class
/// that can be written as JSON, not only int / float / string.
/// </summary>
/// <remarks>
/// <para>Every world has its own prefs (<see cref="GameSystem.Prefs"/>), stored in one JSON file:</para>
/// <list type="bullet">
/// <item>game client: in the player's user folder, <c>%APPDATA%\&lt;Company&gt;\&lt;Game&gt;\prefs.json</c> on Windows,
/// <c>~/.config/&lt;Company&gt;/&lt;Game&gt;/prefs.json</c> on Linux. With Project Settings → Player →
/// "Prefs in the game folder" they go to <c>Saved/prefs.json</c> next to the executable instead (portable games),
/// and <c>--user-data &lt;folder&gt;</c> on the command line picks any folder.</item>
/// <item>dedicated server: <c>Saved/prefs.json</c> next to the executable.</item>
/// <item>play mode in the editor: <c>Saved/Prefs/Server.json</c>, <c>Saved/Prefs/Client0.json</c>, ... in the
/// project, one file per client, so the clients do not share settings. Window → Analysis → Prefs shows and edits them.</item>
/// <item>the other people on a game client's screen (<see cref="LocalPlayers"/>): <c>prefs-player2.json</c>, <c>prefs-player3.json</c>, ...
/// next to the first player's. What they never set reads as the first player's value.</item>
/// </list>
/// <para>Several worlds can use one file: the map instances of a server all have the server's. Each saves only the keys it
/// changed, and sees what the others saved within a few seconds.</para>
/// <para>Changes are written automatically about a second after the last change and when the game
/// stops; <see cref="Save"/> writes them at once. Files are replaced atomically and the previous
/// version is kept as <c>prefs.json.bak</c>, so a crash or power loss in the middle of a write
/// never leaves a damaged file. Prefs are for settings, not for game progress that matters:
/// players can edit the file. Keep that on the server (the database: <c>Db</c>, package me.database).</para>
/// </remarks>
/// <example>
/// <code>
/// // single values
/// float volume = Prefs.Get("volume", 0.8f);
/// Prefs.Set("volume", 0.5f);
///
/// // a whole settings class: change its fields, it is saved automatically
/// public sealed class GraphicsSettings { public int Width = 1920; public int Height = 1080; public bool Fullscreen; }
/// var graphics = Prefs.Section&lt;GraphicsSettings&gt;();
/// graphics.Fullscreen = true;
/// </code>
/// </example>
public sealed class Prefs
{
    private const long AutoSaveDelayMs = 1000;
    private const long CheckIntervalMs = 2000;

    private readonly object _lock = new();
    private JsonObject _values = new();
    private readonly Dictionary<string, object> _sections = new(StringComparer.Ordinal);
    private bool _dirty;
    private long _changedAt;
    private long _lastCheck;
    private DateTime _fileTime;
    private bool _reportedError;
    // What this world changed since its last save. The rest of the file may have been changed by others meanwhile.
    private readonly HashSet<string> _changed = new(StringComparer.Ordinal);
    private bool _cleared;  // DeleteAll: nothing of the file stays
    // One writer per file. The times of files are too coarse to tell two writes a few milliseconds apart: they are counted.
    private sealed class SharedFile { public int Writes; }
    private static readonly ConcurrentDictionary<string, SharedFile> s_files = new(StringComparer.Ordinal);
    private readonly SharedFile _file;
    private int _seenWrites;
    private readonly Prefs? _fallback;  // the first player's of the screen: values this player never set

    internal Prefs(string file, Prefs? fallback = null)
    {
        FilePath = file;
        _file = s_files.GetOrAdd(Path.GetFullPath(file), _ => new SharedFile());
        _fallback = fallback;
        Reload();
    }

    /// <summary>The JSON file the values are stored in.</summary>
    public string FilePath { get; }

    /// <summary>The value stored under <paramref name="key"/>, or <paramref name="defaultValue"/> when there is none (or it cannot be read as <typeparamref name="T"/>).</summary>
    /// <typeparam name="T">Any type that can be written as JSON: numbers, strings, enums, Vector3, arrays, lists, classes.</typeparam>
    /// <param name="key">Any text, e.g. "audio.volume".</param>
    /// <param name="defaultValue">Returned when the key is not set.</param>
    public T Get<T>(string key, T defaultValue = default!) => TryGet(key, out T? value) ? value! : defaultValue;

    /// <summary>Reads a value if it is set and has the right type.</summary>
    /// <typeparam name="T">The type it was stored with (or a compatible one: int ↔ long ↔ float).</typeparam>
    /// <param name="key">The key used with <see cref="Set{T}"/>.</param>
    /// <param name="value">The value, or default when this returns false.</param>
    public bool TryGet<T>(string key, [MaybeNullWhen(false)] out T value)
    {
        JsonNode? node;
        lock (_lock) node = Stored(key)?.DeepClone();
        if (node is null)
        {
            value = default;
            return false;
        }
        try
        {
            value = node.Deserialize<T>(EngineJson.Compact)!;
            return value is not null;
        }
        catch (Exception ex) when (ex is JsonException or NotSupportedException or InvalidOperationException or FormatException)
        {
            Log.Warn($"prefs: '{key}' is not a {typeof(T).Name} ({ex.Message})");
            value = default;
            return false;
        }
    }

    /// <summary>Stores a value (saved automatically about a second later).</summary>
    /// <typeparam name="T">Any type that can be written as JSON.</typeparam>
    /// <param name="key">Any text, e.g. "audio.volume".</param>
    /// <param name="value">The value; null removes the key.</param>
    public void Set<T>(string key, T value)
    {
        if (value is null)
        {
            Delete(key);
            return;
        }
        var node = JsonSerializer.SerializeToNode(value, EngineJson.Compact);
        lock (_lock)
        {
            if (_values.TryGetPropertyValue(key, out var old) && JsonNode.DeepEquals(old, node)) return;
            _values[key] = node;
            MarkDirty(key);
        }
    }

    /// <summary>True if a value is stored under <paramref name="key"/>.</summary>
    /// <param name="key">The key.</param>
    public bool Has(string key)
    {
        lock (_lock) return _values.ContainsKey(key) || _sections.ContainsKey(key) || _fallback?.Has(key) == true;
    }

    /// <summary>Removes one value (or section). Returns false if it was not set.</summary>
    /// <param name="key">The key.</param>
    public bool Delete(string key)
    {
        lock (_lock)
        {
            bool removed = _sections.Remove(key) | _values.Remove(key);
            if (removed) MarkDirty(key);
            return removed;
        }
    }

    /// <summary>Removes everything (for a "reset settings" button).</summary>
    public void DeleteAll()
    {
        lock (_lock)
        {
            _sections.Clear();
            if (_values.Count == 0) return;
            _values = new JsonObject();
            _changed.Clear();
            _cleared = true;
            MarkDirty();
        }
    }

    /// <summary>All stored keys, sorted.</summary>
    public IReadOnlyList<string> Keys
    {
        get
        {
            lock (_lock) return _values.Select(p => p.Key).Union(_sections.Keys).Union(_fallback?.Keys ?? []).OrderBy(k => k, StringComparer.Ordinal).ToArray();
        }
    }

    /// <summary>
    /// A whole settings class, stored under <paramref name="key"/> (default: the class name).
    /// Returns the same instance on every call: change its fields and they are saved
    /// automatically within a few seconds (or call <see cref="Save"/>). Fields missing in the file
    /// keep the values the class gives them, so new settings can be added at any time.
    /// </summary>
    /// <typeparam name="T">A class with a parameterless constructor and public fields or properties.</typeparam>
    /// <param name="key">Where it is stored; null = the class name.</param>
    public T Section<T>(string? key = null) where T : class, new()
    {
        key ??= typeof(T).Name;
        lock (_lock)
        {
            if (_sections.TryGetValue(key, out var existing))
            {
                if (existing is T same) return same;
                StoreSection(key, existing);  // another type under that key (e.g. after a hot reload)
                _sections.Remove(key);
            }
        }
        T section = TryGet(key, out T? stored) && stored is not null ? stored : new T();
        lock (_lock) _sections[key] = section;
        return section;
    }

    /// <summary>Writes the file now (only if something changed). Normally not needed: changes are saved automatically.</summary>
    public void Save()
    {
        lock (_file)
        {
            string text;
            string[] changed;
            bool cleared;
            lock (_lock)
            {
                SyncSections();
                if (!_dirty) return;
                MergeFile();
                text = _values.ToJsonString(EngineJson.Indented);
                changed = _changed.ToArray();
                cleared = _cleared;
                _changed.Clear();
                _cleared = _dirty = false;
            }
            try
            {
                AtomicFile.Write(FilePath, text);
                _fileTime = File.GetLastWriteTimeUtc(FilePath);
                _seenWrites = ++_file.Writes;
                _reportedError = false;
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                lock (_lock)  // try again later
                {
                    _changed.UnionWith(changed);
                    _cleared |= cleared;
                    MarkDirty();
                }
                if (!_reportedError) Log.Error($"prefs: cannot write {FilePath}: {ex.Message}");
                _reportedError = true;
            }
        }
    }

    /// <summary>Every tick: saves changes a moment after the last one and picks up edits made to the file meanwhile (editor's Prefs window).</summary>
    internal void Update()
    {
        long now = Environment.TickCount64;
        bool save;
        lock (_lock)
        {
            if (now - _lastCheck >= CheckIntervalMs)
            {
                _lastCheck = now;
                SyncSections();
                _fallback?.Update();
                if (!_dirty && FileChanged()) Reload();
            }
            save = _dirty && now - _changedAt >= AutoSaveDelayMs;
        }
        if (save) Save();
    }

    /// <summary>Hot reload: section objects are instances of the old game code.</summary>
    internal void ReleaseSections()
    {
        lock (_lock)
        {
            SyncSections();
            _sections.Clear();
        }
    }

    /// <summary>World stopped: write what is left.</summary>
    internal void Close()
    {
        Save();
        lock (_lock) _sections.Clear();
    }

    // Somebody else wrote the file since it was read (another map of the server, the editor's Prefs window): their values
    // stay, except for the keys changed here.
    private void MergeFile()
    {
        if (_cleared || !FileChanged()) return;
        if (Read(FilePath) is not { } file) return;
        foreach (string key in _changed)
        {
            if (_values.TryGetPropertyValue(key, out var mine)) file[key] = mine?.DeepClone();
            else file.Remove(key);
        }
        Take(file);
    }

    private bool FileChanged() => File.Exists(FilePath) && (Volatile.Read(ref _file.Writes) != _seenWrites || File.GetLastWriteTimeUtc(FilePath) != _fileTime);

    // The values are these from now on. A section somebody else changed is made again by the next Section<T>().
    private void Take(JsonObject values)
    {
        foreach (string key in _sections.Keys.ToArray())
            if (!JsonNode.DeepEquals(_values[key], values[key])) _sections.Remove(key);
        _values = values;
    }

    private void MarkDirty(string? key = null)
    {
        if (key is not null) _changed.Add(key);
        _dirty = true;
        _changedAt = Environment.TickCount64;
    }

    // The value of this player, else the first player's of the screen.
    private JsonNode? Stored(string key)
    {
        if (_values.TryGetPropertyValue(key, out var own)) return own;
        if (_fallback is null) return null;
        lock (_fallback._lock) return _fallback.Stored(key);
    }

    private void SyncSections()
    {
        foreach (var (key, section) in _sections) StoreSection(key, section);
    }

    private void StoreSection(string key, object section)
    {
        JsonNode? node;
        try { node = JsonSerializer.SerializeToNode(section, section.GetType(), EngineJson.Compact); }
        catch (Exception ex) when (ex is JsonException or NotSupportedException or InvalidOperationException)
        {
            Log.Warn($"prefs: section '{key}' cannot be saved: {ex.Message}");
            return;
        }
        if (JsonNode.DeepEquals(Stored(key), node)) return;  // (also: still the first player's, nothing of their own)
        _values[key] = node;
        MarkDirty(key);
    }

    private void Reload()
    {
        _fileTime = File.Exists(FilePath) ? File.GetLastWriteTimeUtc(FilePath) : default;
        _seenWrites = Volatile.Read(ref _file.Writes);  // (before reading: what is written meanwhile is read next time)
        Take(Read(FilePath) ?? Read(FilePath + ".bak", restored: true) ?? new JsonObject());
    }

    private static JsonObject? Read(string file, bool restored = false)
    {
        if (!File.Exists(file)) return null;
        try
        {
            var values = JsonNode.Parse(File.ReadAllText(file, Encoding.UTF8)) as JsonObject;
            if (values != null && restored) Log.Warn($"prefs: {Path.GetFileName(file[..^4])} was damaged; restored the previous version");
            return values;
        }
        catch (Exception ex) when (ex is JsonException or IOException or UnauthorizedAccessException)
        {
            Log.Warn($"prefs: cannot read {file}: {ex.Message}");
            return null;
        }
    }
}

/// <summary>Where each world keeps its prefs (see <see cref="Prefs"/>).</summary>
internal static class PrefsLocation
{
    /// <summary>The prefs of a world; for another player of a screen with the first player's behind them.</summary>
    public static unsafe Prefs Open(WorldContext world)
    {
        if (world is not ClientContext client || Native.Api->LocalPlayerNumber((void*)client.NativeHost) == 0) return new Prefs(For(world));
        return new Prefs(For(world), new Prefs(ForClient(Native.Api->LocalPlayerFirstIndex((void*)client.NativeHost))));
    }

    public static string For(WorldContext world) =>
        world is ClientContext client ? ForClient(client.Index) : InFolder("server-prefs.json", "Server.json");

    /// <summary>A client's file: in a game client the first player has <c>prefs.json</c>, the others on the screen <c>prefs-player2.json</c>, ...</summary>
    internal static string ForClient(int index) => InFolder(index > 0 ? $"prefs-player{index + 1}.json" : "prefs.json", $"Client{index}.json");

    private static string InFolder(string file, string editorFile)
    {
        string? userData = EngineEnvironment.Arg("userData");
        switch (EngineEnvironment.Role)
        {
            case EngineRole.Editor:
                return Path.Combine(EngineEnvironment.SavedDir, "Prefs", editorFile);
            case EngineRole.Server:
                return Path.Combine(userData ?? EngineEnvironment.SavedDir, "prefs.json");
            default:
                // A game client running the server of a local game (gameType singleplayer / both): the
                // server's worlds keep theirs apart from the player's.
                if (userData != null) return Path.Combine(userData, file);
                if (EngineEnvironment.Bool(EngineEnvironment.Section("Player")?["prefsInGameFolder"]) == true)
                    return Path.Combine(EngineEnvironment.SavedDir, file);
                return Path.Combine(UserFolder(), file);
        }
    }

    /// <summary>%APPDATA%\Company\Game (Windows), ~/.config/Company/Game (Linux and macOS).</summary>
    public static string UserFolder()
    {
        string root = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData, Environment.SpecialFolderOption.Create);
        if (string.IsNullOrEmpty(root)) root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".config");
        string company = SafeName(EngineEnvironment.Company);
        string game = SafeName(EngineEnvironment.ProductName);
        if (game.Length == 0) game = "Game";
        return company.Length == 0 ? Path.Combine(root, game) : Path.Combine(root, company, game);
    }

    private static string SafeName(string name)
    {
        var invalid = Path.GetInvalidFileNameChars();
        var chars = name.Trim().Select(c => invalid.Contains(c) || c == '/' || c == '\\' || c == ':' ? '_' : c).ToArray();
        return new string(chars).Trim('.', ' ');
    }
}

/// <summary>Writes a file so that it is either completely the old or completely the new content, even after a crash.</summary>
internal static class AtomicFile
{
    public static void Write(string file, string text)
    {
        string? dir = Path.GetDirectoryName(Path.GetFullPath(file));
        if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
        string temp = file + ".tmp";
        using (var stream = new FileStream(temp, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            var bytes = new UTF8Encoding(false).GetBytes(text);
            stream.Write(bytes);
            stream.Flush(flushToDisk: true);
        }
        for (int attempt = 0; ; attempt++)
        {
            try
            {
                if (File.Exists(file)) File.Replace(temp, file, file + ".bak", ignoreMetadataErrors: true);
                else File.Move(temp, file);
                return;
            }
            catch (IOException) when (attempt < 3)
            {
                Thread.Sleep(20 * (attempt + 1));  // antivirus / indexer holding the file for a moment
            }
        }
    }
}
