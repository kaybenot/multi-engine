using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Text;
using System.Text.RegularExpressions;
using System.Xml.Linq;

namespace MultiEngine.Tools.Docs;

/// <summary>One documented member of the engine's C# API (from the XML documentation files).</summary>
internal sealed record ApiEntry(
    string Id,          // "T:MultiEngine.World", "M:MultiEngine.World.Get``1(MultiEngine.EntityId)"
    string Name,        // "MultiEngine.World.Get<T>(EntityId)"
    string Summary,     // the summary as one line of text
    string Text,        // summary, parameters, returns, remarks
    string Example,     // the first <code> block
    string Assembly,
    string Package)     // "core" (Engine.Managed) or the package id
{
    public char Kind => Id.Length > 1 ? Id[0] : '?';
    public bool IsType => Kind == 'T';
    public string KindName => Kind switch { 'T' => "type", 'M' => "method", 'P' => "property", 'F' => "field", 'E' => "event", _ => "" };
    /// <summary>The type's full name (for a member: the type it belongs to).</summary>
    public string TypeName
    {
        get
        {
            string rest = Id.Length > 2 ? Id[2..] : Id;
            if (IsType) return rest;
            int paren = rest.IndexOf('(');
            string head = paren < 0 ? rest : rest[..paren];
            int dot = head.LastIndexOf('.');
            return dot < 0 ? head : head[..dot];
        }
    }
}

/// <summary>
/// The engine's C# API as the AI tools see it, without the editor and without compiling anything: the XML
/// documentation files next to the assemblies (bin/managed/*.xml, a project package's Plugins/Managed/*.xml),
/// each member tagged with the package it comes from. Shared by Engine.Tools (api, api-overview) and the
/// editor's MCP tools (csharp_api_search, api_overview), which run Engine.Tools.
/// </summary>
internal sealed class ApiIndex
{
    private readonly List<ApiEntry> _entries;
    private readonly EnginePackages _packages;
    private readonly HashSet<string> _typeNames;

    private ApiIndex(List<ApiEntry> entries, EnginePackages packages)
    {
        _entries = entries;
        _packages = packages;
        _typeNames = entries.Where(e => e.IsType).Select(e => e.TypeName).ToHashSet(StringComparer.Ordinal);
    }

    /// <summary>
    /// The namespace of a type: XML documentation writes nested types like namespaces ("MultiEngine.Maps.Info"),
    /// so the namespace is the longest prefix that is not itself a type.
    /// </summary>
    public string NamespaceOf(ApiEntry e)
    {
        string name = e.TypeName;
        int dot = name.LastIndexOf('.');
        while (dot > 0)
        {
            string prefix = name[..dot];
            if (!_typeNames.Contains(prefix)) return prefix;
            dot = prefix.LastIndexOf('.');
        }
        return "";
    }

    public IReadOnlyList<ApiEntry> Entries => _entries;
    public int Count => _entries.Count;

    public static ApiIndex Load(EnginePackages packages)
    {
        var files = new List<string>();
        string managed = Path.Combine(packages.EngineDir, "bin", "managed");
        if (Directory.Exists(managed))
            files.AddRange(Directory.GetFiles(managed, "*.xml")
                .Where(f => Path.GetFileName(f).StartsWith("Engine.Managed", StringComparison.Ordinal) ||
                            Path.GetFileName(f).StartsWith("MultiEngine.", StringComparison.Ordinal))
                .Order(StringComparer.Ordinal));
        foreach (var p in packages.All)  // prebuilt C# of project packages
        {
            string plugins = Path.Combine(p.Folder, "Plugins", "Managed");
            if (Directory.Exists(plugins)) files.AddRange(Directory.GetFiles(plugins, "*.xml").Order(StringComparer.Ordinal));
        }
        var entries = new List<ApiEntry>();
        foreach (var file in files.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            string assembly = Path.GetFileNameWithoutExtension(file);
            string package = packages.PackageOfAssembly(assembly) ?? assembly;
            // the XML file has the comments of internal code too: only what the assembly makes public
            var visible = PublicApi.Read(Path.ChangeExtension(file, ".dll"));
            try
            {
                foreach (var member in XDocument.Load(file).Descendants("member"))
                    if (Parse(member, assembly, package) is { } e && (visible == null || visible.Allows(e.Id))) entries.Add(e);
            }
            catch (Exception ex) when (ex is IOException or System.Xml.XmlException) { }
        }
        return new ApiIndex(entries, packages);
    }

