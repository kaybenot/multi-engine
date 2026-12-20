using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Generators
{
    /// <summary>
    /// Generates the <c>AudioEvents</c> class from the project's audio events (package me.audio): one
    /// <c>AssetRef</c> per <c>Audio/Events/**/*.audioevent</c>, nested classes for subfolders, so game code
    /// writes <c>Audio.PlayOneShot(AudioEvents.Weapons.SwordSwing, position)</c> and a renamed or deleted
    /// event is a compile error, not silence. The ids come from the events' .meta files, which the editor
    /// passes to Game.Shared as AdditionalFiles (Library/Engine.props). An event with labeled parameters,
    /// sections or markers also gets <c>&lt;Name&gt;Music</c>: constants of its labels
    /// (<c>AudioEvents.BattleMusic.State.Combat</c>), sections and markers, for <c>SetParameter</c> and
    /// <c>TransitionTo</c>.
    /// </summary>
    [Generator(LanguageNames.CSharp)]
    public sealed class AudioEventsGenerator : IIncrementalGenerator
    {
        private static readonly Regex Guid = new Regex("\"guid\"\\s*:\\s*\"([0-9a-fA-F]{1,16})\"", RegexOptions.Compiled);

        // the names an event file declares: labeled parameters with their labels, sections, markers
        private static readonly Regex ParameterObject = new Regex("\\{[^{}]*\"kind\"\\s*:\\s*\"labeled\"[^{}]*\\}", RegexOptions.Compiled);
        private static readonly Regex NameField = new Regex("\"name\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"", RegexOptions.Compiled);
        private static readonly Regex LabelsField = new Regex("\"labels\"\\s*:\\s*\\[([^\\]]*)\\]", RegexOptions.Compiled);
        private static readonly Regex Quoted = new Regex("\"((?:[^\"\\\\]|\\\\.)*)\"", RegexOptions.Compiled);

        private static string ArrayOf(string json, string key)
        {
            int at = json.IndexOf("\"" + key + "\"", System.StringComparison.Ordinal);
            if (at < 0) return "";
            int open = json.IndexOf('[', at);
            if (open < 0) return "";
            int depth = 0;
            for (int i = open; i < json.Length; i++)
            {
                if (json[i] == '[') depth++;
                else if (json[i] == ']' && --depth == 0) return json.Substring(open, i - open + 1);
            }
            return "";
        }

        private static Music? ReadMusic(string json)
        {
            var music = new Music();
            foreach (Match p in ParameterObject.Matches(ArrayOf(json, "parameters")))
            {
                var name = NameField.Match(p.Value);
                var labels = LabelsField.Match(p.Value);
                if (!name.Success || !labels.Success) continue;
                var list = new List<string>();
                foreach (Match l in Quoted.Matches(labels.Groups[1].Value)) list.Add(Regex.Unescape(l.Groups[1].Value));
                music.Parameters.Add((Regex.Unescape(name.Groups[1].Value), list));
            }
            foreach (Match s in NameField.Matches(ArrayOf(json, "sections"))) music.Sections.Add(Regex.Unescape(s.Groups[1].Value));
            foreach (Match m in NameField.Matches(ArrayOf(json, "markers"))) music.Markers.Add(Regex.Unescape(m.Groups[1].Value));
            return music.Parameters.Count + music.Sections.Count + music.Markers.Count > 0 ? music : null;
        }

        private sealed class Music
        {
            public readonly List<(string Name, List<string> Labels)> Parameters = new List<(string, List<string>)>();
            public readonly List<string> Sections = new List<string>();
            public readonly List<string> Markers = new List<string>();
            public string Key()
            {
                var sb = new StringBuilder();
                foreach (var p in Parameters) sb.Append(p.Name).Append('=').Append(string.Join(",", p.Labels)).Append(';');
                sb.Append('|').Append(string.Join(",", Sections)).Append('|').Append(string.Join(",", Markers));
                return sb.ToString();
            }
        }

        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            var events = context.AdditionalTextsProvider
                .Where(static f => f.Path.EndsWith(".audioevent.meta", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) =>
                {
                    string path = f.Path.Replace('\\', '/');
                    int at = path.LastIndexOf("/Audio/Events/", System.StringComparison.OrdinalIgnoreCase);
                    if (at < 0) return null;
                    string relative = path.Substring(at + "/Audio/Events/".Length);
                    relative = relative.Substring(0, relative.Length - ".audioevent.meta".Length);
                    var m = Guid.Match(f.GetText(ct)?.ToString() ?? "");
                    if (!m.Success) return null;
                    return new Entry(relative, m.Groups[1].Value.ToLowerInvariant());
                })
                .Where(static e => e != null)
                .Collect();
            // the events' own files: their labels, sections and markers
            var musics = context.AdditionalTextsProvider
                .Where(static f => f.Path.EndsWith(".audioevent", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) =>
                {
                    string path = f.Path.Replace('\\', '/');
                    int at = path.LastIndexOf("/Audio/Events/", System.StringComparison.OrdinalIgnoreCase);
                    if (at < 0) return null;
                    string relative = path.Substring(at + "/Audio/Events/".Length);
                    relative = relative.Substring(0, relative.Length - ".audioevent".Length);
                    var music = ReadMusic(f.GetText(ct)?.ToString() ?? "");
                    return music == null ? null : new MusicEntry(relative, music);
                })
                .Where(static e => e != null)
                .Collect();
            context.RegisterSourceOutput(events.Combine(musics), static (spc, pair) =>
            {
                var entries = pair.Left;
                if (entries.IsDefaultOrEmpty) return;
                var byPath = new Dictionary<string, Music>(System.StringComparer.Ordinal);
                foreach (var m in pair.Right)
                    if (m != null) byPath[m.Path] = m.Music;
                spc.AddSource("AudioEvents.g.cs", Emit(entries.Where(e => e != null).Select(e => e!).OrderBy(e => e.Path, System.StringComparer.Ordinal), byPath));
            });
        }

        private sealed class Entry
        {
            public Entry(string path, string id) { Path = path; Id = id; }
            public string Path { get; }
            public string Id { get; }
            public override bool Equals(object? obj) => obj is Entry e && e.Path == Path && e.Id == Id;
            public override int GetHashCode() => Path.GetHashCode() ^ Id.GetHashCode();
        }

        private sealed class MusicEntry
        {
            public MusicEntry(string path, Music music) { Path = path; Music = music; }
            public string Path { get; }
            public Music Music { get; }
            public override bool Equals(object? obj) => obj is MusicEntry e && e.Path == Path && e.Music.Key() == Music.Key();
            public override int GetHashCode() => Path.GetHashCode() ^ Music.Key().GetHashCode();
        }

        private sealed class Folder
        {
            public readonly SortedDictionary<string, Folder> Folders = new SortedDictionary<string, Folder>(System.StringComparer.Ordinal);
            public readonly List<(string Name, Entry Entry)> Events = new List<(string, Entry)>();
        }

        // "sword swing" -> "SwordSwing", "1-hit" -> "_1Hit"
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

        private static string Emit(IEnumerable<Entry> entries, Dictionary<string, Music> musics)
        {
            var root = new Folder();
            foreach (var e in entries)
            {
                var parts = e.Path.Split('/');
                var folder = root;
                for (int i = 0; i < parts.Length - 1; i++)
                {
                    string key = Identifier(parts[i]);
                    if (!folder.Folders.TryGetValue(key, out var sub)) folder.Folders[key] = sub = new Folder();
                    folder = sub;
                }
                folder.Events.Add((Identifier(parts[parts.Length - 1]), e));
            }
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/> from Audio/Events (package me.audio): do not edit.");
            sb.AppendLine("#nullable enable");
            sb.AppendLine("/// <summary>The project's audio events (Audio/Events), generated from their files: pass them to");
            sb.AppendLine("/// <c>Audio.PlayOneShot</c>, <c>Audio.Start</c> or <c>Audio.Play</c>. Subfolders are nested classes.</summary>");
            WriteFolder(sb, "AudioEvents", root, "", 0, musics);
            return sb.ToString();
        }

        private static string Literal(string s) => "\"" + s.Replace("\\", "\\\\").Replace("\"", "\\\"") + "\"";

        // AudioEvents.<Event>Music: the event's labeled parameters (a class each, with its name and a constant per
        // label), sections and markers
        private static void WriteMusic(StringBuilder sb, string indent, string cls, string path, Music music)
        {
            sb.Append(indent).Append("    /// <summary>Names in Audio/Events/").Append(path).AppendLine(".audioevent: labels, sections, markers.</summary>");
            sb.Append(indent).Append("    public static class ").AppendLine(cls);
            sb.Append(indent).AppendLine("    {");
            var used = new HashSet<string>(System.StringComparer.Ordinal) { cls };
            foreach (var (pname, labels) in music.Parameters)
            {
                string pc = Identifier(pname);
                for (int n = 2; !used.Add(pc); n++) pc = Identifier(pname) + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append(indent).Append("        /// <summary>The labeled parameter ").Append(System.Security.SecurityElement.Escape(pname)).AppendLine(".</summary>");
                sb.Append(indent).Append("        public static class ").AppendLine(pc);
                sb.Append(indent).AppendLine("        {");
                sb.Append(indent).AppendLine("            /// <summary>The parameter's name.</summary>");
                sb.Append(indent).Append("            public const string Name = ").Append(Literal(pname)).AppendLine(";");
                var inner = new HashSet<string>(System.StringComparer.Ordinal) { pc, "Name" };
                foreach (string label in labels)
                {
                    string lc = Identifier(label);
                    for (int n = 2; !inner.Add(lc); n++) lc = Identifier(label) + "_" + n.ToString(CultureInfo.InvariantCulture);
                    sb.Append(indent).Append("            /// <summary>The label ").Append(System.Security.SecurityElement.Escape(label)).AppendLine(".</summary>");
                    sb.Append(indent).Append("            public const string ").Append(lc).Append(" = ").Append(Literal(label)).AppendLine(";");
                }
                sb.Append(indent).AppendLine("        }");
            }
            void Names(string kind, List<string> names)
            {
                if (names.Count == 0) return;
                string kc = kind;
                for (int n = 2; !used.Add(kc); n++) kc = kind + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append(indent).Append("        /// <summary>The event's ").Append(kind.ToLowerInvariant()).AppendLine(" (for TransitionTo).</summary>");
                sb.Append(indent).Append("        public static class ").AppendLine(kc);
                sb.Append(indent).AppendLine("        {");
                var inner = new HashSet<string>(System.StringComparer.Ordinal) { kc };
                foreach (string s in names)
                {
                    string c = Identifier(s);
                    for (int n = 2; !inner.Add(c); n++) c = Identifier(s) + "_" + n.ToString(CultureInfo.InvariantCulture);
                    sb.Append(indent).Append("            /// <summary>").Append(System.Security.SecurityElement.Escape(s)).AppendLine("</summary>");
                    sb.Append(indent).Append("            public const string ").Append(c).Append(" = ").Append(Literal(s)).AppendLine(";");
                }
                sb.Append(indent).AppendLine("        }");
            }
            Names("Sections", music.Sections);
            Names("Markers", music.Markers);
            sb.Append(indent).AppendLine("    }");
        }

        private static void WriteFolder(StringBuilder sb, string name, Folder folder, string path, int depth, Dictionary<string, Music> musics)
        {
            string indent = new string(' ', depth * 4);
            if (depth > 0) sb.Append(indent).AppendLine("/// <summary>Audio/Events/" + path + "</summary>");
            sb.Append(indent).Append("public static partial class ").AppendLine(name);
            sb.Append(indent).AppendLine("{");
            var used = new HashSet<string>(System.StringComparer.Ordinal) { name };
            foreach (var (eventName, e) in folder.Events)
            {
                string field = eventName;
                for (int n = 2; !used.Add(field); n++) field = eventName + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append(indent).Append("    /// <summary>Audio/Events/").Append(e.Path).AppendLine(".audioevent</summary>");
                sb.Append(indent).Append("    public static readonly global::MultiEngine.AssetRef ").Append(field)
                  .Append(" = new global::MultiEngine.AssetRef(0x").Append(e.Id).AppendLine("UL);");
                if (musics.TryGetValue(e.Path, out var music))
                {
                    string cls = field + "Music";
                    for (int n = 2; !used.Add(cls); n++) cls = field + "Music_" + n.ToString(CultureInfo.InvariantCulture);
                    WriteMusic(sb, indent, cls, e.Path, music);
                }
            }
            foreach (var kv in folder.Folders)
            {
                string cls = kv.Key;
                for (int n = 2; !used.Add(cls); n++) cls = kv.Key + "_" + n.ToString(CultureInfo.InvariantCulture);
                WriteFolder(sb, cls, kv.Value, path + kv.Key + "/", depth + 1, musics);
            }
            sb.Append(indent).AppendLine("}");
        }
    }
}
