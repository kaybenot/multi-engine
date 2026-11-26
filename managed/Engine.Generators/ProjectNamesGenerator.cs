using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;

namespace MultiEngine.Generators
{
    /// <summary>
    /// Typed names of the project's input actions and maps, so a renamed or deleted one is a compile error,
    /// not a string that silently matches nothing:
    /// <c>InputActions.Player.Jump</c> (= "Player/Jump", from ProjectSettings/Input.json: pass it to
    /// <c>Input.Action</c>) and <c>MapNames.Dungeon_Crypt</c> (= "Dungeon_Crypt", the names of
    /// Assets/**/*.map files: <c>Maps.Transfer</c>, <c>[OnMaps]</c>) and <c>PhysicsLayers.Player</c> (= the number of
    /// the collision layer named Player, from ProjectSettings/Physics.json). The editor passes these files to
    /// Game.Shared as AdditionalFiles (Library/Engine.props). The string APIs stay as they are.
    /// </summary>
    [Generator(LanguageNames.CSharp)]
    public sealed class ProjectNamesGenerator : IIncrementalGenerator
    {
        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            var input = context.AdditionalTextsProvider
                .Where(static f => Normalize(f.Path).EndsWith("/ProjectSettings/Input.json", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) => f.GetText(ct)?.ToString() ?? "")
                .Collect();
            context.RegisterSourceOutput(input, static (spc, texts) =>
            {
                if (texts.IsDefaultOrEmpty) return;
                var maps = ReadActions(texts[0]);
                if (maps.Count > 0) spc.AddSource("InputActions.g.cs", EmitActions(maps));
            });

            var mapFiles = context.AdditionalTextsProvider
                .Where(static f => f.Path.EndsWith(".map", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, _) => Path.GetFileNameWithoutExtension(f.Path))
                .Collect();
            context.RegisterSourceOutput(mapFiles, static (spc, names) =>
            {
                if (names.IsDefaultOrEmpty) return;
                spc.AddSource("MapNames.g.cs", EmitMaps(names.Distinct().OrderBy(n => n, System.StringComparer.Ordinal)));
            });

            var physics = context.AdditionalTextsProvider
                .Where(static f => Normalize(f.Path).EndsWith("/ProjectSettings/Physics.json", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) => f.GetText(ct)?.ToString() ?? "")
                .Collect();
            context.RegisterSourceOutput(physics, static (spc, texts) =>
            {
                if (texts.IsDefaultOrEmpty) return;
                spc.AddSource("PhysicsLayers.g.cs", EmitLayers(ReadLayers(texts[0])));
            });

            // Timed actions (package me.actions): the tags of action ranges, ActionTags.<Name> = the tag's number.
            var actions = context.AdditionalTextsProvider
                .Where(static f => Normalize(f.Path).EndsWith("/ProjectSettings/Actions.json", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) => f.GetText(ct)?.ToString() ?? "")
                .Collect();
            context.RegisterSourceOutput(actions, static (spc, texts) =>
            {
                if (texts.IsDefaultOrEmpty) return;
                spc.AddSource("ActionTags.g.cs", EmitNamed(ReadNames(texts[0], "tags", null), "ActionTags", "Actions.json",
                    "The project's action tags (Project Settings > Actions), as their numbers for <c>Actions.IsInWindow</c>.", "Tag"));
            });

            // Interactions (package me.interactions): InteractionTypes.<Name> and ProjectileTypes.<Name> (package me.projectiles).
            var interactions = context.AdditionalTextsProvider
                .Where(static f => Normalize(f.Path).EndsWith("/ProjectSettings/Interactions.json", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) => f.GetText(ct)?.ToString() ?? "")
                .Collect();
            context.RegisterSourceOutput(interactions, static (spc, texts) =>
            {
                if (texts.IsDefaultOrEmpty) return;
                spc.AddSource("InteractionTypes.g.cs", EmitNamed(ReadNames(texts[0], "types", "name"), "InteractionTypes", "Interactions.json",
                    "The project's interaction types (Project Settings > Interactions), as their numbers for <c>Interactions.Request</c> and <c>[InteractionResolver]</c>.", "Type"));
                spc.AddSource("ProjectileTypes.g.cs", EmitNamed(ReadNames(texts[0], "projectileTypes", "name"), "ProjectileTypes", "Interactions.json",
                    "The project's kinds of projectiles (Project Settings > Interactions > Projectile types), as their numbers for <c>Projectiles</c>.", "Projectile type"));
            });

