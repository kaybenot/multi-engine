using System.Net;
using System.Text;
using System.Text.RegularExpressions;
using System.Xml.Linq;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Tools.Docs;

/// <summary>
/// A /// documentation comment, parsed: summary, parameters, returns, remarks, examples, ...
/// <c>&lt;inheritdoc/&gt;</c> (and a missing comment on an override or interface implementation)
/// takes the comment of the member it overrides / implements.
/// </summary>
internal sealed class DocComment
{
    public XElement? Summary { get; private set; }
    public XElement? Remarks { get; private set; }
    public XElement? Returns { get; private set; }
    public XElement? Value { get; private set; }
    public List<(string Name, XElement Text)> Params { get; } = new();
    public List<(string Name, XElement Text)> TypeParams { get; } = new();
    public List<(string Cref, XElement Text)> Exceptions { get; } = new();
    public List<XElement> Examples { get; } = new();
    public List<string> SeeAlso { get; } = new();

    public bool IsEmpty => Summary == null && Remarks == null && Returns == null && Value == null && Params.Count == 0 && Examples.Count == 0;

    public XElement? Param(string name) => Params.FirstOrDefault(p => p.Name == name).Text;
    public XElement? TypeParam(string name) => TypeParams.FirstOrDefault(p => p.Name == name).Text;

    public static DocComment? For(ISymbol? symbol, int depth = 0)
    {
        if (symbol == null || depth > 8) return null;
        string? xml = null;
        try { xml = symbol.GetDocumentationCommentXml(expandIncludes: true); } catch { }
        var parsed = Parse(xml);
        bool inherit = parsed == null || parsed.IsEmpty || (xml?.Contains("<inheritdoc", StringComparison.Ordinal) ?? false);
        if (!inherit) return parsed;
        foreach (var source in InheritSources(symbol))
        {
            var inherited = For(source, depth + 1);
            if (inherited != null && !inherited.IsEmpty) return inherited;
        }
        return parsed;
    }

    private static IEnumerable<ISymbol> InheritSources(ISymbol symbol)
    {
        switch (symbol)
        {
            case IMethodSymbol { OverriddenMethod: { } m }: yield return m; break;
            case IPropertySymbol { OverriddenProperty: { } p }: yield return p; break;
            case IEventSymbol { OverriddenEvent: { } e }: yield return e; break;
            case INamedTypeSymbol { BaseType: { } b } t when t.TypeKind == TypeKind.Class && b.SpecialType != SpecialType.System_Object: yield return b; break;
        }
        if (symbol.ContainingType is { } type && symbol is not INamedTypeSymbol)
            foreach (var iface in type.AllInterfaces)
                foreach (var member in iface.GetMembers(symbol.Name))
                    if (SymbolEqualityComparer.Default.Equals(type.FindImplementationForInterfaceMember(member), symbol))
                        yield return member;
    }

    public static DocComment? Parse(string? xml)
    {
        if (string.IsNullOrWhiteSpace(xml)) return null;
        XElement root;
        try { root = XElement.Parse(xml.TrimStart().StartsWith('<') ? $"<root>{xml}</root>" : $"<root><summary>{WebUtility.HtmlEncode(xml)}</summary></root>", LoadOptions.PreserveWhitespace); }
        catch { return null; }
        // a member's comment comes wrapped in <member name="...">
        var content = root.Element("member") ?? root.Element("doc") ?? root;
        var doc = new DocComment();
        foreach (var e in content.Elements())
        {
            switch (e.Name.LocalName)
            {
                case "summary": doc.Summary = e; break;
                case "remarks": doc.Remarks = e; break;
                case "returns": doc.Returns = e; break;
                case "value": doc.Value = e; break;
                case "param": doc.Params.Add(((string?)e.Attribute("name") ?? "", e)); break;
                case "typeparam": doc.TypeParams.Add(((string?)e.Attribute("name") ?? "", e)); break;
                case "exception": doc.Exceptions.Add(((string?)e.Attribute("cref") ?? "", e)); break;
                case "example": doc.Examples.Add(e); break;
                case "seealso":
                    if ((string?)e.Attribute("cref") is { } cref) doc.SeeAlso.Add(cref);
                    break;
            }
        }
        return doc;
    }

