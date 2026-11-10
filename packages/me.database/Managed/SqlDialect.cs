using System.Data.Common;
using System.Text;

namespace MultiEngine.Data;

/// <summary>SQL type family of a column (and of a value read from the JSON of a record).</summary>
internal enum ColumnKind
{
    Text,
    Integer,
    Real,
    Bool,
}

/// <summary>
/// What differs between the supported databases. Everything is plain ADO.NET; this class only
/// writes the SQL each database understands.
/// </summary>
internal abstract class SqlDialect
{
    public const string DataColumn = "_data";
    public const string SavedColumn = "_saved";
    public const string TablesTable = "_me_tables";
    public const string ValuesTable = "_me_values";

    public abstract string Provider { get; }
    public abstract string DisplayName { get; }

    public static SqlDialect For(string provider) => provider switch
    {
        "sqlite" => new SqliteDialect(),
        "postgres" => new PostgresDialect(),
        "mysql" => new MySqlDialect(),
        _ => throw new NotSupportedException($"unknown database provider '{provider}' (sqlite, postgres, mysql)"),
    };

    public virtual string Quote(string identifier) => "\"" + identifier.Replace("\"", "\"\"") + "\"";

    public abstract string ColumnType(ColumnKind kind, bool keyOrIndexed);
    public abstract string DataType { get; }
    public abstract string BigIntType { get; }
    /// <summary>The SQL that puts a JSON text parameter into the data column.</summary>
    public virtual string DataValue(string parameter) => parameter;

    /// <summary>A member of the record's JSON as a value of the given kind.</summary>
    public abstract string JsonValue(IReadOnlyList<string> path, ColumnKind kind);
    /// <summary>True when the member is missing or null in the JSON.</summary>
    public abstract string JsonIsNull(IReadOnlyList<string> path);

    public virtual string CreateTableSuffix => "";

    public abstract string Upsert(string table, string keyColumn, IReadOnlyList<string> columns, IReadOnlyList<string> values);

    /// <summary>
    /// MySQL's INSERT ... ON DUPLICATE KEY UPDATE fires on any unique index, not only the key, so a
    /// duplicate [Indexed(Unique = true)] value would overwrite another record. There records are
    /// written as UPDATE, then INSERT if no row had the key.
    /// </summary>
    public virtual bool UpdateThenInsert => false;

    public virtual string Limit(int? take, int? skip)
    {
        var sb = new StringBuilder();
        if (take is { } t) sb.Append(" LIMIT ").Append(t);
        if (skip is { } s && s > 0) sb.Append(" OFFSET ").Append(s);
        return sb.ToString();
    }

    public abstract HashSet<string> ExistingColumns(DbConnection connection, string table);
    public abstract void CreateIndex(DbConnection connection, string table, string index, string column, bool unique);
    public abstract string ListTablesSql { get; }
    public abstract string? PrimaryKey(DbConnection connection, string table);
    /// <summary>Column name → SQL type, for typed updates in the editor's browser.</summary>
    public abstract Dictionary<string, string> ColumnTypes(DbConnection connection, string table);
    /// <summary>A text parameter converted to a column's type (only PostgreSQL needs it).</summary>
    public virtual string Cast(string parameter, string? sqlType) => parameter;

    public virtual void OnOpen(DbConnection connection) { }
    public virtual string VersionSql => "SELECT version()";

    /// <summary>Index names are limited to 63/64 characters by PostgreSQL and MySQL.</summary>
    public static string IndexName(string table, string column)
    {
        string name = $"ix_{table}_{column}";
        if (name.Length <= 60) return name;
        uint hash = 2166136261;
        foreach (char c in name) hash = (hash ^ c) * 16777619;
        return name[..51] + "_" + hash.ToString("x8");
    }

    protected static object? Scalar(DbConnection connection, string sql, params (string Name, object? Value)[] parameters)
    {
        using var command = connection.CreateCommand();
        command.CommandText = sql;
        foreach (var (name, value) in parameters) Sql.AddParameter(command, name, value);
        var result = command.ExecuteScalar();
        return result is DBNull ? null : result;
    }