            // Navigation (package me.navigation): agent types and areas. Game.Shared always gets them (the
            // defaults when the project has not saved Project Settings > Navigation yet).
            var navigation = context.AdditionalTextsProvider
                .Where(static f => Normalize(f.Path).EndsWith("/ProjectSettings/Navigation.json", System.StringComparison.OrdinalIgnoreCase))
                .Select(static (f, ct) => f.GetText(ct)?.ToString() ?? "")
                .Collect()
                .Combine(context.CompilationProvider.Select(static (c, _) => c.AssemblyName ?? ""));
            context.RegisterSourceOutput(navigation, static (spc, input) =>
            {
                var (texts, assembly) = input;
                if (texts.IsDefaultOrEmpty && assembly != "Game.Shared") return;
                var (agents, areas) = ReadNavigation(texts.IsDefaultOrEmpty ? "" : texts[0]);
                spc.AddSource("NavigationNames.g.cs", EmitNavigation(agents, areas));
            });
        }

        // ---------------------------------------------------------------- navigation

        private static readonly string[] BuiltinAreas = { "Walkable", "NotWalkable", "Water", "Jump" };

        private static (List<string> Agents, List<string> Areas) ReadNavigation(string json)
        {
            var agents = new List<string>();
            var areas = new List<string>(BuiltinAreas);
            object? root = null;
            if (json.Length > 0)
            {
                try { root = new Json(json).Value(); }
                catch (System.FormatException) { root = null; }
            }
            if (root is Dictionary<string, object?> top)
            {
                if (top.TryGetValue("agentTypes", out var a) && a is List<object?> list)
                    foreach (var item in list.OfType<Dictionary<string, object?>>())
                        agents.Add(item.TryGetValue("name", out var n) && n is string s ? s : "");
                if (top.TryGetValue("areas", out var r) && r is List<object?> areaList)
                    for (int i = 0; i < areaList.Count && i < 32; i++)
                    {
                        string name = areaList[i] is Dictionary<string, object?> d && d.TryGetValue("name", out var n) && n is string s ? s : "";
                        if (i < areas.Count) continue;  // built-in names stay
                        areas.Add(name);
                    }
            }
            if (agents.Count == 0) agents.Add("Humanoid");
            return (agents, areas);
        }

        private static string EmitNavigation(List<string> agents, List<string> areas)
        {
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/> from ProjectSettings/Navigation.json: do not edit.");
            sb.AppendLine("/// <summary>The project's navigation agent types (Project Settings > Navigation > Agent types), as their numbers for");
            sb.AppendLine("/// <c>NavAgent.AgentType</c> and the <c>agentType</c> of <c>Navigation</c> queries.</summary>");
            sb.AppendLine("public static partial class NavAgentTypes");
            sb.AppendLine("{");
            Emit(sb, agents, "NavAgentTypes", "Agent type");
            sb.AppendLine("}");
            sb.AppendLine("/// <summary>The project's navigation areas (Project Settings > Navigation > Areas), as their numbers for");
            sb.AppendLine("/// <c>NavModifier.Area</c>, <c>NavLink.Area</c> and <c>NavAreaMask.Of</c>.</summary>");
            sb.AppendLine("public static partial class NavAreas");
            sb.AppendLine("{");
            Emit(sb, areas, "NavAreas", "Area");
            sb.AppendLine("}");
            return sb.ToString();
        }

