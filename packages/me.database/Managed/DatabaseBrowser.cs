using System.Data.Common;
using System.Diagnostics;
using System.Globalization;
using System.Text.Json.Nodes;
using MultiEngine.Runtime;

namespace MultiEngine.Data;

/// <summary>
/// The editor's Database window and the Test buttons of Project Settings → Database. The editor
/// sends one JSON request per action (from a worker thread) and gets one JSON answer; nothing
/// here throws. Every request opens its own connection, so it works while play mode writes.
///
///   { "op": "info" | "tables" | "rows" | "sql" | "update" | "delete" | "clear" | "drop" | "test",
///     "provider": "sqlite", "connection": "...",   (optional: default = the editor profile)
///     ... op arguments }
/// </summary>
internal static class DatabaseBrowser
{
    private const int MaxSqlRows = 1000;

    public static string Handle(string requestJson)
    {
        JsonObject answer;
        try
        {
            var request = JsonNode.Parse(requestJson) as JsonObject ?? throw new FormatException("request is not a JSON object");
            answer = Run(request);
            answer["ok"] = true;
        }
        catch (Exception ex)
        {
            answer = new JsonObject { ["ok"] = false, ["error"] = Message(ex) };
        }
        return answer.ToJsonString();
    }

    private static string Message(Exception ex)
    {
        if (ex is System.Reflection.TargetInvocationException { InnerException: { } inner }) ex = inner;
        return ex.Message;
    }

    private static JsonObject Run(JsonObject request)
    {
        string op = EngineEnvironment.Text(request["op"]) ?? "";
        var config = ConfigOf(request);
        var dialect = SqlDialect.For(config.Provider);
        var factory = DatabaseDrivers.Get(config.Provider);
        using var connection = factory.CreateConnection()!;
        connection.ConnectionString = config.ConnectionString;
        connection.Open();
        dialect.OnOpen(connection);
        string? table = EngineEnvironment.Text(request["table"]);

        switch (op)
        {
            case "test":
            case "info":
                return new JsonObject
                {
                    ["provider"] = config.Provider,
                    ["name"] = dialect.DisplayName,
                    ["connection"] = config.Redacted,
                    ["version"] = Scalar(connection, dialect.VersionSql)?.ToString() ?? "",
                    ["drivers"] = DatabaseDrivers.Versions,
                };
            case "tables":
                return Tables(connection, dialect);
            case "rows":
                return Rows(connection, dialect, Required(table, "table"), request);
            case "sql":
                return RunSql(connection, EngineEnvironment.Text(request["text"]) ?? "", EngineEnvironment.Bool(request["readOnly"]) ?? false);
            case "update":
                return Update(connection, dialect, Required(table, "table"), request);
            case "delete":
            {
                string key = KeyColumn(connection, dialect, Required(table, "table"));
                var types = dialect.ColumnTypes(connection, table!);
                using var command = connection.CreateCommand();
                command.CommandText = $"DELETE FROM {dialect.Quote(table!)} WHERE {dialect.Quote(key)} = {dialect.Cast("@k", types.GetValueOrDefault(key))}";
                Sql.AddParameter(command, "@k", EngineEnvironment.Text(request["keyValue"]));
                return new JsonObject { ["affected"] = command.ExecuteNonQuery() };
            }
            case "clear":
                return new JsonObject { ["affected"] = Sql.Execute(connection, $"DELETE FROM {dialect.Quote(Required(table, "table"))}") };
            case "drop":
                Sql.Execute(connection, $"DROP TABLE {dialect.Quote(Required(table, "table"))}");
                if (table != SqlDialect.TablesTable)
                {
                    try
                    {
                        using var command = connection.CreateCommand();
                        command.CommandText = $"DELETE FROM {dialect.Quote(SqlDialect.TablesTable)} WHERE {dialect.Quote("name")} = @t";
                        Sql.AddParameter(command, "@t", table);
                        command.ExecuteNonQuery();
                    }
                    catch (DbException) { }  // no registry table
                }
                return new JsonObject();
            default:
                throw new NotSupportedException($"unknown request '{op}'");
        }
    }

    private static string Required(string? value, string name) =>
        string.IsNullOrEmpty(value) ? throw new ArgumentException($"'{name}' is missing") : value;

    private static DatabaseConfig ConfigOf(JsonObject request)
    {
        string? provider = EngineEnvironment.Text(request["provider"]);
        string? connection = EngineEnvironment.Text(request["connection"]);
        if (string.IsNullOrWhiteSpace(provider)) return DatabaseConfig.ForThisProcess();
        if (string.IsNullOrWhiteSpace(connection) && provider == "sqlite")
            connection = EngineEnvironment.Text(request["profile"]) == "build" ? DatabaseConfig.DefaultBuildConnection : DatabaseConfig.DefaultEditorConnection;
        return DatabaseConfig.Create(provider!, connection ?? "", EngineEnvironment.Text(request["baseDir"]) is { Length: > 0 } baseDir ? baseDir : DatabaseConfig.BaseDirectory());
    }

