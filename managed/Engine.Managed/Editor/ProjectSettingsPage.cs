using System.Reflection;
using System.Text.Json.Nodes;

namespace MultiEngine.Editor;

/// <summary>
/// Makes a <see cref="ProjectSettingsPage"/> a page of Edit → Project Settings, next to the engine's own pages.
/// </summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class ProjectSettingsPageAttribute : Attribute
{
    /// <summary>Declares the page.</summary>
    /// <param name="name">The page's name in the list of pages (e.g. the game's name).</param>
    public ProjectSettingsPageAttribute(string name) => Name = name;
    /// <summary>The page's name in the list of pages.</summary>
    public string Name { get; }
    /// <summary>
    /// The section it edits: the file <c>ProjectSettings/&lt;Section&gt;.json</c> (default: <see cref="Name"/> without spaces).
    /// Use a name of the game's own; the engine's sections (Player, Network, ...) have their own pages.
    /// </summary>
    public string? Section { get; set; }
    /// <summary>Pages of the game come after the engine's, sorted by this, then by name.</summary>
    public int Order { get; set; }
}

/// <summary>
/// A page of Edit → Project Settings written in C# (in Scripts/Editor or a package's Scripts/Editor): the game's own
/// settings, kept in <c>ProjectSettings/&lt;Section&gt;.json</c> and read by the game with <see cref="ProjectSettings"/>.
/// </summary>
/// <remarks>
/// <para><see cref="OnGui"/> draws the page with <see cref="Gui"/> and changes <see cref="Settings"/> (directly or with
/// <see cref="Get{T}"/> / <see cref="Set{T}"/>). The editor sees the change after OnGui, saves the file when the edit is
/// finished (not every frame of a drag), and Edit → Undo takes it back, like any other page. The section is the same
/// one <c>project_settings_get</c> / <c>project_settings_set</c> (AI tools) read and change.</para>
/// <para>The page is created again after every script build (keep nothing in its fields that must last: the values
/// belong in <see cref="Settings"/>). A page whose code does not compile is not shown until it does.</para>
/// <para>Game builds carry the section to the server and the client; keys listed in <see cref="ServerOnly"/> are left
/// out of the client's copy.</para>
/// </remarks>
/// <example>
/// <code>
/// // Scripts/Editor/GameSettingsPage.cs: ProjectSettings/Game.json
/// [ProjectSettingsPage("My Game", Section = "Game")]
/// public sealed class GameSettingsPage : ProjectSettingsPage
/// {
///     public override IReadOnlyCollection&lt;string&gt; ServerOnly =&gt; ["rewards.secretBonus"];
///
///     protected override void OnGui()
///     {
///         Gui.Header("Characters");
///         int max = Get("characters.maxPerAccount", 4);
///         if (Gui.Slider("Characters per account", ref max, 1, 20)) Set("characters.maxPerAccount", max);
///         string address = Get("server.defaultAddress", "127.0.0.1:7777");
///         if (Gui.Field("Server address", ref address)) Set("server.defaultAddress", address.Trim());
///     }
/// }
///
/// // the game (any process): ProjectSettings.Get("Game", "characters.maxPerAccount", 4)
/// </code>
/// </example>
public abstract class ProjectSettingsPage
{
    /// <summary>The page's name (<see cref="ProjectSettingsPageAttribute.Name"/>).</summary>
    public string Name { get; internal set; } = "";

    /// <summary>The section it edits (the file's name without <c>.json</c>).</summary>
    public string SectionName { get; internal set; } = "";

    /// <summary>The section's values while <see cref="OnGui"/> runs: change them to change the settings (empty when the file does not exist yet).</summary>
    public JsonObject Settings { get; internal set; } = new();

    /// <summary>
    /// Keys (dotted paths, e.g. <c>"admin.password"</c> or a whole object <c>"admin"</c>) that only the server may know:
    /// game builds leave them out of the client's copy of the section.
    /// </summary>
    public virtual IReadOnlyCollection<string> ServerOnly => Array.Empty<string>();

    /// <summary>Draws the page with <see cref="Gui"/> (every frame while the page is shown).</summary>
    protected internal abstract void OnGui();

    /// <summary>A value of <see cref="Settings"/> by a dotted path (see <see cref="ProjectSettings.Get{T}"/>), or <paramref name="fallback"/>.</summary>
    /// <param name="path">Keys separated by dots, e.g. "characters.maxPerAccount".</param>
    /// <param name="fallback">The default (also what the game uses when the key is missing).</param>
    protected T Get<T>(string path, T fallback) => SettingsJson.Get(Settings, path, fallback);

