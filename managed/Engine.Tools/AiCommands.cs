using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MultiEngine.Tools.Docs;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools;

/// <summary>
/// The commands for AI assistants that need neither the editor nor a compiler: the C# API (api, api-overview)
/// and the documentation (docs list, docs read), read from the engine folder (its XML documentation files and
/// Markdown). The editor's MCP tools csharp_api_search, api_overview, docs_list and docs_read run these
/// commands, so both give the same answers.
/// </summary>
internal static class AiCommands
{
    /// <summary>
    /// The project: --project, else the current folder when it is a game project (ProjectSettings/ or a
    /// .meproject file), else none (then every package counts as used).
    /// </summary>
    public static string? ProjectDir(string? option)
    {
        if (!string.IsNullOrEmpty(option)) return Path.GetFullPath(option);
        string cwd = Directory.GetCurrentDirectory();
        return Directory.Exists(Path.Combine(cwd, "ProjectSettings")) || Directory.GetFiles(cwd, "*.meproject").Length > 0 ? cwd : null;
    }

    public static EnginePackages Packages(string? engineOption, string? projectOption)
    {
        string? project = ProjectDir(projectOption);
        string engine = EnginePackages.ResolveEngineDir(engineOption, project, EngineLocator.DefaultEngineDir());
        return EnginePackages.Load(engine, project);
    }

    public static string EngineVersion(string engineDir)
    {
        // core/include/me/core/EngineVersion.h (sources) or VERSION.txt (a packaged engine)
        foreach (var file in new[] { Path.Combine(engineDir, "VERSION.txt"), Path.Combine(engineDir, "core", "include", "me", "core", "EngineVersion.h") })
        {
            if (!File.Exists(file)) continue;
            var m = System.Text.RegularExpressions.Regex.Match(File.ReadAllText(file), @"(\d+\.\d+\.\d+)");
            if (m.Success) return m.Groups[1].Value;
        }
        return "?";
    }

    /// <summary>api &lt;query&gt; [--all] [--limit N]</summary>
    public static int Api(string[] args, Func<string, string?> option)
    {
        var words = args.Skip(1).TakeWhile(a => !a.StartsWith("--", StringComparison.Ordinal)).ToList();
        if (words.Count == 0)
        {
            Console.Error.WriteLine("api: what to look for, e.g. Engine.Tools api World   or   Engine.Tools api raycast");
            return 2;
        }
        var packages = Packages(option("--engine"), option("--project"));
        var index = ApiIndex.Load(packages);
        if (index.Count == 0)
        {
            Console.Error.WriteLine($"api: no C# documentation in {Path.Combine(packages.EngineDir, "bin", "managed")} (build the engine: build.bat)");
            return 1;
        }
        int limit = int.TryParse(option("--limit"), out int l) ? Math.Clamp(l, 1, 200) : 25;
        Console.Write(index.Search(string.Join(' ', words), args.Contains("--all"), limit));
        return 0;
    }

    /// <summary>api-overview [package or namespace] [--out file]</summary>
    public static int ApiOverview(string[] args, Func<string, string?> option)
    {
        string? filter = args.Length > 1 && !args[1].StartsWith("--", StringComparison.Ordinal) ? args[1] : null;
        var packages = Packages(option("--engine"), option("--project"));
        var index = ApiIndex.Load(packages);
        string title = "C# API" + (packages.ProjectDir != null ? $" of {Path.GetFileName(packages.ProjectDir.TrimEnd('\\', '/'))}" : "") +
                       $" (Multi Engine {EngineVersion(packages.EngineDir)})";
        string text = index.Overview(filter, title);
        if (option("--out") is { } file)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(file))!);
            WriteIfChanged(file, text);
            Console.WriteLine($"api overview: {file} ({text.Length / 4} tokens about)");
        }
        else
        {
            Console.Write(text);
        }
        return 0;
    }

    /// <summary>docs list [--json]   /   docs read &lt;id&gt; (the documentation is in English; --language is accepted for older callers)</summary>
    public static int Docs(string[] args, Func<string, string?> option)
    {
        var packages = Packages(option("--engine"), option("--project"));
        string language = option("--language") ?? "en";
        if (args[1] == "list")
        {
            var pages = DocsIndex.List(packages, language);
            if (args.Contains("--json"))
            {
                var list = new JsonArray();
                foreach (var p in pages)
                {
                    var o = new JsonObject { ["id"] = p.Id, ["title"] = p.Title };
                    if (p.Package != null && !packages.IsEnabled(p.Package)) o["packageDisabled"] = true;
                    list.Add(o);
                }
                Console.Write(new JsonObject { ["pages"] = list }.ToJsonString(new JsonSerializerOptions { WriteIndented = false }));
                return 0;
            }
            foreach (var p in pages)
                Console.WriteLine($"{p.Id}  {p.Title}{(p.Package != null && !packages.IsEnabled(p.Package) ? $"  (package {p.Package} is disabled)" : "")}");
            return 0;
        }
        if (args.Length < 3)
        {
            Console.Error.WriteLine("docs read: which page, e.g. docs read manual/02-scripting (docs list shows the ids)");
            return 2;
        }
        var page = DocsIndex.Find(packages, language, args[2]);
        if (page == null)
        {
            Console.Error.WriteLine($"No page '{args[2]}' (docs list shows the ids).");
            return 1;
        }
        Console.Write(File.ReadAllText(page.File));
        return 0;
    }

    /// <summary>Writes only when the content differs, so a file under version control or watched does not change for nothing.</summary>
    public static bool WriteIfChanged(string file, string text)
    {
        if (File.Exists(file) && File.ReadAllText(file) == text) return false;
        File.WriteAllText(file, text, new UTF8Encoding(false));
        return true;
    }
}