    /// <summary>"M:MultiEngine.World.Get``1(MultiEngine.EntityId)" -> "World.Get".</summary>
    public static string CrefDisplay(string cref)
    {
        string s = cref.Length > 2 && cref[1] == ':' ? cref[2..] : cref;
        bool member = cref.Length > 2 && cref[1] == ':' && cref[0] != 'T' && cref[0] != 'N';
        int paren = s.IndexOf('(');
        if (paren >= 0) s = s[..paren];
        s = Regex.Replace(s, "``?\\d+", "");
        s = s.Replace("#ctor", "ctor");
        var parts = s.Split('.');
        if (parts.Length == 1) return s;
        return member ? $"{parts[^2]}.{parts[^1]}" : parts[^1];
    }
}

/// <summary>Turns the XML of a doc comment into Markdown (hovers) or HTML (the documentation site).</summary>
internal static class DocRender
{
    public static string Markdown(XElement? element)
    {
        if (element == null) return "";
        var sb = new StringBuilder();
        MarkdownNodes(element.Nodes(), sb);
        return Tidy(sb.ToString());
    }

    private static void MarkdownNodes(IEnumerable<XNode> nodes, StringBuilder sb)
    {
        foreach (var node in nodes)
        {
            if (node is XText text)
            {
                sb.Append(Collapse(text.Value));
                continue;
            }
            if (node is not XElement e) continue;
            switch (e.Name.LocalName)
            {
                case "c": sb.Append('`').Append(e.Value.Trim()).Append('`'); break;
                case "code": sb.Append("\n\n```csharp\n").Append(Dedent(e.Value)).Append("\n```\n\n"); break;
                case "para": sb.Append("\n\n"); MarkdownNodes(e.Nodes(), sb); sb.Append("\n\n"); break;
                case "br": sb.Append("  \n"); break;
                case "b": case "strong": sb.Append("**"); MarkdownNodes(e.Nodes(), sb); sb.Append("**"); break;
                case "i": case "em": sb.Append('*'); MarkdownNodes(e.Nodes(), sb); sb.Append('*'); break;
                case "paramref": case "typeparamref": sb.Append('`').Append((string?)e.Attribute("name")).Append('`'); break;
                case "see":
                case "seealso":
                    if ((string?)e.Attribute("langword") is { } word) sb.Append('`').Append(word).Append('`');
                    else if ((string?)e.Attribute("href") is { } href) sb.Append('[').Append(e.Value.Length > 0 ? e.Value : href).Append("](").Append(href).Append(')');
                    else if ((string?)e.Attribute("cref") is { } cref) sb.Append('`').Append(e.Value.Length > 0 ? e.Value : DocComment.CrefDisplay(cref)).Append('`');
                    break;
                case "list":
                    sb.Append("\n\n");
                    foreach (var item in e.Elements("item"))
                    {
                        sb.Append("- ");
                        var term = item.Element("term");
                        var description = item.Element("description");
                        if (term != null)
                        {
                            sb.Append("**");
                            MarkdownNodes(term.Nodes(), sb);
                            sb.Append("**");
                            if (description != null) sb.Append(" — ");
                        }
                        MarkdownNodes((description ?? (term == null ? item : null))?.Nodes() ?? Enumerable.Empty<XNode>(), sb);
                        sb.Append('\n');
                    }
                    sb.Append('\n');
                    break;
                default: MarkdownNodes(e.Nodes(), sb); break;
            }
        }
    }

    public static string Html(XElement? element, Func<string, string?> crefUrl)
    {
        if (element == null) return "";
        var sb = new StringBuilder();
        HtmlNodes(element.Nodes(), sb, crefUrl);
        string html = sb.ToString().Trim();
        // paragraphs: <para> already produced <p>; wrap loose text
        return html.StartsWith("<p>", StringComparison.Ordinal) || html.StartsWith("<pre", StringComparison.Ordinal) || html.StartsWith("<ul", StringComparison.Ordinal)
            ? html : $"<p>{html}</p>";
    }

