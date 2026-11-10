using System.Collections.Concurrent;
using System.Data.Common;
using System.Globalization;
using System.Reflection;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;

namespace MultiEngine.Data;

internal sealed record IndexColumn(string Column, ColumnKind Kind, bool Unique);

/// <summary>
/// The shape of one table, without any reference to game types (pending writes and the
/// recovery file keep it across hot reloads). A record table is:
///   key column (named after the [Key] member) | _data (the record as JSON) | _saved (unix ms) | one column per [Indexed] member
/// </summary>
internal sealed class TableSchema
{
    public required string Table { get; init; }
    public required string KeyColumn { get; init; }
    public required ColumnKind KeyKind { get; init; }
    public IndexColumn[] Indexes { get; init; } = Array.Empty<IndexColumn>();
    public string? TypeName { get; init; }

    /// <summary>Global values (<see cref="Database.Set{T}"/>): key → JSON.</summary>
    public static readonly TableSchema Values = new() { Table = SqlDialect.ValuesTable, KeyColumn = "key", KeyKind = ColumnKind.Text };

    public JsonObject ToJson() => new()
    {
        ["table"] = Table,
        ["key"] = KeyColumn,
        ["keyKind"] = KeyKind.ToString(),
        ["type"] = TypeName,
        ["indexes"] = new JsonArray(Indexes.Select(i => (JsonNode)new JsonObject
        {
            ["column"] = i.Column,
            ["kind"] = i.Kind.ToString(),
            ["unique"] = i.Unique,
        }).ToArray()),
    };

    public static TableSchema FromJson(JsonObject j) => new()
    {
        Table = j["table"]!.GetValue<string>(),
        KeyColumn = j["key"]!.GetValue<string>(),
        KeyKind = Enum.Parse<ColumnKind>(j["keyKind"]!.GetValue<string>()),
        TypeName = j["type"]?.GetValue<string>(),
        Indexes = (j["indexes"] as JsonArray ?? new JsonArray()).OfType<JsonObject>()
            .Select(i => new IndexColumn(i["column"]!.GetValue<string>(), Enum.Parse<ColumnKind>(i["kind"]!.GetValue<string>()),
                                         i["unique"]?.GetValue<bool>() ?? false)).ToArray(),
    };

    /// <summary>The key as stored (a string or a long) and as a dictionary key.</summary>
    public (object Value, string Text) NormalizeKey(object key) => Normalize(key, KeyKind, Table);

    public static (object Value, string Text) Normalize(object key, ColumnKind kind, string table)
    {
        switch (kind)
        {
            case ColumnKind.Integer:
                try
                {
                    long value = key is string s ? long.Parse(s, CultureInfo.InvariantCulture) : Convert.ToInt64(key, CultureInfo.InvariantCulture);
                    return (value, value.ToString(CultureInfo.InvariantCulture));
                }
                catch (Exception ex) when (ex is FormatException or InvalidCastException or OverflowException)
                {
                    throw new ArgumentException($"table '{table}' has numeric keys; '{key}' is not one", nameof(key));
                }
            default:
                string text = key switch
                {
                    string s => s,
                    Guid g => g.ToString("D"),
                    IFormattable f => f.ToString(null, CultureInfo.InvariantCulture),
                    _ => key.ToString() ?? "",
                };
                return (text, text);
        }
    }
}

/// <summary>A member of a record class as the database sees it.</summary>
internal sealed class RecordMember
{
    public required string Name { get; init; }
    public required Type Type { get; init; }
    public required Func<object, object?> Get { get; init; }
    public Action<object, object?>? Set { get; init; }
    public bool Indexed { get; init; }
    public bool Unique { get; init; }
}

/// <summary>A record class bound to its table (built once per type; dropped on hot reload).</summary>
internal sealed class RecordBinding
{
    public required Type Type { get; init; }
    public required TableSchema Schema { get; init; }
    public required RecordMember Key { get; init; }
    public required RecordMember[] Indexed { get; init; }
    public required Dictionary<string, RecordMember> Members { get; init; }

    private static readonly ConcurrentDictionary<Type, RecordBinding> s_cache = new();

    public static void ClearCache() => s_cache.Clear();

    public static RecordBinding Of(Type type) => s_cache.GetOrAdd(type, Create);

    public object?[] IndexValues(object record)
    {
        var values = new object?[Indexed.Length];
        for (int i = 0; i < Indexed.Length; i++) values[i] = ColumnValue(Indexed[i].Get(record), Schema.Indexes[i].Kind);
        return values;
    }

    /// <summary>A C# value as stored in a column (or compared with JSON) of the given kind.</summary>
    public static object? ColumnValue(object? value, ColumnKind kind)
    {
        if (value is null) return null;
        return kind switch
        {
            ColumnKind.Bool => Convert.ToBoolean(value, CultureInfo.InvariantCulture),
            ColumnKind.Integer => value is Enum ? Convert.ToInt64(value, CultureInfo.InvariantCulture) : Convert.ToInt64(value, CultureInfo.InvariantCulture),
            ColumnKind.Real => Convert.ToDouble(value, CultureInfo.InvariantCulture),
            _ => EngineJson.ScalarText(value),
        };
    }

