using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Tools.Docs;

/// <summary>
/// The packages part of the site: one section per engine package (packages/&lt;id&gt;), like a
/// Unity package's documentation - what it is, what it needs, a usage example, its samples and its
/// API - instead of one long list of classes.
/// </summary>
internal sealed partial class DocGenerator
{
    private sealed class PackageDoc
    {
        public required string Id;
        public required string Folder;
        public string Name = "", Version = "", Category = "", Description = "", Url = "";
        public bool EnabledByDefault = true, Required;
        public Dictionary<string, string> Dependencies = new();
        public List<string> Contexts = new(), Managed = new(), Native = new();
        public List<(string Name, string Description, string Path)> Samples = new();
        public readonly List<ManualPage> Pages = new();  // Documentation~ of the language being written
        public string Note = "";                         // "not translated" when the pages are in the other language
    }

    private static readonly string[] s_packageCategories = { "Scripting", "Networking", "Simulation", "Rendering", "Assets", "Data", "Tools" };

    private readonly List<PackageDoc> _packages = new();
    private readonly Dictionary<string, PackageDoc> _assemblyPackage = new(StringComparer.Ordinal);

    private PackageDoc? PackageOf(ISymbol symbol) =>
        symbol.ContainingAssembly is { } a && _assemblyPackage.TryGetValue(a.Name, out var p) ? p : null;

    private PackageDoc? FindPackage(string id) => _packages.FirstOrDefault(p => p.Id == id);

    // ------------------------------------------------------------------ model