    protected static List<string> Strings(DbConnection connection, string sql, int column, params (string Name, object? Value)[] parameters)
    {
        using var command = connection.CreateCommand();
        command.CommandText = sql;
        foreach (var (name, value) in parameters) Sql.AddParameter(command, name, value);
        using var reader = command.ExecuteReader();
        var list = new List<string>();
        while (reader.Read()) list.Add(Convert.ToString(reader.GetValue(column)) ?? "");
        return list;
    }

    protected static string JsonPathDollar(IReadOnlyList<string> path) => "$." + string.Join(".", path.Select(p => "\"" + p.Replace("\"", "") + "\""));
}

internal sealed class SqliteDialect : SqlDialect
{
    public override string Provider => "sqlite";
    public override string DisplayName => "SQLite";

    public override string ColumnType(ColumnKind kind, bool keyOrIndexed) => kind switch
    {
        ColumnKind.Integer or ColumnKind.Bool => "INTEGER",
        ColumnKind.Real => "REAL",
        _ => "TEXT",
    };

    public override string DataType => "TEXT";
    public override string BigIntType => "INTEGER";

    public override string JsonValue(IReadOnlyList<string> path, ColumnKind kind) => $"json_extract(\"{DataColumn}\", '{JsonPathDollar(path)}')";
    public override string JsonIsNull(IReadOnlyList<string> path) => JsonValue(path, ColumnKind.Text) + " IS NULL";

    public override string Upsert(string table, string keyColumn, IReadOnlyList<string> columns, IReadOnlyList<string> values) =>
        $"INSERT INTO {Quote(table)} ({string.Join(", ", columns.Select(Quote))}) VALUES ({string.Join(", ", values)}) " +
        $"ON CONFLICT ({Quote(keyColumn)}) DO UPDATE SET " +
        string.Join(", ", columns.Where(c => c != keyColumn).Select(c => $"{Quote(c)} = excluded.{Quote(c)}"));

    public override string Limit(int? take, int? skip) =>
        skip is > 0 && take is null ? $" LIMIT -1 OFFSET {skip}" : base.Limit(take, skip);

    public override HashSet<string> ExistingColumns(DbConnection connection, string table) =>
        new(Strings(connection, $"PRAGMA table_info({Quote(table)})", 1), StringComparer.Ordinal);

    public override void CreateIndex(DbConnection connection, string table, string index, string column, bool unique) =>
        Sql.Execute(connection, $"CREATE {(unique ? "UNIQUE " : "")}INDEX IF NOT EXISTS {Quote(index)} ON {Quote(table)} ({Quote(column)})");

    public override string ListTablesSql => "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name";

    public override string? PrimaryKey(DbConnection connection, string table)
    {
        using var command = connection.CreateCommand();
        command.CommandText = $"PRAGMA table_info({Quote(table)})";
        using var reader = command.ExecuteReader();
        string? key = null;
        while (reader.Read())
        {
            if (Convert.ToInt32(reader.GetValue(5)) != 1) continue;
            if (key != null) return null;  // composite keys: not editable row by row
            key = reader.GetString(1);
        }
        return key;
    }

    public override Dictionary<string, string> ColumnTypes(DbConnection connection, string table)
    {
        using var command = connection.CreateCommand();
        command.CommandText = $"PRAGMA table_info({Quote(table)})";
        using var reader = command.ExecuteReader();
        var types = new Dictionary<string, string>(StringComparer.Ordinal);
        while (reader.Read()) types[reader.GetString(1)] = reader.IsDBNull(2) ? "" : reader.GetString(2);
        return types;
    }

    public override void OnOpen(DbConnection connection) => Sql.Execute(connection, "PRAGMA busy_timeout = 5000");
    public override string VersionSql => "SELECT 'SQLite ' || sqlite_version()";
}

internal sealed class PostgresDialect : SqlDialect
{
    public override string Provider => "postgres";
    public override string DisplayName => "PostgreSQL";