    /// <summary>"(package me.ui is disabled)" for an entry of a package the project does not use, else "".</summary>
    public string DisabledNote(ApiEntry e) => _packages.IsEnabled(e.Package) ? "" : $" (package {e.Package} is disabled)";

    private string PackageLabel(ApiEntry e) => e.Package == EnginePackages.CoreId ? "core" : e.Package;

    // ------------------------------------------------------------------ search

    /// <summary>
    /// A type by its name (with all its members and examples), or every member whose name or description has all
    /// the words, names first. Only packages the project uses unless <paramref name="includeDisabled"/>.
    /// </summary>
    public string Search(string query, bool includeDisabled, int limit)
    {
        query = query.Trim();
        if (query.Length == 0) return "Give a name or words, e.g. 'raycast', 'Instantiate', 'MultiEngine.World'.";
        string q = query.ToLowerInvariant();
        bool Visible(ApiEntry e) => includeDisabled || _packages.IsEnabled(e.Package);

        // an exact type: the type with its members
        var type = _entries.Where(e => e.IsType).FirstOrDefault(e => Visible(e) &&
            (e.TypeName.Equals(query, StringComparison.OrdinalIgnoreCase) || ShortName(e.TypeName).Equals(query, StringComparison.OrdinalIgnoreCase)));
        if (type != null) return TypeDetail(type);

        var words = q.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        var hits = new List<(int Score, ApiEntry Entry)>();
        int hidden = 0;
        foreach (var e in _entries)
        {
            string name = e.Name.ToLowerInvariant(), text = e.Text.ToLowerInvariant();
            int score = 0;
            bool all = true;
            foreach (var w in words)
            {
                if (name.Contains(w, StringComparison.Ordinal)) score += 3;
                else if (text.Contains(w, StringComparison.Ordinal)) score += 1;
                else all = false;
            }
            if (!all || score == 0) continue;
            if (!Visible(e))
            {
                hidden++;
                continue;
            }
            hits.Add((score + (e.IsType ? 1 : 0) + (_packages.IsEnabled(e.Package) ? 1 : 0), e));
        }
        var sb = new StringBuilder();
        var sorted = hits.OrderByDescending(h => h.Score).ToList();
        if (sorted.Count == 0) sb.Append("Nothing found for '").Append(query).Append("'.");
        else
        {
            sb.Append(sorted.Count).Append(" found");
            if (sorted.Count > limit) sb.Append(" (showing ").Append(limit).Append(')');
            sb.Append(":\n");
            foreach (var (_, e) in sorted.Take(limit))
            {
                string text = e.Text.Length > 300 ? e.Text[..300] + "..." : e.Text;
                sb.Append(e.KindName).Append(' ').Append(e.Name).Append("  [").Append(PackageLabel(e)).Append(']').Append(DisabledNote(e)).Append('\n');
                sb.Append("  ").Append(text.Replace("\n", "\n  ")).Append('\n');
            }
        }
        if (hidden > 0)
            sb.Append($"\n{hidden} more in packages this project does not use (ask again with includeDisabled / --all to see them).");
        return sb.ToString().TrimEnd() + "\n";
    }

    public string TypeDetail(ApiEntry type)
    {
        var sb = new StringBuilder();
        sb.Append("type ").Append(type.Name).Append("  [").Append(PackageLabel(type)).Append(", ").Append(type.Assembly).Append(']')
          .Append(DisabledNote(type)).Append('\n').Append(type.Text).Append('\n');
        if (type.Example.Length > 0) sb.Append("\nExample:\n").Append(type.Example);
        var members = _entries.Where(e => !e.IsType && e.TypeName == type.TypeName).ToList();
        if (members.Count > 0)
        {
            sb.Append("\nMembers:\n");
            foreach (var m in members)
            {
                string name = m.Name.StartsWith(type.TypeName + ".", StringComparison.Ordinal) ? m.Name[(type.TypeName.Length + 1)..] : m.Name;
                sb.Append("- ").Append(m.KindName).Append(' ').Append(name).Append(": ").Append(m.Text.Replace("\n", "\n  ")).Append('\n');
                if (m.Example.Length > 0) sb.Append("  Example:\n").Append(Indent(m.Example, "  "));
            }
        }
        return sb.ToString();
    }

