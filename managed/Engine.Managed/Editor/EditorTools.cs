using System.Numerics;
using System.Reflection;
using System.Text.Json;
using System.Text.Json.Nodes;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine.Editor;

/// <summary>Which world an <see cref="EditorToolAttribute"/> method runs in.</summary>
public enum ToolWorld
{
    /// <summary>No world: the tool works with files, data or services of its own (default).</summary>
    None,
    /// <summary>The play mode server world: <see cref="CurrentWorld"/> is the server while the method runs.
    /// The call fails when play mode is not running.</summary>
    Server,
    /// <summary>A play mode client world (argument <c>client</c>, default 0): <see cref="CurrentWorld"/> is that client.</summary>
    Client,
}

/// <summary>
/// Makes a public static method a tool that AI assistants (Claude, Cursor, ...) and other programs can
/// call through the editor's MCP server, next to the editor's own tools (Window > AI Assistants (MCP)).
/// Works in the game's scripts and in packages' C# assemblies; the list is refreshed after every
/// script build.
/// </summary>
/// <remarks>
/// Parameters become the tool's arguments (by name): <c>string</c>, <c>bool</c>, integers,
/// <c>float</c>/<c>double</c>, enums (by name), <see cref="EntityId"/>, <see cref="Vector3"/>
/// (<c>[x, y, z]</c>), arrays of those, and any other type System.Text.Json can read. Parameters
/// with a default value are optional. Describe them with <see cref="ToolParameterAttribute"/>.
/// The return value is the answer: a string as text, anything else as JSON, <c>void</c> = "Done.".
/// An exception becomes an error the assistant reads, so say what went wrong.
/// The method runs on the editor's main thread between frames.
/// </remarks>
/// <example>
/// <code>
/// public static class DebugTools
/// {
///     [EditorTool("game_spawn_wave", "Spawns a wave of enemies around the first player (play mode, server).",
///                 World = ToolWorld.Server)]
///     public static string SpawnWave([ToolParameter("How many enemies")] int count = 5)
///     {
///         var waves = CurrentWorld.Service&lt;WaveState&gt;();
///         waves.Spawn(count);
///         return $"Spawned {count} enemies.";
///     }
/// }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Method, AllowMultiple = false)]
public sealed class EditorToolAttribute : Attribute
{
    /// <summary>Declares a tool.</summary>
    /// <param name="name">Unique name: letters, digits, '_' and '-', at most 64, with a prefix for the area ("game_", "inventory_").</param>
    /// <param name="description">What it does, for an AI that knows nothing about the game: units, the result, when to use it.</param>
    public EditorToolAttribute(string name, string description)
    {
        Name = name;
        Description = description;
    }

    /// <summary>The tool's name.</summary>
    public string Name { get; }
    /// <summary>What the tool does.</summary>
    public string Description { get; }
    /// <summary>A short title for people (default: the name).</summary>
    public string? Title { get; set; }
    /// <summary>The tool changes nothing (clients may run it without asking; it stays available in read-only mode).</summary>
    public bool ReadOnly { get; set; }
    /// <summary>The tool may delete or overwrite data.</summary>
    public bool Destructive { get; set; }
    /// <summary>Which world the method runs in (default: none).</summary>
    public ToolWorld World { get; set; }
}

/// <summary>Describes a parameter of an <see cref="EditorToolAttribute"/> method for the AI.</summary>
[AttributeUsage(AttributeTargets.Parameter)]
public sealed class ToolParameterAttribute : Attribute
{
    /// <summary>Describes the parameter.</summary>
    /// <param name="description">What the value means (units, allowed values).</param>
    public ToolParameterAttribute(string description) => Description = description;

    /// <summary>What the value means.</summary>
    public string Description { get; }
}

/// <summary>The [EditorTool] methods of the game and the enabled packages, listed and called for the editor
/// (package request "me.editor.tools").</summary>
internal static class EditorTools
{
    public const string RequestId = "me.editor.tools";

    private sealed record Tool(MethodInfo Method, EditorToolAttribute Info);

    private static Dictionary<string, Tool> s_tools = new(StringComparer.Ordinal);

    private static readonly JsonSerializerOptions s_json = new()
    {
        IncludeFields = true,
        PropertyNameCaseInsensitive = true,
        WriteIndented = false,
    };