    public override string ColumnType(ColumnKind kind, bool keyOrIndexed) => kind switch
    {
        ColumnKind.Integer => "BIGINT",
        ColumnKind.Real => "DOUBLE PRECISION",
        ColumnKind.Bool => "BOOLEAN",
        _ => "TEXT",
    };

    public override string DataType => "JSONB";
    public override string BigIntType => "BIGINT";
    public override string DataValue(string parameter) => $"CAST({parameter} AS jsonb)";

    private static string PgPath(IReadOnlyList<string> path) => "'{" + string.Join(",", path.Select(p => "\"" + p.Replace("\"", "") + "\"")) + "}'";

    public override string JsonValue(IReadOnlyList<string> path, ColumnKind kind)
    {
        string text = $"(\"{DataColumn}\" #>> {PgPath(path)})";
        return kind switch
        {
            ColumnKind.Integer or ColumnKind.Real => $"({text}::numeric)",
            ColumnKind.Bool => $"({text}::boolean)",
            _ => text,
        };
    }

    public override string JsonIsNull(IReadOnlyList<string> path) => $"(\"{DataColumn}\" #>> {PgPath(path)}) IS NULL";

    public override string Upsert(string table, string keyColumn, IReadOnlyList<string> columns, IReadOnlyList<string> values) =>
        $"INSERT INTO {Quote(table)} ({string.Join(", ", columns.Select(Quote))}) VALUES ({string.Join(", ", values)}) " +
        $"ON CONFLICT ({Quote(keyColumn)}) DO UPDATE SET " +
        string.Join(", ", columns.Where(c => c != keyColumn).Select(c => $"{Quote(c)} = EXCLUDED.{Quote(c)}"));

    public override HashSet<string> ExistingColumns(DbConnection connection, string table) =>
        new(Strings(connection, "SELECT column_name FROM information_schema.columns WHERE table_schema = current_schema() AND table_name = @t", 0,
                    ("@t", table)), StringComparer.Ordinal);

    public override void CreateIndex(DbConnection connection, string table, string index, string column, bool unique) =>
        Sql.Execute(connection, $"CREATE {(unique ? "UNIQUE " : "")}INDEX IF NOT EXISTS {Quote(index)} ON {Quote(table)} ({Quote(column)})");

    public override string ListTablesSql =>
        "SELECT table_name FROM information_schema.tables WHERE table_schema = current_schema() AND table_type = 'BASE TABLE' ORDER BY table_name";

    public override string? PrimaryKey(DbConnection connection, string table)
    {
        var keys = Strings(connection,
            "SELECT k.column_name FROM information_schema.table_constraints c " +
            "JOIN information_schema.key_column_usage k ON k.constraint_name = c.constraint_name AND k.table_schema = c.table_schema AND k.table_name = c.table_name " +
            "WHERE c.constraint_type = 'PRIMARY KEY' AND c.table_schema = current_schema() AND c.table_name = @t", 0, ("@t", table));
        return keys.Count == 1 ? keys[0] : null;
    }

    public override Dictionary<string, string> ColumnTypes(DbConnection connection, string table)
    {
        using var command = connection.CreateCommand();
        command.CommandText = "SELECT column_name, data_type FROM information_schema.columns WHERE table_schema = current_schema() AND table_name = @t";
        Sql.AddParameter(command, "@t", table);
        using var reader = command.ExecuteReader();
        var types = new Dictionary<string, string>(StringComparer.Ordinal);
        while (reader.Read()) types[reader.GetString(0)] = reader.GetString(1);
        return types;
    }

    public override string Cast(string parameter, string? sqlType)
    {
        if (string.IsNullOrEmpty(sqlType) || sqlType == "text" || sqlType.StartsWith("character", StringComparison.Ordinal)) return parameter;
        if (sqlType == "USER-DEFINED" || sqlType == "ARRAY") return parameter;
        return $"CAST({parameter} AS {sqlType})";
    }
}

internal sealed class MySqlDialect : SqlDialect
{
    public override string Provider => "mysql";
    public override string DisplayName => "MySQL / MariaDB";

