using System.Net;
using System.Text;
using System.Text.RegularExpressions;

namespace MultiEngine.Tools.Docs;

/// <summary>
/// Markdown to HTML for the manual: headings (with anchors), paragraphs, **bold**, *italic*,
/// `code`, fenced code blocks, links and images, lists (nested by indentation), block quotes,
/// tables and rules. Links may point at the API: <c>[World.Get](api:MultiEngine.World.Get)</c>.
/// </summary>
internal sealed class Markdown
{
    private readonly Func<string, string?> _resolveLink;
    public List<(int Level, string Text, string Id)> Headings { get; } = new();

    /// <param name="resolveLink">Rewrites a link target (api:..., *.md); null = leave it.</param>
    public Markdown(Func<string, string?> resolveLink) { _resolveLink = resolveLink; }

    public string ToHtml(string markdown)
    {
        var lines = markdown.Replace("\r\n", "\n").Replace('\t', ' ').Split('\n');
        var html = new StringBuilder();
        int i = 0;
        Blocks(lines, ref i, lines.Length, html);
        return html.ToString();
    }

    private void Blocks(string[] lines, ref int i, int end, StringBuilder html)
    {
        var paragraph = new List<string>();
        void FlushParagraph()
        {
            if (paragraph.Count == 0) return;
            html.Append("<p>").Append(Inline(string.Join("\n", paragraph))).Append("</p>\n");
            paragraph.Clear();
        }

        while (i < end)
        {
            string line = lines[i];
            string trimmed = line.Trim();
            if (trimmed.Length == 0) { FlushParagraph(); i++; continue; }

            // fenced code
            if (trimmed.StartsWith("```", StringComparison.Ordinal))
            {
                FlushParagraph();
                string lang = trimmed[3..].Trim();
                int indent = line.Length - line.TrimStart().Length;
                var code = new StringBuilder();
                i++;
                while (i < end && !lines[i].Trim().StartsWith("```", StringComparison.Ordinal))
                {
                    string l = lines[i];
                    code.Append(l.Length >= indent && l[..indent].Trim().Length == 0 ? l[indent..] : l.TrimStart()).Append('\n');
                    i++;
                }
                i++;
                string cls = lang switch { "csharp" or "cs" or "c#" => "cs", "cpp" or "c++" or "c" => "cpp", "" => "text", _ => WebUtility.HtmlEncode(lang) };
                html.Append($"<pre><code class=\"{cls}\">").Append(WebUtility.HtmlEncode(code.ToString().TrimEnd('\n'))).Append("</code></pre>\n");
                continue;
            }

            // heading
            var heading = Regex.Match(trimmed, @"^(#{1,6})\s+(.*?)(?:\s+#+)?\s*$");
            if (heading.Success)
            {
                FlushParagraph();
                int level = heading.Groups[1].Length;
                string text = heading.Groups[2].Value;
                string id = Slug(text);
                Headings.Add((level, StripMarkup(text), id));
                html.Append($"<h{level} id=\"{id}\">").Append(Inline(text)).Append($"<a class=\"anchor\" href=\"#{id}\">#</a></h{level}>\n");
                i++;
                continue;
            }

            // rule
            if (Regex.IsMatch(trimmed, @"^(\*\s*){3,}$|^(-\s*){3,}$|^(_\s*){3,}$"))
            {
                FlushParagraph();
                html.Append("<hr>\n");
                i++;
                continue;
            }

            // table: a row followed by a |---|---| separator
            if (trimmed.StartsWith('|') && i + 1 < end && Regex.IsMatch(lines[i + 1].Trim(), @"^\|?\s*:?-{2,}:?\s*(\|\s*:?-{2,}:?\s*)*\|?$"))
            {
                FlushParagraph();
                var header = Cells(trimmed);
                var aligns = Cells(lines[i + 1].Trim()).Select(c => c.StartsWith(':') && c.EndsWith(':') ? "center" : c.EndsWith(':') ? "right" : "").ToList();
                html.Append("<div class=\"table\"><table>\n<thead><tr>");
                for (int c = 0; c < header.Count; c++) html.Append(Cell("th", header[c], aligns, c));
                html.Append("</tr></thead>\n<tbody>\n");
                i += 2;
                while (i < end && lines[i].Trim().StartsWith('|'))
                {
                    var row = Cells(lines[i].Trim());
                    html.Append("<tr>");
                    for (int c = 0; c < header.Count; c++) html.Append(Cell("td", c < row.Count ? row[c] : "", aligns, c));
                    html.Append("</tr>\n");
                    i++;
                }
                html.Append("</tbody></table></div>\n");
                continue;
            }

            // block quote
            if (trimmed.StartsWith('>'))
            {
                FlushParagraph();
                var quote = new List<string>();
                while (i < end && lines[i].Trim().StartsWith('>'))
                {
                    string q = lines[i].Trim()[1..];
                    quote.Add(q.StartsWith(' ') ? q[1..] : q);
                    i++;
                }
                var inner = quote.ToArray();
                int j = 0;
                var sb = new StringBuilder();
                Blocks(inner, ref j, inner.Length, sb);
                html.Append("<blockquote>").Append(sb).Append("</blockquote>\n");
                continue;
            }

            // list
            var item = ListItem(line);
            if (item != null && (paragraph.Count == 0 || item.Value.Ordered == false || item.Value.Number == 1))
            {
                FlushParagraph();
                List(lines, ref i, end, html);
                continue;
            }

            paragraph.Add(trimmed);
            i++;
        }
        FlushParagraph();
    }