        private static void Emit(StringBuilder sb, List<string> names, string type, string what)
        {
            var used = new HashSet<string>(System.StringComparer.Ordinal) { type };
            for (int i = 0; i < names.Count; i++)
            {
                if (names[i].Length == 0) continue;
                string field = Identifier(names[i]);
                for (int n = 2; !used.Add(field); n++) field = Identifier(names[i]) + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append("    /// <summary>").Append(what).Append(' ').Append(i.ToString(CultureInfo.InvariantCulture)).Append(", \"").Append(Xml(names[i])).AppendLine("\"</summary>");
                sb.Append("    public const uint ").Append(field).Append(" = ").Append(i.ToString(CultureInfo.InvariantCulture)).AppendLine(";");
            }
        }

        private static string Normalize(string path) => path.Replace('\\', '/');

        // "Jump" -> "Jump", "fire 2" -> "Fire_2", "1st" -> "_1st"
        private static string Identifier(string name)
        {
            var sb = new StringBuilder();
            foreach (char c in name) sb.Append(char.IsLetterOrDigit(c) || c == '_' ? c : '_');
            if (sb.Length == 0 || char.IsDigit(sb[0])) sb.Insert(0, '_');
            if (char.IsLower(sb[0])) sb[0] = char.ToUpper(sb[0], CultureInfo.InvariantCulture);
            return sb.ToString();
        }

        private static string Literal(string s) => "\"" + s.Replace("\\", "\\\\").Replace("\"", "\\\"") + "\"";
        private static string Xml(string s) => s.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;");

        // ---------------------------------------------------------------- input actions

        private static List<(string Map, List<string> Actions)> ReadActions(string json)
        {
            var result = new List<(string, List<string>)>();
            object? root;
            try { root = new Json(json).Value(); }
            catch (System.FormatException) { return result; }
            if (!(root is Dictionary<string, object?> top) || !top.TryGetValue("maps", out var mapsValue) || !(mapsValue is List<object?> maps)) return result;
            foreach (var m in maps.OfType<Dictionary<string, object?>>())
            {
                if (!m.TryGetValue("name", out var mapName) || !(mapName is string name) || name.Length == 0) continue;
                var actions = new List<string>();
                if (m.TryGetValue("actions", out var list) && list is List<object?> items)
                    foreach (var a in items.OfType<Dictionary<string, object?>>())
                        if (a.TryGetValue("name", out var actionName) && actionName is string an && an.Length > 0) actions.Add(an);
                result.Add((name, actions));
            }
            return result;
        }

        private static string EmitActions(List<(string Map, List<string> Actions)> maps)
        {
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/> from ProjectSettings/Input.json: do not edit.");
            sb.AppendLine("/// <summary>The project's input actions (Project Settings > Input), as names for <c>Input.Action</c>:");
            sb.AppendLine("/// <c>Input.Action(InputActions.Player.Jump)</c>. One nested class per action map.</summary>");
            sb.AppendLine("public static partial class InputActions");
            sb.AppendLine("{");
            var usedMaps = new HashSet<string>(System.StringComparer.Ordinal) { "InputActions" };
            foreach (var (map, actions) in maps)
            {
                string cls = Identifier(map);
                for (int n = 2; !usedMaps.Add(cls); n++) cls = Identifier(map) + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append("    /// <summary>The action map ").Append(Xml(map)).AppendLine(".</summary>");
                sb.Append("    public static partial class ").AppendLine(cls);
                sb.AppendLine("    {");
                var used = new HashSet<string>(System.StringComparer.Ordinal) { cls };
                foreach (var action in actions)
                {
                    string field = Identifier(action);
                    for (int n = 2; !used.Add(field); n++) field = Identifier(action) + "_" + n.ToString(CultureInfo.InvariantCulture);
                    sb.Append("        /// <summary>\"").Append(Xml(map)).Append('/').Append(Xml(action)).AppendLine("\"</summary>");
                    sb.Append("        public const string ").Append(field).Append(" = ").Append(Literal(map + "/" + action)).AppendLine(";");
                }
                sb.AppendLine("    }");
            }
            sb.AppendLine("}");
            return sb.ToString();
        }