    private static object? Scalar(DbConnection connection, string sql)
    {
        using var command = connection.CreateCommand();
        command.CommandText = sql;
        var value = command.ExecuteScalar();
        return value is DBNull ? null : value;
    }

    private static Dictionary<string, TableSchema> Registered(DbConnection connection, SqlDialect d, HashSet<string> tables)
    {
        var map = new Dictionary<string, TableSchema>(StringComparer.Ordinal);
        if (!tables.Contains(SqlDialect.TablesTable)) return map;
        using var command = connection.CreateCommand();
        command.CommandText = $"SELECT {d.Quote("schema")} FROM {d.Quote(SqlDialect.TablesTable)}";
        using var reader = command.ExecuteReader();
        while (reader.Read())
        {
            try
            {
                var schema = TableSchema.FromJson((JsonObject)JsonNode.Parse(reader.GetString(0))!);
                map[schema.Table] = schema;
            }
            catch (Exception ex) when (ex is System.Text.Json.JsonException or InvalidCastException or ArgumentException or NullReferenceException) { }
        }
        return map;
    }

    private static JsonObject Tables(DbConnection connection, SqlDialect d)
    {
        var names = new List<string>();
        using (var command = connection.CreateCommand())
        {
            command.CommandText = d.ListTablesSql;
            using var reader = command.ExecuteReader();
            while (reader.Read()) names.Add(Convert.ToString(reader.GetValue(0)) ?? "");
        }
        var registered = Registered(connection, d, names.ToHashSet(StringComparer.Ordinal));
        var list = new JsonArray();
        foreach (var name in names)
        {
            long? rows = null;
            try { rows = Convert.ToInt64(Scalar(connection, $"SELECT COUNT(*) FROM {d.Quote(name)}"), CultureInfo.InvariantCulture); }
            catch (DbException) { }
            var entry = new JsonObject
            {
                ["name"] = name,
                ["rows"] = rows,
                ["engine"] = name.StartsWith("_me_", StringComparison.Ordinal),
            };
            if (registered.TryGetValue(name, out var schema))
            {
                entry["type"] = schema.TypeName;
                entry["key"] = schema.KeyColumn;
                entry["indexed"] = new JsonArray(schema.Indexes.Select(i => (JsonNode)JsonValue.Create(i.Column)!).ToArray());
            }
            list.Add(entry);
        }
        return new JsonObject { ["tables"] = list };
    }

    private static string KeyColumn(DbConnection connection, SqlDialect d, string table) =>
        d.PrimaryKey(connection, table) ?? throw new InvalidOperationException($"{table} has no single-column primary key, so rows cannot be edited one by one");

    private static JsonObject Rows(DbConnection connection, SqlDialect d, string table, JsonObject request)
    {
        int offset = Math.Max(0, (int)(EngineEnvironment.Number(request["offset"]) ?? 0));
        int limit = Math.Clamp((int)(EngineEnvironment.Number(request["limit"]) ?? 100), 1, 5000);
        string filter = EngineEnvironment.Text(request["where"])?.Trim() ?? "";
        string order = EngineEnvironment.Text(request["order"])?.Trim() ?? "";
        string? key = d.PrimaryKey(connection, table);
        string where = filter.Length > 0 ? " WHERE " + filter : "";
        string orderBy = order.Length > 0 ? " ORDER BY " + order : key != null ? " ORDER BY " + d.Quote(key) : "";

        long total = Convert.ToInt64(Scalar(connection, $"SELECT COUNT(*) FROM {d.Quote(table)}{where}"), CultureInfo.InvariantCulture);
        var result = Read(connection, $"SELECT * FROM {d.Quote(table)}{where}{orderBy}{d.Limit(limit, offset)}", limit);
        result["total"] = total;
        result["key"] = key;
        result["offset"] = offset;
        return result;
    }

    private static JsonObject Read(DbConnection connection, string sql, int maxRows, DbTransaction? transaction = null)
    {
        using var command = connection.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = sql;
        using var reader = command.ExecuteReader();
        return ReadResult(reader, maxRows);
    }

    private static JsonObject ReadResult(DbDataReader reader, int maxRows)
    {
        var columns = new JsonArray();
        for (int i = 0; i < reader.FieldCount; i++) columns.Add(reader.GetName(i));
        var rows = new JsonArray();
        bool truncated = false;
        while (reader.Read())
        {
            if (rows.Count >= maxRows)
            {
                truncated = true;
                break;
            }
            var row = new JsonArray();
            for (int i = 0; i < reader.FieldCount; i++) row.Add(ToJson(reader.IsDBNull(i) ? null : reader.GetValue(i)));
            rows.Add(row);
        }
        return new JsonObject { ["columns"] = columns, ["rows"] = rows, ["truncated"] = truncated };
    }