    private static (bool Ordered, int Indent, int ContentStart, int Number)? ListItem(string line)
    {
        var m = Regex.Match(line, @"^(\s*)([-*+]|(\d+)[.)])\s+");
        if (!m.Success) return null;
        bool ordered = m.Groups[3].Success;
        return (ordered, m.Groups[1].Length, m.Length, ordered ? int.Parse(m.Groups[3].Value) : 0);
    }

    private void List(string[] lines, ref int i, int end, StringBuilder html)
    {
        var first = ListItem(lines[i])!.Value;
        string tag = first.Ordered ? "ol" : "ul";
        html.Append(first.Ordered && first.Number != 1 ? $"<ol start=\"{first.Number}\">\n" : $"<{tag}>\n");
        while (i < end)
        {
            var item = ListItem(lines[i]);
            if (item == null || item.Value.Indent != first.Indent || item.Value.Ordered != first.Ordered) break;
            // the item's lines: its first line, then continuation lines indented deeper
            var content = new List<string> { lines[i][item.Value.ContentStart..] };
            i++;
            while (i < end)
            {
                string l = lines[i];
                if (l.Trim().Length == 0)
                {
                    // a blank line ends the item unless more indented content follows
                    if (i + 1 < end && Indent(lines[i + 1]) > first.Indent && lines[i + 1].Trim().Length > 0) { content.Add(""); i++; continue; }
                    break;
                }
                var next = ListItem(l);
                if (next != null && next.Value.Indent <= first.Indent) break;
                if (next == null && Indent(l) <= first.Indent) break;
                content.Add(l.Length > item.Value.ContentStart && l[..Math.Min(item.Value.ContentStart, l.Length)].Trim().Length == 0 ? l[item.Value.ContentStart..] : l.TrimStart());
                i++;
            }
            html.Append("<li>");
            var inner = content.ToArray();
            if (inner.Length == 1 || !inner.Skip(1).Any(l => l.Trim().Length > 0))
            {
                html.Append(Inline(inner[0].Trim()));
            }
            else
            {
                // first line as text, the rest as blocks (nested lists, code)
                int firstBlock = 1;
                var text = new List<string> { inner[0].Trim() };
                while (firstBlock < inner.Length && inner[firstBlock].Trim().Length > 0 && ListItem(inner[firstBlock]) == null &&
                       !inner[firstBlock].Trim().StartsWith("```", StringComparison.Ordinal))
                    text.Add(inner[firstBlock++].Trim());
                html.Append(Inline(string.Join("\n", text)));
                int j = firstBlock;
                Blocks(inner, ref j, inner.Length, html);
            }
            html.Append("</li>\n");
        }
        html.Append($"</{tag}>\n");
    }

    private static int Indent(string line) => line.Length - line.TrimStart().Length;