    public static ColumnKind KindOf(Type type)
    {
        type = Nullable.GetUnderlyingType(type) ?? type;
        if (type == typeof(bool)) return ColumnKind.Bool;
        if (type.IsEnum) return ColumnKind.Text;  // enums are saved by name
        return Type.GetTypeCode(type) switch
        {
            TypeCode.SByte or TypeCode.Byte or TypeCode.Int16 or TypeCode.UInt16 or TypeCode.Int32 or TypeCode.UInt32 or TypeCode.Int64 => ColumnKind.Integer,
            TypeCode.UInt64 => ColumnKind.Real,  // may not fit a signed 64-bit column
            TypeCode.Single or TypeCode.Double or TypeCode.Decimal => ColumnKind.Real,
            _ => ColumnKind.Text,
        };
    }

    private static bool IsSimple(Type type)
    {
        type = Nullable.GetUnderlyingType(type) ?? type;
        return type.IsPrimitive || type.IsEnum || type == typeof(string) || type == typeof(decimal) || type == typeof(Guid) ||
               type == typeof(DateTime) || type == typeof(DateTimeOffset) || type == typeof(TimeSpan) || type == typeof(FixedString64);
    }

    private static RecordBinding Create(Type type)
    {
        if (type.IsValueType) throw new NotSupportedException($"{type.Name}: database records must be classes (or record classes), not structs");
        var members = new Dictionary<string, RecordMember>(StringComparer.Ordinal);
        RecordMember? key = null;
        const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public;
        foreach (var member in type.GetMembers(flags))
        {
            if (member.GetCustomAttribute<JsonIgnoreAttribute>() is { Condition: JsonIgnoreCondition.Always }) continue;
            RecordMember? m = member switch
            {
                FieldInfo f when !f.IsInitOnly || f.GetCustomAttribute<KeyAttribute>() != null => new RecordMember
                {
                    Name = f.Name, Type = f.FieldType, Get = f.GetValue, Set = f.IsInitOnly ? null : f.SetValue,
                    Indexed = f.GetCustomAttribute<IndexedAttribute>() != null, Unique = f.GetCustomAttribute<IndexedAttribute>()?.Unique ?? false,
                },
                FieldInfo f => new RecordMember { Name = f.Name, Type = f.FieldType, Get = f.GetValue },
                PropertyInfo p when p.GetMethod is { IsPublic: true } && p.GetIndexParameters().Length == 0 => new RecordMember
                {
                    Name = p.Name, Type = p.PropertyType, Get = p.GetValue, Set = p.SetMethod is { IsPublic: true } ? p.SetValue : null,
                    Indexed = p.GetCustomAttribute<IndexedAttribute>() != null, Unique = p.GetCustomAttribute<IndexedAttribute>()?.Unique ?? false,
                },
                _ => null,
            };
            if (m is null) continue;
            members[m.Name] = m;
            if (member.GetCustomAttribute<KeyAttribute>() != null)
            {
                if (key != null) throw new NotSupportedException($"{type.Name}: more than one [Key] member ({key.Name}, {m.Name})");
                key = m;
            }
        }
        key ??= members.GetValueOrDefault("Id");
        if (key is null)
            throw new NotSupportedException($"{type.Name} has no key: mark the member that identifies a record with [Key] (or name it Id)");

        var keyType = Nullable.GetUnderlyingType(key.Type) ?? key.Type;
        ColumnKind keyKind;
        if (keyType == typeof(string) || keyType == typeof(Guid)) keyKind = ColumnKind.Text;
        else if (keyType == typeof(int) || keyType == typeof(long) || keyType == typeof(short) || keyType == typeof(uint)) keyKind = ColumnKind.Integer;
        else throw new NotSupportedException($"{type.Name}.{key.Name}: keys must be string, Guid, int or long (not {keyType.Name})");

        var indexed = members.Values.Where(m => m.Indexed && m != key).OrderBy(m => m.Name, StringComparer.Ordinal).ToArray();
        foreach (var m in indexed)
            if (!IsSimple(m.Type))
                throw new NotSupportedException($"{type.Name}.{m.Name}: [Indexed] works on numbers, bool, string, enum, Guid and DateTime members (not {m.Type.Name})");
        foreach (var reserved in new[] { SqlDialect.DataColumn, SqlDialect.SavedColumn })
            if (members.ContainsKey(reserved)) throw new NotSupportedException($"{type.Name}: '{reserved}' is a reserved column name");

        string table = type.GetCustomAttribute<PersistentAttribute>()?.Table ?? type.Name;
        if (table.Length == 0 || table.Length > 60 || !table.All(c => char.IsLetterOrDigit(c) || c == '_'))
            throw new NotSupportedException($"{type.Name}: table name '{table}' must be 1-60 letters, digits or underscores");
        if (table.StartsWith("_me_", StringComparison.Ordinal)) throw new NotSupportedException($"{type.Name}: table names starting with _me_ are reserved");

        return new RecordBinding
        {
            Type = type,
            Key = key,
            Indexed = indexed,
            Members = members,
            Schema = new TableSchema
            {
                Table = table,
                KeyColumn = key.Name,
                KeyKind = keyKind,
                TypeName = type.FullName,
                Indexes = indexed.Select(m => new IndexColumn(m.Name, KindOf(m.Type), m.Unique)).ToArray(),
            },
        };
    }
}

/// <summary>Small ADO.NET helpers.</summary>
internal static class Sql
{
    public static void AddParameter(DbCommand command, string name, object? value)
    {
        var p = command.CreateParameter();
        p.ParameterName = name;
        p.Value = value ?? DBNull.Value;
        command.Parameters.Add(p);
    }

    public static int Execute(DbConnection connection, string sql, DbTransaction? transaction = null)
    {
        using var command = connection.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = sql;
        return command.ExecuteNonQuery();
    }
}