    private static void HtmlNodes(IEnumerable<XNode> nodes, StringBuilder sb, Func<string, string?> crefUrl)
    {
        foreach (var node in nodes)
        {
            if (node is XText text)
            {
                sb.Append(WebUtility.HtmlEncode(Collapse(text.Value)));
                continue;
            }
            if (node is not XElement e) continue;
            switch (e.Name.LocalName)
            {
                case "c": sb.Append("<code>").Append(WebUtility.HtmlEncode(e.Value.Trim())).Append("</code>"); break;
                case "code": sb.Append("<pre><code class=\"cs\">").Append(WebUtility.HtmlEncode(Dedent(e.Value))).Append("</code></pre>"); break;
                case "para": sb.Append("</p><p>"); HtmlNodes(e.Nodes(), sb, crefUrl); sb.Append("</p><p>"); break;
                case "br": sb.Append("<br>"); break;
                case "b": case "strong": sb.Append("<strong>"); HtmlNodes(e.Nodes(), sb, crefUrl); sb.Append("</strong>"); break;
                case "i": case "em": sb.Append("<em>"); HtmlNodes(e.Nodes(), sb, crefUrl); sb.Append("</em>"); break;
                case "paramref": case "typeparamref": sb.Append("<code class=\"param\">").Append(WebUtility.HtmlEncode((string?)e.Attribute("name"))).Append("</code>"); break;
                case "see":
                case "seealso":
                    if ((string?)e.Attribute("langword") is { } word) sb.Append("<code>").Append(WebUtility.HtmlEncode(word)).Append("</code>");
                    else if ((string?)e.Attribute("href") is { } href)
                        sb.Append("<a href=\"").Append(WebUtility.HtmlEncode(href)).Append("\">").Append(WebUtility.HtmlEncode(e.Value.Length > 0 ? e.Value : href)).Append("</a>");
                    else if ((string?)e.Attribute("cref") is { } cref)
                    {
                        string label = WebUtility.HtmlEncode(e.Value.Length > 0 ? e.Value : DocComment.CrefDisplay(cref));
                        string? url = crefUrl(cref);
                        sb.Append(url != null ? $"<a href=\"{WebUtility.HtmlEncode(url)}\"><code>{label}</code></a>" : $"<code>{label}</code>");
                    }
                    break;
                case "list":
                    sb.Append("</p><ul>");
                    foreach (var item in e.Elements("item"))
                    {
                        sb.Append("<li>");
                        var term = item.Element("term");
                        var description = item.Element("description");
                        if (term != null)
                        {
                            sb.Append("<strong>");
                            HtmlNodes(term.Nodes(), sb, crefUrl);
                            sb.Append("</strong>");
                            if (description != null) sb.Append(" — ");
                        }
                        HtmlNodes((description ?? (term == null ? item : null))?.Nodes() ?? Enumerable.Empty<XNode>(), sb, crefUrl);
                        sb.Append("</li>");
                    }
                    sb.Append("</ul><p>");
                    break;
                default: HtmlNodes(e.Nodes(), sb, crefUrl); break;
            }
        }
    }

    /// <summary>Removes the empty paragraphs the simple &lt;para&gt; handling leaves behind.</summary>
    public static string CleanHtml(string html) =>
        Regex.Replace(Regex.Replace(html, @"<p>\s*</p>", ""), @"<p>\s+", "<p>");

    private static string Collapse(string text) => Regex.Replace(text, @"\s+", " ");

    private static string Tidy(string markdown)
    {
        var lines = markdown.Replace("\r", "").Split('\n').Select(l => l.TrimEnd()).ToList();
        var sb = new StringBuilder();
        bool inCode = false;
        int blank = 0;
        foreach (var raw in lines)
        {
            string line = raw;
            if (line.StartsWith("```", StringComparison.Ordinal)) inCode = !inCode;
            if (!inCode) line = line.TrimStart();
            if (line.Length == 0 && !inCode)
            {
                if (++blank > 1) continue;
            }
            else blank = 0;
            sb.Append(line).Append('\n');
        }
        return sb.ToString().Trim();
    }

    /// <summary>Code from a &lt;code&gt; block without the comment's indentation.</summary>
    public static string Dedent(string code)
    {
        var lines = code.Replace("\r", "").Split('\n').ToList();
        while (lines.Count > 0 && string.IsNullOrWhiteSpace(lines[0])) lines.RemoveAt(0);
        while (lines.Count > 0 && string.IsNullOrWhiteSpace(lines[^1])) lines.RemoveAt(lines.Count - 1);
        int indent = lines.Where(l => l.Trim().Length > 0).Select(l => l.Length - l.TrimStart().Length).DefaultIfEmpty(0).Min();
        return string.Join("\n", lines.Select(l => l.Length >= indent ? l[indent..] : l.TrimStart()));
    }
}
