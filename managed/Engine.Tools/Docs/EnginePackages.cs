using System.Text.Json.Nodes;
using System.Xml.Linq;

namespace MultiEngine.Tools.Docs;

/// <summary>A package of the engine or of a project (its package.json), as the API and docs tools see it.</summary>
internal sealed record PackageInfo(
    string Id,
    string DisplayName,
    string Description,
    string Folder,
    IReadOnlyList<string> Assemblies,  // C# assemblies ("MultiEngine.UI"), package.json "managed"
    bool Required,
    bool EnabledByDefault,
    IReadOnlyList<string> Dependencies)
{
    /// <summary>The first sentence of the description: what the package is for.</summary>
    public string Summary => FirstSentence(Description);

    public static string FirstSentence(string text)
    {
        text = text.Trim();
        int end = text.IndexOf(". ", StringComparison.Ordinal);
        int colon = text.IndexOf(": ", StringComparison.Ordinal);
        if (colon > 20 && (end < 0 || colon < end)) end = colon;
        string first = end > 0 ? text[..end] : text.TrimEnd('.');
        return first.Length > 160 ? first[..157].TrimEnd() + "..." : first;
    }
}

/// <summary>
/// Where the engine is and which packages a project uses, without the editor: the engine's packages
/// (packages/*/package.json, also in a packaged engine), the project's own (Packages/*/package.json),
/// and what Project Settings &gt; Packages turns on (the same rules as the engine: required packages,
/// the project's choice or the package's default, plus the dependencies of what is on).
/// </summary>
internal sealed class EnginePackages
{
    public string EngineDir { get; }
    public string? ProjectDir { get; }
    public IReadOnlyList<PackageInfo> All { get; }
    public IReadOnlySet<string> Enabled { get; }

    /// <summary>The engine's C# core: Engine.Managed, not a package.</summary>
    public const string CoreId = "core";

    private EnginePackages(string engineDir, string? projectDir, List<PackageInfo> all, HashSet<string> enabled)
    {
        EngineDir = engineDir;
        ProjectDir = projectDir;
        All = all;
        Enabled = enabled;
    }

    public bool IsEnabled(string id) => id == CoreId || ProjectDir == null || Enabled.Contains(id);
    public PackageInfo? Find(string id) => All.FirstOrDefault(p => p.Id == id);

    /// <summary>The package a C# assembly belongs to ("core" for Engine.Managed), or null.</summary>
    public string? PackageOfAssembly(string assembly)
    {
        if (assembly.StartsWith("Engine.Managed", StringComparison.Ordinal)) return CoreId;
        foreach (var p in All)
            if (p.Assemblies.Contains(assembly, StringComparer.Ordinal)) return p.Id;
        return null;
    }

    /// <summary>
    /// The engine folder of a project: --engine, else the project's Library/Engine.props (MultiEngineDir, written by
    /// the editor), else MULTI_ENGINE_DIR / the folder this tool runs from.
    /// </summary>
    public static string ResolveEngineDir(string? explicitEngine, string? projectDir, string fallback)
    {
        if (!string.IsNullOrEmpty(explicitEngine)) return Path.GetFullPath(explicitEngine);
        if (projectDir != null)
        {
            string props = Path.Combine(projectDir, "Library", "Engine.props");
            try
            {
                if (File.Exists(props) &&
                    XDocument.Load(props).Descendants().FirstOrDefault(e => e.Name.LocalName == "MultiEngineDir")?.Value is { Length: > 0 } dir &&
                    Directory.Exists(dir))
                    return Path.GetFullPath(dir);
            }
            catch (Exception ex) when (ex is IOException or System.Xml.XmlException) { }
        }
        return fallback;
    }

    public static EnginePackages Load(string engineDir, string? projectDir)
    {
        var all = new List<PackageInfo>();
        void Scan(string root)
        {
            if (!Directory.Exists(root)) return;
            foreach (var dir in Directory.GetDirectories(root).Order(StringComparer.Ordinal))
                if (Read(Path.Combine(dir, "package.json")) is { } p && all.All(x => x.Id != p.Id)) all.Add(p);
        }
        if (projectDir != null) Scan(Path.Combine(projectDir, "Packages"));  // a project's copy wins
        Scan(Path.Combine(engineDir, "packages"));

        // Project Settings > Packages (ProjectSettings/Packages.json): { "modules": { "me.ui": false, ... }, ... }
        var choices = new Dictionary<string, bool>(StringComparer.Ordinal);
        if (projectDir != null)
        {
            try
            {
                string file = Path.Combine(projectDir, "ProjectSettings", "Packages.json");
                // "modules": what the project switched on or off ("enabled" in files written by hand)
                var json = File.Exists(file) ? JsonNode.Parse(File.ReadAllText(file)) : null;
                if ((json?["modules"] ?? json?["enabled"]) is JsonObject enabled)
                    foreach (var (id, value) in enabled)
                        if (value is JsonValue v && v.TryGetValue(out bool chosenOn)) choices[id] = chosenOn;
            }
            catch (Exception ex) when (ex is IOException or System.Text.Json.JsonException) { }
        }
        var on = new HashSet<string>(StringComparer.Ordinal);
        void Enable(string id, int depth)
        {
            if (depth > 32 || !on.Add(id)) return;
            if (all.FirstOrDefault(p => p.Id == id) is { } p)
                foreach (var dep in p.Dependencies) Enable(dep, depth + 1);
        }
        foreach (var p in all)
            if (p.Required || (choices.TryGetValue(p.Id, out bool chosen) ? chosen : p.EnabledByDefault)) Enable(p.Id, 0);
        return new EnginePackages(engineDir, projectDir, all, on);
    }

    private static PackageInfo? Read(string file)
    {
        try
        {
            if (!File.Exists(file) || JsonNode.Parse(File.ReadAllText(file)) is not JsonObject j) return null;
            string id = (string?)j["id"] ?? "";
            if (id.Length == 0) return null;
            var managed = (j["managed"] as JsonArray)?.Select(n => (string?)n ?? "").Where(s => s.Length > 0).ToList() ?? new List<string>();
            var deps = (j["dependencies"] as JsonObject)?.Select(kv => kv.Key).ToList() ?? new List<string>();
            bool required = (bool?)j["required"] ?? false;
            return new PackageInfo(id, (string?)j["displayName"] ?? id, (string?)j["description"] ?? "", Path.GetDirectoryName(file)!, managed,
                                   required, required || ((bool?)j["enabledByDefault"] ?? true), deps);
        }
        catch (Exception ex) when (ex is IOException or System.Text.Json.JsonException or InvalidOperationException)
        {
            return null;
        }
    }
}