    public static void TypesLoaded(IReadOnlyList<Type> types)
    {
        var tools = new Dictionary<string, Tool>(StringComparer.Ordinal);
        foreach (var type in types)
        {
            MethodInfo[] methods;
            try { methods = type.GetMethods(BindingFlags.Public | BindingFlags.Static | BindingFlags.DeclaredOnly); }
            catch { continue; }
            foreach (var method in methods)
            {
                var info = method.GetCustomAttribute<EditorToolAttribute>();
                if (info is null) continue;
                if (method.IsGenericMethodDefinition)
                {
                    Log.Error($"[EditorTool] {type.FullName}.{method.Name}: a tool cannot be generic");
                    continue;
                }
                if (!tools.TryAdd(info.Name, new Tool(method, info)))
                    Log.Error($"[EditorTool] '{info.Name}' is declared twice ({type.FullName}.{method.Name})");
            }
        }
        s_tools = tools;
    }

    public static void TypesUnloading() => s_tools = new(StringComparer.Ordinal);

    public static string Handle(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            string op = root.TryGetProperty("op", out var o) ? o.GetString() ?? "" : "";
            return op switch
            {
                "list" => List(),
                "call" => Call(root.GetProperty("name").GetString() ?? "",
                               root.TryGetProperty("arguments", out var a) && a.ValueKind == JsonValueKind.Object ? a : default),
                _ => Error($"unknown op '{op}'"),
            };
        }
        catch (Exception ex) { return Error(ex.Message); }
    }

    private static string Error(string message) => new JsonObject { ["ok"] = false, ["error"] = message }.ToJsonString();

    private static string List()
    {
        var list = new JsonArray();
        foreach (var tool in s_tools.Values.OrderBy(t => t.Info.Name, StringComparer.Ordinal))
        {
            list.Add(new JsonObject
            {
                ["name"] = tool.Info.Name,
                ["title"] = tool.Info.Title ?? tool.Info.Name,
                ["description"] = tool.Info.Description,
                ["readOnly"] = tool.Info.ReadOnly,
                ["destructive"] = tool.Info.Destructive,
                ["assembly"] = tool.Method.DeclaringType?.Assembly.GetName().Name ?? "csharp",
                ["inputSchema"] = Schema(tool),
            });
        }
        return new JsonObject { ["ok"] = true, ["tools"] = list }.ToJsonString();
    }

    // ---- schemas

    private static JsonObject Schema(Tool tool)
    {
        var properties = new JsonObject();
        var required = new JsonArray();
        if (tool.Info.World == ToolWorld.Client)
            properties["client"] = new JsonObject { ["type"] = "integer", ["description"] = "Which play mode client (default 0)" };
        foreach (var p in tool.Method.GetParameters())
        {
            if (p.Name is null) continue;
            var schema = TypeSchema(p.ParameterType);
            string description = p.GetCustomAttribute<ToolParameterAttribute>()?.Description ?? "";
            if (p.HasDefaultValue && p.DefaultValue is not null)
                description += (description.Length > 0 ? " " : "") + $"(default: {p.DefaultValue})";
            if (description.Length > 0) schema["description"] = description;
            properties[p.Name] = schema;
            if (!p.HasDefaultValue) required.Add(p.Name);
        }
        var result = new JsonObject { ["type"] = "object", ["properties"] = properties };
        if (required.Count > 0) result["required"] = required;
        return result;
    }

    private static JsonObject TypeSchema(Type t)
    {
        t = Nullable.GetUnderlyingType(t) ?? t;
        if (t == typeof(string)) return new() { ["type"] = "string" };
        if (t == typeof(bool)) return new() { ["type"] = "boolean" };
        if (t == typeof(int) || t == typeof(long) || t == typeof(short) || t == typeof(byte) || t == typeof(uint) ||
            t == typeof(ulong) || t == typeof(ushort) || t == typeof(sbyte) || t == typeof(EntityId))
            return new() { ["type"] = "integer" };
        if (t == typeof(float) || t == typeof(double) || t == typeof(decimal)) return new() { ["type"] = "number" };
        if (t == typeof(Vector3))
            return new() { ["type"] = "array", ["items"] = new JsonObject { ["type"] = "number" }, ["minItems"] = 3, ["maxItems"] = 3 };
        if (t.IsEnum)
            return new() { ["type"] = "string", ["enum"] = new JsonArray(Enum.GetNames(t).Select(n => (JsonNode?)n).ToArray()) };
        if (t.IsArray) return new() { ["type"] = "array", ["items"] = TypeSchema(t.GetElementType()!) };
        if (t.IsGenericType && t.GetGenericTypeDefinition() == typeof(List<>))
            return new() { ["type"] = "array", ["items"] = TypeSchema(t.GetGenericArguments()[0]) };
        return new() { ["type"] = "object" };
    }

    // ---- calls

    private static string Call(string name, JsonElement arguments)
    {
        if (!s_tools.TryGetValue(name, out var tool)) return Error($"no C# tool '{name}' (the scripts may have changed: list the tools again)");
        var parameters = tool.Method.GetParameters();
        var values = new object?[parameters.Length];
        for (int i = 0; i < parameters.Length; i++)
        {
            var p = parameters[i];
            if (arguments.ValueKind == JsonValueKind.Object && TryGet(arguments, p.Name!, out var value) && value.ValueKind != JsonValueKind.Null)
            {
                try { values[i] = Convert(value, p.ParameterType); }
                catch (Exception ex) { return Error($"argument '{p.Name}': {ex.Message}"); }
            }
            else if (p.HasDefaultValue) values[i] = p.DefaultValue;
            else return Error($"missing argument '{p.Name}'");
        }

        WorldContext? world = null;
        if (tool.Info.World == ToolWorld.Server)
        {
            world = Bootstrap.FindWorld(w => w is ServerContext);
            if (world is null) return Error("this tool works in play mode: start it first (play_start)");
        }
        else if (tool.Info.World == ToolWorld.Client)
        {
            int index = arguments.ValueKind == JsonValueKind.Object && TryGet(arguments, "client", out var c) && c.ValueKind == JsonValueKind.Number ? c.GetInt32() : 0;
            world = Bootstrap.FindWorld(w => w is ClientContext cc && cc.Index == index);
            if (world is null) return Error($"play mode has no client {index} (start it with play_start)");
        }

        object? result;
        try
        {
            using var scope = WorldContext.Enter(world);
            result = tool.Method.Invoke(null, values);
        }
        catch (TargetInvocationException ex) when (ex.InnerException is not null)
        {
            return Error(ex.InnerException.Message);
        }

        if (tool.Method.ReturnType == typeof(void) || result is null) return new JsonObject { ["ok"] = true, ["text"] = "Done." }.ToJsonString();
        if (result is string text) return new JsonObject { ["ok"] = true, ["text"] = text }.ToJsonString();
        var node = JsonSerializer.SerializeToNode(result, result.GetType(), s_json);
        if (node is JsonObject) return new JsonObject { ["ok"] = true, ["json"] = node }.ToJsonString();
        return new JsonObject { ["ok"] = true, ["text"] = node?.ToJsonString() ?? "null" }.ToJsonString();
    }

    private static bool TryGet(JsonElement obj, string name, out JsonElement value)
    {
        if (obj.TryGetProperty(name, out value)) return true;
        foreach (var p in obj.EnumerateObject())
            if (string.Equals(p.Name, name, StringComparison.OrdinalIgnoreCase))
            {
                value = p.Value;
                return true;
            }
        return false;
    }

    private static object? Convert(JsonElement v, Type t)
    {
        var target = Nullable.GetUnderlyingType(t) ?? t;
        if (target == typeof(EntityId)) return new EntityId(v.GetUInt32());
        if (target == typeof(Vector3))
        {
            if (v.ValueKind == JsonValueKind.Array && v.GetArrayLength() == 3)
                return new Vector3(v[0].GetSingle(), v[1].GetSingle(), v[2].GetSingle());
            if (v.ValueKind == JsonValueKind.Object)
                return new Vector3(Get(v, "x"), Get(v, "y"), Get(v, "z"));
            throw new FormatException("expected [x, y, z]");
        }
        if (target.IsEnum)
        {
            if (v.ValueKind == JsonValueKind.String) return Enum.Parse(target, v.GetString()!, ignoreCase: true);
            return Enum.ToObject(target, v.GetInt64());
        }
        if (target == typeof(string) && v.ValueKind != JsonValueKind.String) return v.GetRawText();
        return JsonSerializer.Deserialize(v.GetRawText(), t, s_json);

        static float Get(JsonElement o, string name) => o.TryGetProperty(name, out var e) ? e.GetSingle() : 0f;
    }
}
