using System.Text.Json;
using System.Text.Json.Serialization;

namespace MultiEngine;

/// <summary>
/// How the engine turns game objects into JSON (database records, prefs): public fields and
/// properties by their C# names, enums by name (so reordering an enum does not change saved
/// data), <see cref="FixedString64"/> as a string. Members the JSON does not have keep the
/// value the type gives them (field initializers), unknown members in the JSON are ignored, so
/// adding and removing fields needs no migration.
/// </summary>
internal static class EngineJson
{
    private static JsonSerializerOptions? s_compact;
    private static JsonSerializerOptions? s_indented;

    public static JsonSerializerOptions Compact => s_compact ??= Create(indented: false);
    public static JsonSerializerOptions Indented => s_indented ??= Create(indented: true);

    /// <summary>Hot reload: the options cache metadata of game types, which would keep the old assemblies loaded.</summary>
    public static void Reset()
    {
        s_compact = null;
        s_indented = null;
    }

    private static JsonSerializerOptions Create(bool indented) => new()
    {
        IncludeFields = true,
        WriteIndented = indented,
        NumberHandling = JsonNumberHandling.AllowNamedFloatingPointLiterals,
        Converters = { new JsonStringEnumConverter(), new FixedString64Converter() },
    };

    /// <summary>A value as JSON text without quotes around strings: how text columns store it.</summary>
    public static string ScalarText(object value)
    {
        if (value is string s) return s;
        var json = JsonSerializer.SerializeToElement(value, value.GetType(), Compact);
        return json.ValueKind == JsonValueKind.String ? json.GetString()! : json.GetRawText();
    }

    private sealed class FixedString64Converter : JsonConverter<FixedString64>
    {
        public override FixedString64 Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options) =>
            new(reader.TokenType == JsonTokenType.Null ? null : reader.GetString());

        public override void Write(Utf8JsonWriter writer, FixedString64 value, JsonSerializerOptions options) =>
            writer.WriteStringValue(value.ToString());
    }
}