    private static JsonNode? ToJson(object? value) => value switch
    {
        null => null,
        string s => s,
        bool b => b,
        sbyte or byte or short or ushort or int or uint or long => JsonValue.Create(Convert.ToInt64(value, CultureInfo.InvariantCulture)),
        ulong u => JsonValue.Create(u),
        float or double => double.IsFinite(Convert.ToDouble(value, CultureInfo.InvariantCulture))
            ? JsonValue.Create(Convert.ToDouble(value, CultureInfo.InvariantCulture))
            : Convert.ToString(value, CultureInfo.InvariantCulture),
        decimal m => JsonValue.Create(m),
        byte[] bytes => $"<{bytes.Length} bytes> " + Convert.ToHexString(bytes, 0, Math.Min(bytes.Length, 32)) + (bytes.Length > 32 ? "..." : ""),
        DateTime dt => dt.ToString("O", CultureInfo.InvariantCulture),
        DateTimeOffset dto => dto.ToString("O", CultureInfo.InvariantCulture),
        IFormattable f => f.ToString(null, CultureInfo.InvariantCulture),
        _ => value.ToString(),
    };

    private static JsonObject RunSql(DbConnection connection, string text, bool readOnly)
    {
        if (string.IsNullOrWhiteSpace(text)) throw new ArgumentException("no SQL to run");
        var watch = Stopwatch.StartNew();
        using var transaction = readOnly ? connection.BeginTransaction() : null;
        using var command = connection.CreateCommand();
        command.Transaction = transaction;
        command.CommandText = text;
        JsonObject result;
        using (var reader = command.ExecuteReader())
        {
            result = reader.FieldCount > 0 ? ReadResult(reader, MaxSqlRows) : new JsonObject();
            while (reader.NextResult()) { }
            result["affected"] = reader.RecordsAffected;
        }
        transaction?.Rollback();
        result["ms"] = Math.Round(watch.Elapsed.TotalMilliseconds, 1);
        result["readOnly"] = readOnly;
        return result;
    }

    private static JsonObject Update(DbConnection connection, SqlDialect d, string table, JsonObject request)
    {
        string key = KeyColumn(connection, d, table);
        var values = request["values"] as JsonObject ?? throw new ArgumentException("'values' is missing");
        if (values.Count == 0) return new JsonObject { ["affected"] = 0 };
        var types = d.ColumnTypes(connection, table);
        var registered = Registered(connection, d, new HashSet<string> { SqlDialect.TablesTable }).GetValueOrDefault(table);

        using var command = connection.CreateCommand();
        var sets = new List<string>();
        int n = 0;
        foreach (var (column, node) in values)
        {
            if (!types.ContainsKey(column)) throw new ArgumentException($"{table} has no column '{column}'");
            string? text = node is null ? null : node.GetValueKind() == System.Text.Json.JsonValueKind.String ? node.GetValue<string>() : node.ToJsonString();
            if (column == SqlDialect.DataColumn && text != null)
            {
                try { JsonNode.Parse(text); }
                catch (System.Text.Json.JsonException ex) { throw new ArgumentException($"the record is not valid JSON: {ex.Message}"); }
            }
            string p = "@v" + n++;
            sets.Add($"{d.Quote(column)} = {(text is null ? "NULL" : d.Cast(p, types[column]))}");
            if (text != null) Sql.AddParameter(command, p, text);
        }
        // a record edited by hand: its indexed columns follow its JSON, and it counts as saved now
        if (registered != null && values.ContainsKey(SqlDialect.DataColumn))
        {
            foreach (var index in registered.Indexes)
                if (!values.ContainsKey(index.Column) && types.ContainsKey(index.Column))
                    sets.Add($"{d.Quote(index.Column)} = {d.JsonValue(new[] { index.Column }, index.Kind)}");
            if (types.ContainsKey(SqlDialect.SavedColumn) && !values.ContainsKey(SqlDialect.SavedColumn))
            {
                sets.Add($"{d.Quote(SqlDialect.SavedColumn)} = @saved");
                Sql.AddParameter(command, "@saved", DateTimeOffset.UtcNow.ToUnixTimeMilliseconds());
            }
        }
        command.CommandText = $"UPDATE {d.Quote(table)} SET {string.Join(", ", sets)} WHERE {d.Quote(key)} = {d.Cast("@k", types.GetValueOrDefault(key))}";
        Sql.AddParameter(command, "@k", EngineEnvironment.Text(request["keyValue"]));
        return new JsonObject { ["affected"] = command.ExecuteNonQuery() };
    }
}