    public override string Quote(string identifier) => "`" + identifier.Replace("`", "``") + "`";
    public override bool UpdateThenInsert => true;

    public override string ColumnType(ColumnKind kind, bool keyOrIndexed) => kind switch
    {
        ColumnKind.Integer => "BIGINT",
        ColumnKind.Real => "DOUBLE",
        ColumnKind.Bool => "TINYINT(1)",
        // indexed text needs a length: 191 characters of utf8mb4 fit every MySQL/MariaDB index limit
        _ => keyOrIndexed ? "VARCHAR(191)" : "TEXT",
    };

    public override string DataType => "JSON";
    public override string BigIntType => "BIGINT";
    public override string CreateTableSuffix => " DEFAULT CHARSET=utf8mb4";

    public override string JsonValue(IReadOnlyList<string> path, ColumnKind kind)
    {
        string extract = $"JSON_EXTRACT(`{DataColumn}`, '{JsonPathDollar(path)}')";
        return kind switch
        {
            ColumnKind.Integer or ColumnKind.Real => $"({extract} + 0)",
            ColumnKind.Bool => $"(JSON_UNQUOTE({extract}) = 'true')",
            _ => $"JSON_UNQUOTE({extract})",
        };
    }

    public override string JsonIsNull(IReadOnlyList<string> path) =>
        $"COALESCE(JSON_TYPE(JSON_EXTRACT(`{DataColumn}`, '{JsonPathDollar(path)}')), 'NULL') = 'NULL'";

    public override string Upsert(string table, string keyColumn, IReadOnlyList<string> columns, IReadOnlyList<string> values) =>
        $"INSERT INTO {Quote(table)} ({string.Join(", ", columns.Select(Quote))}) VALUES ({string.Join(", ", values)}) " +
        "ON DUPLICATE KEY UPDATE " +
        string.Join(", ", columns.Where(c => c != keyColumn).Select(c => $"{Quote(c)} = VALUES({Quote(c)})"));

    public override string Limit(int? take, int? skip) =>
        skip is > 0 && take is null ? $" LIMIT 18446744073709551615 OFFSET {skip}" : base.Limit(take, skip);

    public override HashSet<string> ExistingColumns(DbConnection connection, string table) =>
        new(Strings(connection, "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @t", 0,
                    ("@t", table)), StringComparer.Ordinal);

    public override void CreateIndex(DbConnection connection, string table, string index, string column, bool unique)
    {
        // MySQL has no CREATE INDEX IF NOT EXISTS (MariaDB has): check first
        var count = Convert.ToInt64(Scalar(connection,
            "SELECT COUNT(*) FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @t AND INDEX_NAME = @i",
            ("@t", table), ("@i", index)));
        if (count == 0) Sql.Execute(connection, $"CREATE {(unique ? "UNIQUE " : "")}INDEX {Quote(index)} ON {Quote(table)} ({Quote(column)})");
    }

    public override string ListTablesSql =>
        "SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME";

    public override string? PrimaryKey(DbConnection connection, string table)
    {
        var keys = Strings(connection,
            "SELECT COLUMN_NAME FROM information_schema.KEY_COLUMN_USAGE WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @t AND CONSTRAINT_NAME = 'PRIMARY'",
            0, ("@t", table));
        return keys.Count == 1 ? keys[0] : null;
    }

    public override Dictionary<string, string> ColumnTypes(DbConnection connection, string table)
    {
        using var command = connection.CreateCommand();
        command.CommandText = "SELECT COLUMN_NAME, COLUMN_TYPE FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = @t";
        Sql.AddParameter(command, "@t", table);
        using var reader = command.ExecuteReader();
        var types = new Dictionary<string, string>(StringComparer.Ordinal);
        while (reader.Read()) types[Convert.ToString(reader.GetValue(0))!] = Convert.ToString(reader.GetValue(1)) ?? "";
        return types;
    }

    public override string VersionSql => "SELECT CONCAT(IF(VERSION() LIKE '%MariaDB%', 'MariaDB ', 'MySQL '), VERSION())";
}