        // ---------------------------------------------------------------- maps

        private static string EmitMaps(IEnumerable<string> names)
        {
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/> from Assets/**/*.map: do not edit.");
            sb.AppendLine("/// <summary>The project's maps (Assets/**/*.map), as names for <c>Maps.Transfer</c>, <c>[OnMaps]</c> and the like.</summary>");
            sb.AppendLine("public static partial class MapNames");
            sb.AppendLine("{");
            var used = new HashSet<string>(System.StringComparer.Ordinal) { "MapNames" };
            foreach (string name in names)
            {
                string field = Identifier(name);
                for (int n = 2; !used.Add(field); n++) field = Identifier(name) + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append("    /// <summary>\"").Append(Xml(name)).AppendLine("\"</summary>");
                sb.Append("    public const string ").Append(field).Append(" = ").Append(Literal(name)).AppendLine(";");
            }
            sb.AppendLine("}");
            return sb.ToString();
        }

        // ---------------------------------------------------------------- named lists (action tags, interaction types, ...)

        // "<key>": ["a", "b"] or [{"name": "a"}, ...]: the names by number
        private static List<string> ReadNames(string json, string key, string? field)
        {
            var result = new List<string>();
            object? root;
            try { root = new Json(json).Value(); }
            catch (System.FormatException) { return result; }
            if (root is Dictionary<string, object?> top && top.TryGetValue(key, out var value) && value is List<object?> items)
                foreach (var item in items)
                    result.Add(item is string text ? text
                               : item is Dictionary<string, object?> d && field != null && d.TryGetValue(field, out var n) && n is string name ? name
                               : "");
            return result;
        }

        // "window_a" -> "WindowA", "heavy hit" -> "HeavyHit", "2nd" -> "_2nd"
        private static string Pascal(string name)
        {
            var sb = new StringBuilder();
            bool upper = true;
            foreach (char c in name)
            {
                if (!char.IsLetterOrDigit(c)) { upper = true; continue; }
                sb.Append(upper ? char.ToUpper(c, CultureInfo.InvariantCulture) : c);
                upper = false;
            }
            if (sb.Length == 0 || char.IsDigit(sb[0])) sb.Insert(0, '_');
            return sb.ToString();
        }

        private static string EmitNamed(List<string> names, string type, string file, string summary, string what)
        {
            var sb = new StringBuilder();
            sb.Append("// <auto-generated/> from ProjectSettings/").Append(file).AppendLine(": do not edit.");
            sb.Append("/// <summary>").Append(summary).AppendLine("</summary>");
            sb.Append("public static partial class ").AppendLine(type);
            sb.AppendLine("{");
            var used = new HashSet<string>(System.StringComparer.Ordinal) { type };
            for (int i = 0; i < names.Count; i++)
            {
                if (names[i].Length == 0) continue;
                string field = Pascal(names[i]);
                for (int n = 2; !used.Add(field); n++) field = Pascal(names[i]) + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append("    /// <summary>").Append(what).Append(' ').Append(i.ToString(CultureInfo.InvariantCulture)).Append(", \"").Append(Xml(names[i])).AppendLine("\"</summary>");
                sb.Append("    public const int ").Append(field).Append(" = ").Append(i.ToString(CultureInfo.InvariantCulture)).AppendLine(";");
            }
            sb.AppendLine("}");
            return sb.ToString();
        }

        // ---------------------------------------------------------------- collision layers

        // "layers": ["Default", "Player", "", "Enemy"]: the names by number (empty = unused)
        private static List<string> ReadLayers(string json)
        {
            var result = new List<string>();
            object? root;
            try { root = new Json(json).Value(); }
            catch (System.FormatException) { return result; }
            if (root is Dictionary<string, object?> top && top.TryGetValue("layers", out var value) && value is List<object?> names)
                foreach (var name in names) result.Add(name as string ?? "");
            if (result.Count == 0) result.Add("Default");
            return result;
        }

