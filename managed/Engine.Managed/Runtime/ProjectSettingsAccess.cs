using System.Text.Json;
using System.Text.Json.Nodes;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// The project settings as the running game sees them (Edit → Project Settings, <c>ProjectSettings/&lt;Section&gt;.json</c>),
/// read-only: the engine's sections and the game's own ones (a page of the game's editor code,
/// <see cref="Editor.ProjectSettingsPage"/>, or a file written by <c>project_settings_set</c>). Works in every process: play mode,
/// the dedicated server and the game client.
/// </summary>
/// <remarks>
/// <para>A game build carries every section in its <c>game.json</c>. The client's copy leaves out what a page marks as
/// server-only (<see cref="Editor.ProjectSettingsPage.ServerOnly"/>), so secrets and server rules never reach players.</para>
/// <para>In the editor the values follow every change of the settings (also during play mode).</para>
/// </remarks>
/// <example>
/// <code>
/// // ProjectSettings/Game.json: { "characters": { "maxPerAccount": 4 }, "server": { "defaultAddress": "127.0.0.1:7777" } }
/// int max = ProjectSettings.Get("Game", "characters.maxPerAccount", 4);
/// string address = ProjectSettings.Get("Game", "server.defaultAddress", "127.0.0.1:7777");
/// string[] names = ProjectSettings.Get("Game", "play.characters", Array.Empty&lt;string&gt;());
/// </code>
/// </example>
public static class ProjectSettings
{
    /// <summary>A copy of a whole section, or null when the project has none of that name.</summary>
    /// <param name="section">The section: the file name without <c>.json</c> ("Game", "Network"); exact case.</param>
    public static JsonObject? Section(string section) => EngineEnvironment.Section(section)?.DeepClone() as JsonObject;

    /// <summary>True when the project has the section.</summary>
    /// <param name="section">The section's name.</param>
    public static bool Has(string section) => EngineEnvironment.Section(section) is not null;

    /// <summary>
    /// One value of a section, by a dotted path ("characters.maxPerAccount"), converted to <typeparamref name="T"/> the way
    /// System.Text.Json reads it (numbers, bool, string, arrays and lists, enums by name, classes). <paramref name="fallback"/>
    /// when the section, the path or a matching value is missing.
    /// </summary>
    /// <param name="section">The section's name.</param>
    /// <param name="path">Keys separated by dots.</param>
    /// <param name="fallback">The default.</param>
    public static T Get<T>(string section, string path, T fallback) => SettingsJson.Get(EngineEnvironment.Section(section), path, fallback);
}

/// <summary>Dotted paths in settings JSON (shared by <see cref="ProjectSettings"/> and the editor's settings pages).</summary>
internal static class SettingsJson
{
    private static readonly JsonSerializerOptions s_options = new()
    {
        PropertyNameCaseInsensitive = true,
        Converters = { new System.Text.Json.Serialization.JsonStringEnumConverter() },
        NumberHandling = System.Text.Json.Serialization.JsonNumberHandling.AllowReadingFromString,
    };

    public static JsonNode? Find(JsonObject? root, string path)
    {
        JsonNode? node = root;
        foreach (string key in path.Split('.', StringSplitOptions.RemoveEmptyEntries))
        {
            if (node is not JsonObject o || !o.TryGetPropertyValue(key, out node)) return null;
        }
        return node;
    }

    public static T Get<T>(JsonObject? root, string path, T fallback)
    {
        var node = Find(root, path);
        if (node is null) return fallback;
        try { return node.Deserialize<T>(s_options) is { } value ? value : fallback; }
        catch (Exception ex) when (ex is JsonException or InvalidOperationException or FormatException or NotSupportedException) { return fallback; }
    }

    /// <summary>Sets a value (objects on the way are created); null removes the key.</summary>
    public static void Set<T>(JsonObject root, string path, T value)
    {
        string[] keys = path.Split('.', StringSplitOptions.RemoveEmptyEntries);
        if (keys.Length == 0) throw new ArgumentException("an empty path", nameof(path));
        JsonObject o = root;
        for (int i = 0; i < keys.Length - 1; i++)
        {
            if (o[keys[i]] is not JsonObject next) o[keys[i]] = next = new JsonObject();
            o = next;
        }
        if (value is null) o.Remove(keys[^1]);
        else o[keys[^1]] = JsonSerializer.SerializeToNode(value, s_options);
    }

    /// <summary>Removes a key by a dotted path; true when it was there.</summary>
    public static bool Remove(JsonObject root, string path)
    {
        int dot = path.LastIndexOf('.');
        var parent = dot < 0 ? root : Find(root, path[..dot]) as JsonObject;
        return parent is not null && parent.Remove(dot < 0 ? path : path[(dot + 1)..]);
    }
}