    // ------------------------------------------------------------------ overview

    /// <summary>
    /// The API of the packages a project uses, one line per type (what it is for), grouped by package and
    /// namespace: a map to read once, then search for details. <paramref name="filter"/>: a package id ("me.ui",
    /// "core") or a namespace ("MultiEngine.Editor"); it may name a package the project does not use.
    /// </summary>
    public string Overview(string? filter, string title)
    {
        var sb = new StringBuilder();
        sb.Append("# ").Append(title).Append("\n\n");
        sb.Append("One line per public type of the engine's C# API, by package. Details of a type, its members and examples: ")
          .Append("`csharp_api_search` (editor) or `Engine.Tools api <name>`. Packages the project does not use are left out")
          .Append(string.IsNullOrEmpty(filter) ? "" : " unless named").Append(".\n");

        var types = _entries.Where(e => e.IsType).ToList();
        bool Matches(ApiEntry e)
        {
            if (string.IsNullOrEmpty(filter)) return _packages.IsEnabled(e.Package);
            return e.Package.Equals(filter, StringComparison.OrdinalIgnoreCase) ||
                   e.TypeName.StartsWith(filter + ".", StringComparison.OrdinalIgnoreCase) ||
                   NamespaceOf(e).Equals(filter, StringComparison.OrdinalIgnoreCase);
        }
        var groups = types.Where(Matches)
            .GroupBy(e => e.Package)
            .OrderBy(g => g.Key == EnginePackages.CoreId ? "" : g.Key, StringComparer.Ordinal);
        int count = 0;
        foreach (var group in groups)
        {
            var package = _packages.Find(group.Key);
            sb.Append("\n## ").Append(group.Key == EnginePackages.CoreId ? "Core (Engine.Managed)" : $"{package?.DisplayName ?? group.Key} ({group.Key})");
            if (!_packages.IsEnabled(group.Key)) sb.Append(" (not used by this project)");
            sb.Append('\n');
            if (package != null && package.Summary.Length > 0) sb.Append(package.Summary).Append(".\n");
            foreach (var ns in group.GroupBy(NamespaceOf).OrderBy(g => g.Key, StringComparer.Ordinal))
            {
                if (group.Select(NamespaceOf).Distinct().Count() > 1) sb.Append("\n### ").Append(ns.Key.Length == 0 ? "(global)" : ns.Key).Append('\n');
                foreach (var t in ns.OrderBy(e => e.TypeName, StringComparer.Ordinal))
                {
                    string name = ns.Key.Length > 0 && t.TypeName.StartsWith(ns.Key + ".", StringComparison.Ordinal) ? t.TypeName[(ns.Key.Length + 1)..] : t.TypeName;
                    sb.Append("- `").Append(Readable(name)).Append('`');
                    string summary = OneLine(t.Summary, 110);
                    if (summary.Length > 0) sb.Append(": ").Append(summary);
                    sb.Append('\n');
                    count++;
                }
            }
        }
        if (count == 0) sb.Append("\nNo types").Append(string.IsNullOrEmpty(filter) ? "" : $" for '{filter}'").Append(" (is the engine built? bin/managed has the XML files).\n");
        return sb.ToString();
    }

    // ------------------------------------------------------------------ XML

