using System.Text.Json.Nodes;

namespace MultiEngine.Runtime;

/// <summary>Which kind of process runs the C# code.</summary>
internal enum EngineRole
{
    /// <summary>The editor: play mode runs a server and clients in this process.</summary>
    Editor,
    /// <summary>A dedicated game server (game build).</summary>
    Server,
    /// <summary>A game client (game build).</summary>
    Client,
}

/// <summary>
/// What the C++ side told the C# side about this process (ManagedExports.configure): the role,
/// where the project or game is, the project settings and the enabled modules. Sent once after
/// start and again whenever the project settings change (editor).
/// </summary>
internal static class EngineEnvironment
{
    private static volatile Snapshot s_current = new(EngineRole.Editor, "", "Game", new JsonObject(), null, new JsonObject());

    /// <summary>One consistent set of values (replaced as a whole, so worker threads never see half an update).</summary>
    internal sealed record Snapshot(EngineRole Role, string ProjectDir, string Name, JsonObject Settings,
                                    HashSet<string>? Modules, JsonObject Args);

    public static Snapshot Current => s_current;
    public static EngineRole Role => s_current.Role;

    /// <summary>Editor: the project folder. Game builds: the folder of the executable.</summary>
    public static string ProjectDir => s_current.ProjectDir;

    /// <summary>The game's name as players see it (Player settings, or the project name).</summary>
    public static string ProductName
    {
        get
        {
            var s = s_current;
            string? product = Text((s.Settings["Player"] as JsonObject)?["productName"]);
            return string.IsNullOrWhiteSpace(product) ? s.Name : product!;
        }
    }

    public static string Company => Text((s_current.Settings["Player"] as JsonObject)?["company"]) ?? "";

    /// <summary>
    /// Folder for files the game writes while it runs (the SQLite database, prefs of the server,
    /// unsaved database writes): Saved/ in the project (editor) or next to the executable (builds).
    /// </summary>
    public static string SavedDir => string.IsNullOrEmpty(ProjectDir) ? Path.GetFullPath("Saved") : Path.Combine(ProjectDir, "Saved");

    /// <summary>A section of the project settings (ProjectSettings/&lt;name&gt;.json), or null.</summary>
    public static JsonObject? Section(string name) => s_current.Settings[name] as JsonObject;

    /// <summary>A command line option of the game executable (--db, --db-provider, --user-data), or null.</summary>
    public static string? Arg(string name) => Text(s_current.Args[name]) is { Length: > 0 } value ? value : null;

    /// <summary>True when the module is enabled in the project (always true before the first configure, e.g. in tests).</summary>
    public static bool ModuleEnabled(string id) => s_current.Modules is not { } modules || modules.Contains(id);

    /// <summary>Applies the JSON sent by the engine (see ManagedModule::configure in C++).</summary>
    public static void Apply(string json)
    {
        var root = JsonNode.Parse(json) as JsonObject ?? throw new FormatException("configure: not a JSON object");
        var role = Text(root["role"]) switch
        {
            "server" => EngineRole.Server,
            "client" => EngineRole.Client,
            _ => EngineRole.Editor,
        };
        HashSet<string>? modules = null;
        if (root["modules"] is JsonArray list)
            modules = new HashSet<string>(list.Select(m => Text(m) ?? "").Where(m => m.Length > 0), StringComparer.Ordinal);
        s_current = new Snapshot(
            role,
            Text(root["projectDir"]) ?? "",
            Text(root["name"]) ?? "Game",
            (root["settings"] as JsonObject)?.DeepClone() as JsonObject ?? new JsonObject(),
            modules,
            (root["args"] as JsonObject)?.DeepClone() as JsonObject ?? new JsonObject());
        unsafe
        {
            if (MultiEngine.Interop.Native.Api != null)
            {
                using var folder = new MultiEngine.Interop.Utf8String(SaveGamesFolder());
                MultiEngine.Interop.Native.Api->SaveGamesSetFolder(folder.Ptr);
            }
        }
    }

    /// <summary>
    /// Where saved games are (<see cref="SaveGames"/>): next to the player's Prefs (Saves/ in their user folder, or
    /// in Saved/ of a portable game, or of --user-data), Saved/Saves of a dedicated server, Saved/SaveGames of the
    /// project in the editor.
    /// </summary>
    public static string SaveGamesFolder()
    {
        string? userData = Arg("userData");
        return Role switch
        {
            EngineRole.Editor => Path.Combine(SavedDir, "SaveGames"),
            EngineRole.Server => Path.Combine(userData ?? SavedDir, "Saves"),
            _ => userData != null ? Path.Combine(userData, "Saves")
                 : Bool(Section("Player")?["prefsInGameFolder"]) == true ? Path.Combine(SavedDir, "Saves")
                 : Path.Combine(PrefsLocation.UserFolder(), "Saves"),
        };
    }

    /// <summary>A number from settings JSON, whatever .NET type the node holds (int, long, double), or null.</summary>
    public static double? Number(JsonNode? node)
    {
        if (node is not JsonValue value) return null;
        if (value.TryGetValue(out double d)) return d;
        if (value.TryGetValue(out long l)) return l;
        if (value.TryGetValue(out int i)) return i;
        return double.TryParse(value.ToJsonString(), System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out d) ? d : null;
    }

    /// <summary>A bool from settings JSON, or null.</summary>
    public static bool? Bool(JsonNode? node) => node is JsonValue value && value.TryGetValue(out bool b) ? b : null;

    /// <summary>A string from settings JSON (numbers as their text), or null.</summary>
    public static string? Text(JsonNode? node) => node is JsonValue value ? (value.TryGetValue(out string? s) ? s : value.ToJsonString()) : null;

    /// <summary>For tests: a project folder and settings without the C++ engine.</summary>
    internal static void Set(EngineRole role, string projectDir, JsonObject? settings = null, IEnumerable<string>? modules = null,
                             JsonObject? args = null, string name = "Game") =>
        s_current = new Snapshot(role, projectDir, name, settings ?? new JsonObject(),
                                 modules is null ? null : new HashSet<string>(modules, StringComparer.Ordinal), args ?? new JsonObject());
}
