using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Generators
{
    /// <summary>
    /// Generates the <c>UiDocuments</c> class from the project's UI documents (package me.ui): for every
    /// <c>Assets/**/*.meui</c> a nested class named after the file with its <c>Asset</c> (an <c>AssetRef</c>,
    /// from the .meta file) and one <c>UiId</c> per named element, so client code writes
    /// <c>Ui.Open(UiDocuments.MainMenu.Asset)</c> and <c>e.Element == UiDocuments.MainMenu.Play</c>, and a renamed
    /// element is a compile error. The editor passes the files to Game.Client as AdditionalFiles
    /// (Library/Engine.props).
    /// </summary>
    [Generator(LanguageNames.CSharp)]
    public sealed class UiDocumentsGenerator : IIncrementalGenerator
    {
        private static readonly Regex Guid = new Regex("\"guid\"\\s*:\\s*\"([0-9a-fA-F]{1,16})\"", RegexOptions.Compiled);

        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            var documents = context.AdditionalTextsProvider
                .Where(static f => f.Path.EndsWith(".meui", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) => new Doc(Normalize(f.Path), ElementNames(f.GetText(ct)?.ToString() ?? "")))
                .Collect();
            var metas = context.AdditionalTextsProvider
                .Where(static f => f.Path.EndsWith(".meui.meta", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) =>
                {
                    var m = Guid.Match(f.GetText(ct)?.ToString() ?? "");
                    string path = Normalize(f.Path);
                    return new Meta(path.Substring(0, path.Length - ".meta".Length), m.Success ? m.Groups[1].Value.ToLowerInvariant() : "");
                })
                .Collect();
            context.RegisterSourceOutput(documents.Combine(metas), static (spc, pair) =>
            {
                var docs = pair.Left;
                if (docs.IsDefaultOrEmpty) return;
                var ids = new Dictionary<string, string>(System.StringComparer.OrdinalIgnoreCase);
                foreach (var m in pair.Right)
                    if (m.Id.Length > 0) ids[m.Path] = m.Id;
                spc.AddSource("UiDocuments.g.cs", Emit(docs.OrderBy(d => d.Path, System.StringComparer.Ordinal), ids));
            });
        }

        private static string Normalize(string path) => path.Replace('\\', '/');

        private sealed class Doc
        {
            public Doc(string path, List<string> names) { Path = path; Names = names; }
            public string Path { get; }
            public List<string> Names { get; }
            public override bool Equals(object? obj) => obj is Doc d && d.Path == Path && d.Names.SequenceEqual(Names);
            public override int GetHashCode() => Path.GetHashCode();
        }

        private sealed class Meta
        {
            public Meta(string path, string id) { Path = path; Id = id; }
            public string Path { get; }
            public string Id { get; }
            public override bool Equals(object? obj) => obj is Meta m && m.Path == Path && m.Id == Id;
            public override int GetHashCode() => Path.GetHashCode() ^ Id.GetHashCode();
        }

        // ---------------------------------------------------------------- reading the document

        // The names of the elements: "name" of "root" and of every element in "children" (other "name" keys -
        // actions' variable names - are not elements).
        private static List<string> ElementNames(string json)
        {
            var names = new List<string>();
            object? doc;
            try
            {
                int i = 0;
                doc = MiniJson.Parse(json, ref i);
            }
            catch (System.FormatException)
            {
                return names;
            }
            if (doc is Dictionary<string, object?> d && d.TryGetValue("root", out var root)) Collect(root, names);
            return names;
        }

        private static void Collect(object? element, List<string> names)
        {
            if (!(element is Dictionary<string, object?> e)) return;
            if (e.TryGetValue("name", out var n) && n is string s && s.Length > 0 && !names.Contains(s)) names.Add(s);
            if (e.TryGetValue("children", out var c) && c is List<object?> list)
                foreach (var child in list) Collect(child, names);
        }

        // Enough JSON for .meui files: objects, arrays, strings, numbers, true / false / null.
        private static class MiniJson
        {
            public static object? Parse(string s, ref int i)
            {
                Skip(s, ref i);
                if (i >= s.Length) throw new System.FormatException();
                char c = s[i];
                if (c == '{')
                {
                    var o = new Dictionary<string, object?>();
                    i++;
                    Skip(s, ref i);
                    if (i < s.Length && s[i] == '}') { i++; return o; }
                    while (true)
                    {
                        Skip(s, ref i);
                        string key = String(s, ref i);
                        Skip(s, ref i);
                        Expect(s, ref i, ':');
                        o[key] = Parse(s, ref i);
                        Skip(s, ref i);
                        if (i < s.Length && s[i] == ',') { i++; continue; }
                        Expect(s, ref i, '}');
                        return o;
                    }
                }
                if (c == '[')
                {
                    var a = new List<object?>();
                    i++;
                    Skip(s, ref i);
                    if (i < s.Length && s[i] == ']') { i++; return a; }
                    while (true)
                    {
                        a.Add(Parse(s, ref i));
                        Skip(s, ref i);
                        if (i < s.Length && s[i] == ',') { i++; continue; }
                        Expect(s, ref i, ']');
                        return a;
                    }
                }
                if (c == '"') return String(s, ref i);
                int start = i;
                while (i < s.Length && ",}] \t\r\n".IndexOf(s[i]) < 0) i++;
                string word = s.Substring(start, i - start);
                if (word == "true") return true;
                if (word == "false") return false;
                if (word == "null") return null;
                if (double.TryParse(word, NumberStyles.Float, CultureInfo.InvariantCulture, out var d)) return d;
                throw new System.FormatException();
            }

            private static void Skip(string s, ref int i)
            {
                while (i < s.Length && char.IsWhiteSpace(s[i])) i++;
            }

            private static void Expect(string s, ref int i, char c)
            {
                if (i >= s.Length || s[i] != c) throw new System.FormatException();
                i++;
            }

            private static string String(string s, ref int i)
            {
                Expect(s, ref i, '"');
                var sb = new StringBuilder();
                while (i < s.Length && s[i] != '"')
                {
                    char c = s[i++];
                    if (c != '\\') { sb.Append(c); continue; }
                    if (i >= s.Length) break;
                    char e = s[i++];
                    switch (e)
                    {
                        case 'n': sb.Append('\n'); break;
                        case 't': sb.Append('\t'); break;
                        case 'r': sb.Append('\r'); break;
                        case 'b': sb.Append('\b'); break;
                        case 'f': sb.Append('\f'); break;
                        case 'u':
                            if (i + 4 <= s.Length && int.TryParse(s.Substring(i, 4), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out int u))
                            {
                                sb.Append((char)u);
                                i += 4;
                            }
                            break;
                        default: sb.Append(e); break;
                    }
                }
                Expect(s, ref i, '"');
                return sb.ToString();
            }
        }

        // ---------------------------------------------------------------- writing

        // "main menu" -> "MainMenu", "1st" -> "_1st"
        private static string Identifier(string name)
        {
            var sb = new StringBuilder();
            bool upper = true;
            foreach (char c in name)
            {
                if (char.IsLetterOrDigit(c) || c == '_')
                {
                    sb.Append(upper ? char.ToUpper(c, CultureInfo.InvariantCulture) : c);
                    upper = false;
                }
                else upper = true;
            }
            if (sb.Length == 0 || char.IsDigit(sb[0])) sb.Insert(0, '_');
            return sb.ToString();
        }

        private static uint Fnv1a(string name)
        {
            uint h = 2166136261u;
            foreach (byte b in Encoding.UTF8.GetBytes(name)) h = (h ^ b) * 16777619u;
            return h;
        }

        private static string Emit(IEnumerable<Doc> docs, Dictionary<string, string> ids)
        {
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/> from Assets/**/*.meui (package me.ui): do not edit.");
            sb.AppendLine("#nullable enable");
            sb.AppendLine("/// <summary>The project's UI documents (.meui), generated from their files: <c>Asset</c> opens one");
            sb.AppendLine("/// (<c>Ui.Open(UiDocuments.MainMenu.Asset)</c>), the other members are its named elements (compare them with");
            sb.AppendLine("/// <c>UiClicked.Element</c>, pass them to <c>Ui.SetText</c>, ...).</summary>");
            sb.AppendLine("public static partial class UiDocuments");
            sb.AppendLine("{");
            var used = new HashSet<string>(System.StringComparer.Ordinal) { "UiDocuments" };
            foreach (var d in docs)
            {
                int slash = d.Path.LastIndexOf('/');
                string file = d.Path.Substring(slash + 1);
                string stem = file.Substring(0, file.Length - ".meui".Length);
                string cls = Identifier(stem);
                for (int n = 2; !used.Add(cls); n++) cls = Identifier(stem) + "_" + n.ToString(CultureInfo.InvariantCulture);
                int at = d.Path.LastIndexOf("/Assets/", System.StringComparison.OrdinalIgnoreCase);
                string shown = at >= 0 ? d.Path.Substring(at + 1) : file;
                sb.Append("    /// <summary>").Append(Escape(shown)).AppendLine("</summary>");
                sb.Append("    public static class ").AppendLine(cls);
                sb.AppendLine("    {");
                var members = new HashSet<string>(System.StringComparer.Ordinal) { cls, "Asset" };
                ids.TryGetValue(d.Path, out var id);
                sb.Append("        /// <summary>The document: <c>Ui.Open(UiDocuments.").Append(cls).AppendLine(".Asset)</c>.</summary>");
                sb.Append("        public static readonly global::MultiEngine.AssetRef Asset = new global::MultiEngine.AssetRef(0x")
                  .Append(string.IsNullOrEmpty(id) ? "0" : id).AppendLine("UL);");
                foreach (var name in d.Names)
                {
                    string field = Identifier(name);
                    for (int n = 2; !members.Add(field); n++) field = Identifier(name) + "_" + n.ToString(CultureInfo.InvariantCulture);
                    sb.Append("        /// <summary>The element \"").Append(Escape(name)).AppendLine("\".</summary>");
                    sb.Append("        public static readonly global::MultiEngine.UiId ").Append(field)
                      .Append(" = new global::MultiEngine.UiId(0x").Append(Fnv1a(name).ToString("x8", CultureInfo.InvariantCulture)).AppendLine("u);");
                }
                sb.AppendLine("    }");
            }
            sb.AppendLine("}");
            return sb.ToString();
        }

        private static string Escape(string s) => s.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;");
    }
}
