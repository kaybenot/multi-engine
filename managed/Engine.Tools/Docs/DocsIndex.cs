namespace MultiEngine.Tools.Docs;

/// <summary>A page of the documentation as Markdown (the tutorials, the manual, a package's manual, the engine guide, the README).</summary>
internal sealed record DocPage(string Id, string Title, string File, string? Package);

/// <summary>
/// The documentation sources for AI tools, without the editor: docs/tutorials, docs/manual, every package's
/// Documentation~, the engine guide and the README. The documentation is in English; a language without its own
/// folder falls back to English. Ids: "tutorials/01-start", "manual/02-scripting", "packages/me.physics/index",
/// "guide", "readme". Shared by Engine.Tools
/// (docs list / docs read) and the editor's docs_list / docs_read, which run Engine.Tools.
/// </summary>
internal static class DocsIndex
{
    public static List<DocPage> List(EnginePackages packages, string language)
    {
        var pages = new List<DocPage>();
        void AddFolder(string root, string prefix, string? package)
        {
            string folder = Path.Combine(root, language);
            if (!Directory.Exists(folder)) folder = Path.Combine(root, "en");
            if (!Directory.Exists(folder)) return;
            foreach (var file in Directory.GetFiles(folder, "*.md").Order(StringComparer.Ordinal))
                pages.Add(new DocPage(prefix + Path.GetFileNameWithoutExtension(file), FirstHeading(file), file, package));
        }
        string engine = packages.EngineDir;
        AddFolder(Path.Combine(engine, "docs", "tutorials"), "tutorials/", null);
        AddFolder(Path.Combine(engine, "docs", "manual"), "manual/", null);
        foreach (var p in packages.All.OrderBy(p => p.Id, StringComparer.Ordinal))
            AddFolder(Path.Combine(p.Folder, "Documentation~"), $"packages/{p.Id}/", p.Id);
        string guide = Path.Combine(engine, "docs", "engine-guide.md");
        if (File.Exists(guide)) pages.Add(new DocPage("guide", "Engine guide", guide, null));
        string readme = Path.Combine(engine, "README.md");
        if (File.Exists(readme)) pages.Add(new DocPage("readme", "Engine overview (README)", readme, null));
        return pages;
    }

    /// <summary>A page by id ("manual/02-scripting", "packages/me.physics" = its index), ignoring case; null if none.</summary>
    public static DocPage? Find(EnginePackages packages, string language, string id)
    {
        var pages = List(packages, language);
        return pages.FirstOrDefault(p => p.Id == id || p.Id == id + "/index") ??
               pages.FirstOrDefault(p => p.Id.Equals(id, StringComparison.OrdinalIgnoreCase) || p.Id.Equals(id + "/index", StringComparison.OrdinalIgnoreCase)) ??
               // "manual/scripting": the slug without its number, as the pages link to each other
               pages.FirstOrDefault(p => System.Text.RegularExpressions.Regex.Replace(p.Id, @"/\d+-", "/").Equals(id, StringComparison.OrdinalIgnoreCase));
    }

    private static string FirstHeading(string file)
    {
        foreach (var line in File.ReadLines(file))
            if (line.StartsWith("# ", StringComparison.Ordinal)) return line[2..].Trim();
        return Path.GetFileNameWithoutExtension(file);
    }
}