    private static ApiEntry? Parse(XElement member, string assembly, string package)
    {
        string id = (string?)member.Attribute("name") ?? "";
        if (id.Length < 3) return null;
        string summary = ToText(member.Element("summary"));
        var text = new StringBuilder(summary);
        foreach (var p in member.Elements("param"))
            text.Append("\n  ").Append((string?)p.Attribute("name")).Append(": ").Append(ToText(p));
        if (ToText(member.Element("returns")) is { Length: > 0 } returns) text.Append("\n  returns: ").Append(returns);
        if (ToText(member.Element("remarks")) is { Length: > 0 } remarks) text.Append("\n  ").Append(remarks);
        string example = Dedent(member.Element("example")?.Element("code")?.Value ?? member.Descendants("code").FirstOrDefault()?.Value ?? "");
        return new ApiEntry(id, Readable(id[2..]), summary, text.ToString(), example, assembly, package);
    }

    /// <summary>An XML doc fragment as plain text: see/paramref become names, &lt;c&gt; becomes `code`.</summary>
    private static string ToText(XElement? element)
    {
        if (element == null) return "";
        var sb = new StringBuilder();
        void Walk(XNode node)
        {
            switch (node)
            {
                case XText t: sb.Append(t.Value); break;
                case XElement e when e.Name == "see" || e.Name == "seealso":
                    if ((string?)e.Attribute("cref") is { } cref) sb.Append(ShortCref(cref));
                    else if ((string?)e.Attribute("langword") is { } word) sb.Append(word);
                    else foreach (var n in e.Nodes()) Walk(n);
                    break;
                case XElement e when e.Name == "paramref" || e.Name == "typeparamref": sb.Append((string?)e.Attribute("name")); break;
                case XElement e when e.Name == "c": sb.Append('`').Append(e.Value).Append('`'); break;
                case XElement e when e.Name == "code" || e.Name == "example": break;  // examples are separate
                case XElement e when e.Name == "para": sb.Append(' '); foreach (var n in e.Nodes()) Walk(n); sb.Append(' '); break;
                case XElement e: foreach (var n in e.Nodes()) Walk(n); break;
            }
        }
        foreach (var n in element.Nodes()) Walk(n);
        return Regex.Replace(sb.ToString(), @"\s+", " ").Trim();
    }

    private static string ShortCref(string cref)
    {
        if (cref.Length > 2 && cref[1] == ':') cref = cref[2..];
        int paren = cref.IndexOf('(');
        string head = paren < 0 ? cref : cref[..paren];
        int dot = head.LastIndexOf('.');
        return Readable(dot < 0 ? head : head[(dot + 1)..]);
    }

    private static string ShortName(string typeName)
    {
        int dot = typeName.LastIndexOf('.');
        return dot < 0 ? typeName : typeName[(dot + 1)..];
    }

    /// <summary>Generic markers and parameter namespaces made readable: Get``1(MultiEngine.EntityId) -> Get&lt;T&gt;(EntityId).</summary>
    private static string Readable(string id)
    {
        id = Regex.Replace(id, "``\\d", "<T>");
        id = Regex.Replace(id, "`\\d", "<T>");
        id = Regex.Replace(id, "\\{[^}]*\\}", "<T>");
        int paren = id.IndexOf('(');
        if (paren >= 0) id = id[..paren] + Regex.Replace(id[paren..], "[A-Za-z_][A-Za-z0-9_]*\\.", "");
        return id;
    }

    private static string OneLine(string text, int max)
    {
        int end = text.IndexOf(". ", StringComparison.Ordinal);
        string first = end > 0 ? text[..end] : text.TrimEnd('.');
        return first.Length > max ? first[..(max - 3)].TrimEnd() + "..." : first;
    }

    private static string Dedent(string code)
    {
        var lines = code.Replace("\r", "").Split('\n').ToList();
        while (lines.Count > 0 && lines[0].Trim().Length == 0) lines.RemoveAt(0);
        while (lines.Count > 0 && lines[^1].Trim().Length == 0) lines.RemoveAt(lines.Count - 1);
        if (lines.Count == 0) return "";
        int indent = lines.Where(l => l.Trim().Length > 0).Min(l => l.Length - l.TrimStart().Length);
        return string.Join('\n', lines.Select(l => l.Length > indent ? l[indent..] : l.Trim())) + "\n";
    }

    private static string Indent(string text, string prefix) =>
        string.Join('\n', text.TrimEnd('\n').Split('\n').Select(l => prefix + l)) + "\n";
}