    private void LoadPackages()
    {
        string root = Path.Combine(_engineDir, "packages");
        if (!Directory.Exists(root)) return;
        foreach (var dir in Directory.EnumerateDirectories(root))
        {
            string file = Path.Combine(dir, "package.json");
            if (!File.Exists(file)) continue;
            try
            {
                using var json = JsonDocument.Parse(File.ReadAllText(file));
                var j = json.RootElement;
                string Str(string key) => j.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString()! : "";
                List<string> List(string key) => j.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.Array
                    ? v.EnumerateArray().Where(e => e.ValueKind == JsonValueKind.String).Select(e => e.GetString()!).ToList() : new();
                var p = new PackageDoc { Id = Str("id"), Folder = dir };
                if (p.Id.Length == 0) continue;
                p.Name = Str("displayName") is { Length: > 0 } n ? n : p.Id;
                p.Version = Str("version");
                p.Category = Str("category");
                p.Description = Str("description");
                p.Url = Str("url");
                if (j.TryGetProperty("enabledByDefault", out var e) && e.ValueKind is JsonValueKind.True or JsonValueKind.False) p.EnabledByDefault = e.GetBoolean();
                if (j.TryGetProperty("required", out var r) && r.ValueKind == JsonValueKind.True) p.Required = true;
                if (j.TryGetProperty("dependencies", out var deps) && deps.ValueKind == JsonValueKind.Object)
                    foreach (var d in deps.EnumerateObject()) p.Dependencies[d.Name] = d.Value.GetString() ?? "";
                p.Contexts = List("contexts");
                p.Managed = List("managed");
                p.Native = List("native");
                if (j.TryGetProperty("samples", out var samples) && samples.ValueKind == JsonValueKind.Array)
                    foreach (var sample in samples.EnumerateArray())
                    {
                        string Get(string key) => sample.TryGetProperty(key, out var v) ? v.GetString() ?? "" : "";
                        p.Samples.Add((Get("displayName"), Get("description"), Get("path")));
                    }
                _packages.Add(p);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"warning: {file}: {ex.Message}");
            }
        }
        _packages.Sort((a, b) =>
        {
            int ca = Array.IndexOf(s_packageCategories, a.Category), cb = Array.IndexOf(s_packageCategories, b.Category);
            if (ca < 0) ca = int.MaxValue;
            if (cb < 0) cb = int.MaxValue;
            return ca != cb ? ca.CompareTo(cb) : string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase);
        });
    }

    /// <summary>packages/&lt;id&gt;/Documentation~/&lt;lang&gt;/*.md of every package (falling back to the other language).</summary>
    private void LoadPackageDocs(string lang)
    {
        var s = Strings.For(lang);
        foreach (var p in _packages)
        {
            p.Pages.Clear();
            p.Note = "";
            string docs = Path.Combine(p.Folder, "Documentation~");
            string? dir = new[] { lang }.Concat(s_languages.Where(l => l != lang)).Select(l => Path.Combine(docs, l)).FirstOrDefault(Directory.Exists);
            if (dir == null) continue;
            if (Path.GetFileName(dir) != lang) p.Note = s["This page is not translated yet."];
            var files = Directory.EnumerateFiles(dir, "*.md")
                .OrderBy(f => Path.GetFileNameWithoutExtension(f) == "index" ? "" : Path.GetFileNameWithoutExtension(f), StringComparer.Ordinal).ToList();
            var slugs = files.Select(Slug).ToHashSet(StringComparer.Ordinal);
            string from = $"packages/{p.Id}/";
            foreach (var f in files)
            {
                var md = new Markdown(target => ResolveLink(target, from, packageSlugs: slugs));
                string html = md.ToHtml(File.ReadAllText(f));
                string title = md.Headings.FirstOrDefault(h => h.Level == 1).Text ?? p.Name;
                p.Pages.Add(new ManualPage(Slug(f), title, html, md.Headings, p.Note));
            }
        }

        static string Slug(string file) => Regex.Replace(Path.GetFileNameWithoutExtension(file), @"^\d+[-_.]", "");
    }

    // ------------------------------------------------------------------ pages

    private void WritePackagePages(string lang, List<object[]> search)
    {
        var s = Strings.For(lang);
        foreach (var p in _packages)
        {
            string section = s["Package"] + ": " + p.Name;
            var index = p.Pages.FirstOrDefault(x => x.Slug == "index");
            var (body, toc) = PackageIndex(lang, p, index);
            string title = index?.Title ?? p.Name;
            WritePage(lang, $"packages/{p.Id}/index.html", title, body, toc, "package:" + p.Id);
            search.Add(new object[] { p.Name, s["Package"], $"packages/{p.Id}/index.html", FirstSentence(p.Description) });
            search.Add(new object[] { p.Id, s["Package"], $"packages/{p.Id}/index.html", p.Name });
            foreach (var h in (index?.Headings ?? new()).Where(h => h.Level is 2 or 3))
                search.Add(new object[] { h.Text, section, $"packages/{p.Id}/index.html#{h.Id}", "" });

            foreach (var page in p.Pages.Where(x => x.Slug != "index"))
            {
                string crumbs = PackageCrumbs(p, s, "../../") + $" › <a href=\"index.html\">{Enc(p.Name)}</a></div>";
                string note = page.Note.Length > 0 ? $"<div class=\"note\">{page.Note}</div>\n" : "";
                WritePage(lang, $"packages/{p.Id}/{page.Slug}.html", page.Title, crumbs + note + page.Html, Toc(page.Headings), "package:" + p.Id + "/" + page.Slug);
                search.Add(new object[] { page.Title, section, $"packages/{p.Id}/{page.Slug}.html", "" });
                foreach (var h in page.Headings.Where(h => h.Level is 2 or 3))
                    search.Add(new object[] { h.Text, section, $"packages/{p.Id}/{page.Slug}.html#{h.Id}", "" });
            }
        }
    }

    private string PackageCrumbs(PackageDoc p, Strings s, string up) =>
        $"<div class=\"crumbs\"><a href=\"{up}index.html#packages\">{s["Packages"]}</a> › {Enc(CategoryName(p.Category, s))}";

    private (string Body, string Toc) PackageIndex(string lang, PackageDoc p, ManualPage? index)
    {
        var s = Strings.For(lang);
        const string up = "../../";
        var sb = new StringBuilder();
        var toc = new List<(int, string, string)>();
        sb.Append(PackageCrumbs(p, s, up)).Append("</div>");

        string html = index?.Html ?? $"<h1>{Enc(p.Name)}</h1><p>{Enc(p.Description)}</p>";
        if (index != null) toc.AddRange(index.Headings.Where(h => h.Level is 2 or 3).Select(h => (h.Level, h.Text, h.Id)));
        int h1 = html.IndexOf("</h1>", StringComparison.Ordinal);
        string info = PackageInfo(p, s, up);
        if (index?.Note is { Length: > 0 } note) info = $"<div class=\"note\">{note}</div>" + info;
        html = h1 >= 0 ? html.Insert(h1 + 5, info) : info + html;
        sb.Append(html);

        // further pages of the package
        var more = p.Pages.Where(x => x.Slug != "index").ToList();
        if (more.Count > 0)
        {
            sb.Append($"<h2 id=\"pages\">{s["More about this package"]}</h2><ul class=\"pages\">");
            foreach (var page in more) sb.Append($"<li><a href=\"{page.Slug}.html\">{Enc(page.Title)}</a></li>");
            sb.Append("</ul>");
            toc.Add((2, s["More about this package"], "pages"));
        }

        if (p.Samples.Count > 0)
        {
            sb.Append($"<h2 id=\"samples\">{s["Samples"]}</h2><p>{Enc(string.Format(s["samples.lead"], p.Name))}</p><table class=\"members\"><tbody>");
            foreach (var (name, description, path) in p.Samples)
            {
                string files = SampleFiles(p, path);
                sb.Append($"<tr><td><strong>{Enc(name)}</strong></td><td>{Enc(description)}{files}</td></tr>");
            }
            sb.Append("</tbody></table>");
            toc.Add((2, s["Samples"], "samples"));
        }

        var types = _types.Where(t => t.ContainingType == null && PackageOf(t) == p).ToList();
        if (types.Count > 0)
        {
            sb.Append($"<h2 id=\"api\">{s["C# API"]}</h2><p>{Enc(string.Format(s["api.package"], string.Join(", ", p.Managed)))}</p><table class=\"members\"><tbody>");
            foreach (var t in types)
                sb.Append($"<tr><td class=\"name\"><a href=\"{up}{ApiNames.TypePageFile(t)}\">{Enc(DisplayName(t))}</a> <span class=\"kind\">{KindWord(t, s)}</span></td><td>{SummaryHtml(t, $"packages/{p.Id}/", firstSentence: true)}</td></tr>");
            sb.Append("</tbody></table>");
            toc.Add((2, s["C# API"], "api"));
        }

        var headers = Headers(p);
        if (headers.Count > 0)
        {
            sb.Append($"<h2 id=\"cpp\">{s["C++ API"]}</h2><p>{Enc(s["cpp.lead"])}</p><table class=\"members\"><tbody>");
            foreach (var (include, text) in headers)
                sb.Append($"<tr><td class=\"name\"><code>#include \"{Enc(include)}\"</code></td><td>{Enc(text)}</td></tr>");
            sb.Append("</tbody></table>");
            toc.Add((2, s["C++ API"], "cpp"));
        }
        return (sb.ToString(), Toc(toc.Select(t => ((int)t.Item1, t.Item2, t.Item3))));
    }

    /// <summary>The box under a package page's title: id, version, dependencies, where it runs.</summary>
    private string PackageInfo(PackageDoc p, Strings s, string up)
    {
        string Link(string id) => FindPackage(id) is { } d ? $"<a href=\"{up}packages/{d.Id}/index.html\">{Enc(d.Name)}</a>" : $"<code>{Enc(id)}</code>";
        var sb = new StringBuilder("<table class=\"pkg\"><tbody>");
        void Row(string key, string value) => sb.Append($"<tr><th>{key}</th><td>{value}</td></tr>");
        Row(s["Package"], $"<code>{Enc(p.Id)}</code> {Enc(p.Version)}");
        Row(s["Requires"], p.Dependencies.Count == 0 ? s["only the core"] : string.Join(", ", p.Dependencies.Select(d => $"{Link(d.Key)} <span class=\"kind\">{Enc(d.Value)}</span>")));
        var usedBy = _packages.Where(o => o.Dependencies.ContainsKey(p.Id)).ToList();
        if (usedBy.Count > 0) Row(s["Required by"], string.Join(", ", usedBy.Select(o => Link(o.Id))));
        if (p.Contexts.Count > 0) Row(s["Runs in"], Enc(string.Join(", ", p.Contexts.Select(c => s["ctx." + c]))));
        var parts = new List<string>();
        if (p.Managed.Count > 0) parts.Add(s["C#"] + ": " + string.Join(", ", p.Managed.Select(m => $"<code>{Enc(m)}</code>")));
        if (p.Native.Contains("runtime")) parts.Add($"{s["native library"]} <code>{Enc(p.Id)}.dll</code>");
        if (p.Native.Contains("editor")) parts.Add($"{s["editor library"]} <code>{Enc(p.Id)}.editor.dll</code>");
        if (parts.Count > 0) Row(s["Contains"], string.Join(" · ", parts));
        Row(s["Switched on"], p.Required ? s["enable.required"] : p.EnabledByDefault ? s["enable.on"] : s["enable.off"]);
        sb.Append("</tbody></table>");
        return sb.ToString();
    }

    /// <summary>The files of a sample, as a short list under its description.</summary>
    private static string SampleFiles(PackageDoc p, string path)
    {
        string dir = Path.Combine(p.Folder, path);
        if (!Directory.Exists(dir)) return "";
        var files = Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories)
            .Select(f => Path.GetRelativePath(dir, f).Replace('\\', '/')).Where(f => !f.EndsWith(".meta", StringComparison.Ordinal))
            .OrderBy(f => f, StringComparer.Ordinal).ToList();
        return files.Count == 0 ? "" : "<div class=\"files\">" + string.Join(" · ", files.Select(f => $"<code>{Enc(f)}</code>")) + "</div>";
    }

    /// <summary>The package's public C++ headers (include/**) and the first sentence of their leading comment.</summary>
    private static List<(string Include, string Text)> Headers(PackageDoc p)
    {
        var list = new List<(string, string)>();
        string dir = Path.Combine(p.Folder, "include");
        if (!Directory.Exists(dir)) return list;
        foreach (var file in Directory.EnumerateFiles(dir, "*.h", SearchOption.AllDirectories).OrderBy(f => f, StringComparer.Ordinal))
        {
            var comment = new StringBuilder();
            foreach (var line in File.ReadLines(file))
            {
                string t = line.Trim();
                if (t.StartsWith("#pragma", StringComparison.Ordinal) || t.Length == 0 && comment.Length == 0) continue;
                if (!t.StartsWith("//", StringComparison.Ordinal)) break;
                string text = t.TrimStart('/').Trim();
                if (text.Length == 0) break;  // the first paragraph only
                comment.Append(comment.Length > 0 ? " " : "").Append(text);
            }
            list.Add((Path.GetRelativePath(dir, file).Replace('\\', '/'), FirstSentence(comment.ToString())));
        }
        return list;
    }

    private static string CategoryName(string category, Strings s) => s["cat." + category] is var t && t != "cat." + category ? t : category;

    private string PackagesSidebar(Strings s, string up)
    {
        var sb = new StringBuilder($"<h4><a href=\"{up}index.html#packages\">{s["Packages"]}</a></h4>");
        foreach (var p in _packages)
        {
            sb.Append($"<details><summary>{Enc(p.Name)}</summary><ul>");
            sb.Append($"<li><a href=\"{up}packages/{p.Id}/index.html\">{s["Overview"]}</a></li>");
            foreach (var page in p.Pages.Where(x => x.Slug != "index"))
                sb.Append($"<li><a href=\"{up}packages/{p.Id}/{page.Slug}.html\">{Enc(page.Title)}</a></li>");
            foreach (var t in _types.Where(t => t.ContainingType == null && PackageOf(t) == p))
                sb.Append($"<li><a href=\"{up}{ApiNames.TypePageFile(t)}\">{Enc(DisplayName(t))}</a></li>");
            sb.Append("</ul></details>");
        }
        return sb.ToString();
    }

    private string PackagesHome(Strings s)
    {
        var sb = new StringBuilder($"<h2 id=\"packages\">{s["Packages"]}</h2><p>{Enc(s["home.packages"])}</p>");
        foreach (var group in _packages.GroupBy(p => p.Category))
        {
            sb.Append($"<h3>{Enc(CategoryName(group.Key, s))}</h3><div class=\"cards\">");
            foreach (var p in group)
                sb.Append($"<a class=\"card\" href=\"packages/{p.Id}/index.html\"><strong>{Enc(p.Name)}</strong><code class=\"pkgid\">{Enc(p.Id)}</code><span>{Enc(FirstSentence(p.Description))}</span></a>");
            sb.Append("</div>");
        }
        return sb.ToString();
    }

    private string PackagesApiIndex(Strings s)
    {
        var sb = new StringBuilder();
        foreach (var p in _packages)
        {
            var types = _types.Where(t => PackageOf(t) == p).ToList();
            if (types.Count == 0) continue;
            sb.Append($"<h2 id=\"pkg-{p.Id}\"><a href=\"../packages/{p.Id}/index.html\">{Enc(p.Name)}</a> <span class=\"kind\">{Enc(string.Join(", ", p.Managed))}</span></h2><table class=\"members\"><tbody>");
            foreach (var t in types)
                sb.Append($"<tr><td class=\"name\"><a href=\"{ApiNames.TypePageFile(t)[4..]}\">{Enc(DisplayName(t))}</a> <span class=\"kind\">{KindWord(t, s)}</span></td><td>{SummaryHtml(t, "api/", firstSentence: true)}</td></tr>");
            sb.Append("</tbody></table>");
        }
        return sb.ToString();
    }
}