    private static List<string> Cells(string row)
    {
        row = row.Trim();
        if (row.StartsWith('|')) row = row[1..];
        if (row.EndsWith('|') && !row.EndsWith("\\|", StringComparison.Ordinal)) row = row[..^1];
        var cells = new List<string>();
        var current = new StringBuilder();
        bool inCode = false;
        for (int k = 0; k < row.Length; k++)
        {
            char c = row[k];
            if (c == '`') inCode = !inCode;
            if (c == '\\' && k + 1 < row.Length && row[k + 1] == '|') { current.Append('|'); k++; continue; }
            if (c == '|' && !inCode) { cells.Add(current.ToString().Trim()); current.Clear(); continue; }
            current.Append(c);
        }
        cells.Add(current.ToString().Trim());
        return cells;
    }

    private string Cell(string tag, string text, List<string> aligns, int column)
    {
        string align = column < aligns.Count && aligns[column].Length > 0 ? $" style=\"text-align:{aligns[column]}\"" : "";
        return $"<{tag}{align}>{Inline(text)}</{tag}>";
    }

    /// <summary>Inline markup of one paragraph.</summary>
    public string Inline(string text)
    {
        // code spans first: their content is literal
        var codes = new List<string>();
        text = Regex.Replace(text, @"(`+)(.+?)\1", m =>
        {
            codes.Add("<code>" + WebUtility.HtmlEncode(m.Groups[2].Value.Trim()) + "</code>");
            return $"\u0001{codes.Count - 1}\u0001";
        });
        text = WebUtility.HtmlEncode(text);
        // images, links
        text = Regex.Replace(text, @"!\[([^\]]*)\]\(([^)\s]+)\)", m => $"<img alt=\"{m.Groups[1].Value}\" src=\"{Link(m.Groups[2].Value)}\">");
        text = Regex.Replace(text, @"\[([^\]]+)\]\(([^)\s]+)\)", m =>
        {
            string href = Link(WebUtility.HtmlDecode(m.Groups[2].Value));
            string external = href.StartsWith("http", StringComparison.Ordinal) ? " target=\"_blank\" rel=\"noopener\"" : "";
            return $"<a href=\"{WebUtility.HtmlEncode(href)}\"{external}>{m.Groups[1].Value}</a>";
        });
        text = Regex.Replace(text, @"(?<![\w*])\*\*(.+?)\*\*(?!\w)", "<strong>$1</strong>");
        text = Regex.Replace(text, @"(?<![\w*])\*(?!\s)(.+?)(?<!\s)\*(?![\w*])", "<em>$1</em>");
        text = Regex.Replace(text, @"(?<![\w_])_(?!\s)(.+?)(?<!\s)_(?![\w_])", "<em>$1</em>");
        text = Regex.Replace(text, @"  \n", "<br>\n");
        text = Regex.Replace(text, "\u0001(\\d+)\u0001", m => codes[int.Parse(m.Groups[1].Value)]);
        return text;
    }

    private string Link(string target) => _resolveLink(target) ?? target;

    public static string Slug(string heading)
    {
        string text = StripMarkup(heading).ToLowerInvariant();
        var sb = new StringBuilder();
        foreach (char c in text.Normalize(NormalizationForm.FormD))
        {
            if (char.GetUnicodeCategory(c) == System.Globalization.UnicodeCategory.NonSpacingMark) continue;
            char ch = c switch
            {
                'ą' => 'a', 'ć' => 'c', 'ę' => 'e', 'ł' => 'l', 'ń' => 'n', 'ó' => 'o', 'ś' => 's', 'ź' => 'z', 'ż' => 'z',
                _ => c,
            };
            if (ch > 127 && char.IsLetter(ch)) continue;  // other accented letters (normalization may be unavailable)
            if (char.IsLetterOrDigit(ch)) sb.Append(ch);
            else if (ch is ' ' or '-' or '_' && sb.Length > 0 && sb[^1] != '-') sb.Append('-');
        }
        return sb.ToString().Trim('-');
    }

    public static string StripMarkup(string text) =>
        Regex.Replace(Regex.Replace(text, @"\[([^\]]+)\]\([^)]*\)", "$1"), @"[`*_]", "");
}