/// <summary>
/// What an assembly makes public, read from its metadata: public types (nested ones too, when every outer type is
/// public) and the names of their public members. Overloads count by name.
/// </summary>
internal sealed class PublicApi
{
    private readonly Dictionary<string, HashSet<string>> _types = new(StringComparer.Ordinal);  // "MultiEngine.World" -> member names

    public static PublicApi? Read(string dll)
    {
        if (!File.Exists(dll)) return null;
        try
        {
            using var stream = File.OpenRead(dll);
            using var pe = new PEReader(stream);
            if (!pe.HasMetadata) return null;
            var md = pe.GetMetadataReader();
            var api = new PublicApi();
            foreach (var handle in md.TypeDefinitions)
            {
                var type = md.GetTypeDefinition(handle);
                if (!IsPublic(md, type)) continue;
                var members = new HashSet<string>(StringComparer.Ordinal);
                foreach (var m in type.GetMethods())
                {
                    var method = md.GetMethodDefinition(m);
                    var access = method.Attributes & MethodAttributes.MemberAccessMask;
                    if (access is MethodAttributes.Public or MethodAttributes.Family or MethodAttributes.FamORAssem)
                        members.Add(md.GetString(method.Name).Replace(".ctor", "#ctor"));
                }
                foreach (var p in type.GetProperties())
                {
                    var property = md.GetPropertyDefinition(p);
                    var accessors = property.GetAccessors();
                    bool visible = false;
                    foreach (var a in new[] { accessors.Getter, accessors.Setter })
                        if (!a.IsNil && (md.GetMethodDefinition(a).Attributes & MethodAttributes.MemberAccessMask) is MethodAttributes.Public or MethodAttributes.Family or MethodAttributes.FamORAssem)
                            visible = true;
                    if (visible) members.Add(md.GetString(property.Name));
                }
                foreach (var fh in type.GetFields())
                {
                    var field = md.GetFieldDefinition(fh);
                    if ((field.Attributes & FieldAttributes.FieldAccessMask) is FieldAttributes.Public or FieldAttributes.Family or FieldAttributes.FamORAssem)
                        members.Add(md.GetString(field.Name));
                }
                foreach (var eh in type.GetEvents()) members.Add(md.GetString(md.GetEventDefinition(eh).Name));  // add/remove decide; events are rare
                api._types[FullName(md, type)] = members;
            }
            return api;
        }
        catch (Exception ex) when (ex is IOException or BadImageFormatException or InvalidOperationException)
        {
            return null;
        }
    }

    /// <summary>A documentation id ("T:...", "M:Type.Name(...)") of something public.</summary>
    public bool Allows(string id)
    {
        if (id.Length < 3) return false;
        string rest = id[2..];
        if (id[0] == 'T') return _types.ContainsKey(rest);
        int paren = rest.IndexOf('(');
        string head = paren < 0 ? rest : rest[..paren];
        int dot = head.LastIndexOf('.');
        if (dot < 0 || !_types.TryGetValue(head[..dot], out var members)) return false;
        string name = head[(dot + 1)..];
        int tick = name.IndexOf('`');
        if (tick >= 0) name = name[..tick];
        return members.Contains(name) || name.StartsWith("op_", StringComparison.Ordinal) && members.Contains(name);
    }

    private static bool IsPublic(MetadataReader md, TypeDefinition type)
    {
        var visibility = type.Attributes & TypeAttributes.VisibilityMask;
        if (visibility == TypeAttributes.Public) return true;
        if (visibility != TypeAttributes.NestedPublic) return false;
        return IsPublic(md, md.GetTypeDefinition(type.GetDeclaringType()));
    }

    private static string FullName(MetadataReader md, TypeDefinition type)
    {
        string name = md.GetString(type.Name);
        if (!type.GetDeclaringType().IsNil) return FullName(md, md.GetTypeDefinition(type.GetDeclaringType())) + "." + name;
        string ns = md.GetString(type.Namespace);
        return ns.Length > 0 ? ns + "." + name : name;
    }
}