        private static string EmitLayers(List<string> layers)
        {
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/> from ProjectSettings/Physics.json: do not edit.");
            sb.AppendLine("/// <summary>The project's collision layers (Project Settings > Physics > Layers), as their numbers for");
            sb.AppendLine("/// <c>Collider.Layer</c>, <c>CharacterController.Layer</c> and <c>LayerMask.Of</c>.</summary>");
            sb.AppendLine("public static partial class PhysicsLayers");
            sb.AppendLine("{");
            var used = new HashSet<string>(System.StringComparer.Ordinal) { "PhysicsLayers" };
            for (int i = 0; i < layers.Count && i < 32; i++)
            {
                if (layers[i].Length == 0) continue;
                string field = Identifier(layers[i]);
                for (int n = 2; !used.Add(field); n++) field = Identifier(layers[i]) + "_" + n.ToString(CultureInfo.InvariantCulture);
                sb.Append("    /// <summary>Layer ").Append(i.ToString(CultureInfo.InvariantCulture)).Append(", \"").Append(Xml(layers[i])).AppendLine("\"</summary>");
                sb.Append("    public const uint ").Append(field).Append(" = ").Append(i.ToString(CultureInfo.InvariantCulture)).AppendLine(";");
            }
            sb.AppendLine("}");
            return sb.ToString();
        }
        // ---------------------------------------------------------------- a small JSON reader (objects, arrays, strings, the rest as text)

        private sealed class Json
        {
            private readonly string _s;
            private int _i;
            public Json(string s) { _s = s; }

            public object? Value()
            {
                Skip();
                if (_i >= _s.Length) throw new System.FormatException();
                char c = _s[_i];
                if (c == '{')
                {
                    var obj = new Dictionary<string, object?>(System.StringComparer.Ordinal);
                    _i++;
                    Skip();
                    if (Peek() == '}') { _i++; return obj; }
                    while (true)
                    {
                        Skip();
                        string key = String();
                        Skip();
                        Expect(':');
                        obj[key] = Value();
                        Skip();
                        if (Peek() == ',') { _i++; continue; }
                        Expect('}');
                        return obj;
                    }
                }
                if (c == '[')
                {
                    var list = new List<object?>();
                    _i++;
                    Skip();
                    if (Peek() == ']') { _i++; return list; }
                    while (true)
                    {
                        list.Add(Value());
                        Skip();
                        if (Peek() == ',') { _i++; continue; }
                        Expect(']');
                        return list;
                    }
                }
                if (c == '"') return String();
                int start = _i;  // number, true, false, null
                while (_i < _s.Length && ",}] \t\r\n".IndexOf(_s[_i]) < 0) _i++;
                if (_i == start) throw new System.FormatException();
                return _s.Substring(start, _i - start);
            }

            private char Peek() => _i < _s.Length ? _s[_i] : '\0';
            private void Skip() { while (_i < _s.Length && char.IsWhiteSpace(_s[_i])) _i++; }
            private void Expect(char c) { if (Peek() != c) throw new System.FormatException(); _i++; }

            private string String()
            {
                Expect('"');
                var sb = new StringBuilder();
                while (_i < _s.Length && _s[_i] != '"')
                {
                    char c = _s[_i++];
                    if (c != '\\' || _i >= _s.Length) { sb.Append(c); continue; }
                    char e = _s[_i++];
                    if (e == 'u' && _i + 4 <= _s.Length)
                    {
                        sb.Append((char)int.Parse(_s.Substring(_i, 4), NumberStyles.HexNumber, CultureInfo.InvariantCulture));
                        _i += 4;
                    }
                    else sb.Append(e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == 'b' ? '\b' : e == 'f' ? '\f' : e);
                }
                Expect('"');
                return sb.ToString();
            }
        }
    }
}