    /// <summary>Sets a value of <see cref="Settings"/> by a dotted path (objects on the way are created; null removes the key).</summary>
    /// <param name="path">Keys separated by dots.</param>
    /// <param name="value">A number, bool, string, array, list, enum (saved by name) or class.</param>
    protected void Set<T>(string path, T value) => SettingsJson.Set(Settings, path, value);

    /// <summary>Removes a key by a dotted path (the game falls back to its default); true when it was there.</summary>
    /// <param name="path">Keys separated by dots.</param>
    protected bool Remove(string path) => SettingsJson.Remove(Settings, path);
}

/// <summary>The settings pages of the loaded C# code, for EditorUi (Project Settings window, game builds).</summary>
internal static class SettingsPages
{
    internal sealed record Info(string Name, string Section, int Order, Type Type, IReadOnlyList<string> ServerOnly);

    private static IReadOnlyList<Info> s_pages = Array.Empty<Info>();
    private static readonly Dictionary<string, ProjectSettingsPage> s_instances = new(StringComparer.Ordinal);

    public static IReadOnlyList<Info> All => s_pages;

    public static void TypesLoaded(IEnumerable<Type> types)
    {
        var list = new List<Info>();
        foreach (var type in types)
        {
            if (type.IsAbstract || !typeof(ProjectSettingsPage).IsAssignableFrom(type)) continue;
            if (type.GetCustomAttribute<ProjectSettingsPageAttribute>() is not { } a)
            {
                Log.Error($"{type.FullName}: a ProjectSettingsPage needs [ProjectSettingsPage(\"Name\")]");
                continue;
            }
            string section = string.IsNullOrWhiteSpace(a.Section) ? a.Name.Replace(" ", "") : a.Section!.Trim();
            if (section.Length == 0 || section.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || section.Contains('.'))
            {
                Log.Error($"{type.FullName}: \"{section}\" cannot be the name of a settings file");
                continue;
            }
            if (list.FirstOrDefault(p => p.Name == a.Name || p.Section == section) is { } twin)
            {
                Log.Error($"{type.FullName}: the page \"{a.Name}\" (section {section}) is already {twin.Type.FullName}");
                continue;
            }
            IReadOnlyList<string> serverOnly = Array.Empty<string>();
            try
            {
                var probe = (ProjectSettingsPage)Activator.CreateInstance(type, nonPublic: true)!;
                serverOnly = probe.ServerOnly.Where(s => !string.IsNullOrWhiteSpace(s)).ToArray();
            }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                Log.Error($"{type.FullName}: {(ex is TargetInvocationException { InnerException: { } i } ? i.Message : ex.Message)}");
                continue;
            }
            list.Add(new Info(a.Name, section, a.Order, type, serverOnly));
        }
        s_pages = list.OrderBy(p => p.Order).ThenBy(p => p.Name, StringComparer.Ordinal).ToList();
        s_instances.Clear();
    }

    public static void TypesUnloading()
    {
        s_pages = Array.Empty<Info>();
        s_instances.Clear();
    }

    /// <summary>The page drawn now, created on first use.</summary>
    public static ProjectSettingsPage? Instance(string name)
    {
        if (s_instances.TryGetValue(name, out var page)) return page;
        var info = s_pages.FirstOrDefault(p => p.Name == name);
        if (info is null) return null;
        page = (ProjectSettingsPage)Activator.CreateInstance(info.Type, nonPublic: true)!;
        page.Name = info.Name;
        page.SectionName = info.Section;
        s_instances[name] = page;
        return page;
    }

    /// <summary>
    /// What a game build's client gets of the pages' sections: each section without its server-only keys (only sections
    /// that have any). <paramref name="sections"/>: the project's sections by name.
    /// </summary>
    public static JsonObject ClientSections(Func<string, JsonObject?> sections)
    {
        var result = new JsonObject();
        foreach (var page in s_pages)
        {
            if (page.ServerOnly.Count == 0 || sections(page.Section)?.DeepClone() is not JsonObject copy) continue;
            foreach (string path in page.ServerOnly) SettingsJson.Remove(copy, path);
            result[page.Section] = copy;
        }
        return result;
    }
}
