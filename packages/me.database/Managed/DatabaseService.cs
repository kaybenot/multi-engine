using System.Collections.Concurrent;
using System.Data.Common;
using System.Globalization;
using System.Text;
using System.Text.Json.Nodes;
using MultiEngine.Runtime;

namespace MultiEngine.Data;

/// <summary>A save or delete waiting to be written.</summary>
internal sealed class WriteOp
{
    public required TableSchema Schema { get; init; }
    public required object Key { get; init; }
    public required string KeyText { get; init; }
    public string? Json { get; init; }
    public object?[] IndexValues { get; init; } = Array.Empty<object?>();
    public bool Delete { get; init; }
    public long SavedAt { get; init; }
    public long Seq { get; set; }
    public string Id => Schema.Table + "\u0001" + KeyText;
}

/// <summary>
/// One open database (one per server world). Reads run on the thread pool; writes are queued and
/// written by one background thread in batches, one transaction per batch, so a tick never waits
/// for the database and a thousand saves cost one round trip.
///
/// Guarantees:
///   - a load sees every earlier save of the same record, even before it is written (read your writes)
///   - a query sees every earlier save (it waits for them to be written first)
///   - several saves of one record before it is written are written once (the last one)
///   - while the database is unreachable, writes are kept and retried with growing pauses
///   - a write the database refuses (e.g. a duplicate [Indexed(Unique = true)] value) is logged and
///     appended to Saved/Database/rejected.jsonl, and does not block the others
///   - when the world stops, everything is written; if the database is unreachable then, what is
///     left goes to Saved/Database/unsaved-*.json and is written the next time the server starts
/// </summary>
internal sealed class DatabaseService : IDisposable
{
    private const int BatchSize = 500;

    public DatabaseConfig Config { get; }
    public SqlDialect Dialect { get; }

    private readonly DbProviderFactory _factory;
    private readonly object _lock = new();
    private readonly Dictionary<string, WriteOp> _pending = new(StringComparer.Ordinal);
    private readonly List<(long Seq, TaskCompletionSource Tcs)> _waiters = new();
    private readonly List<(long Seq, string File)> _recovery = new();
    private long _seq;
    private readonly AutoResetEvent _wake = new(false);
    private readonly Thread _writer;
    private volatile bool _stopping;
    private long _stopDeadline;
    private bool _disposed;

    private readonly object _ensureLock = new();
    private readonly HashSet<string> _ensured = new(StringComparer.Ordinal);
    private readonly ConcurrentDictionary<string, string> _upsertSql = new(StringComparer.Ordinal);
    private volatile bool _walSet;

    private string? _lastError;
    private long _lastErrorAt;

    public DatabaseService(DatabaseConfig config)
    {
        Config = config;
        Dialect = SqlDialect.For(config.Provider);
        _factory = DatabaseDrivers.Get(config.Provider);
        LoadRecoveryFiles();
        _writer = new Thread(WriterLoop) { IsBackground = true, Name = "Database writer" };
        _writer.Start();
    }

    public static string FilesDir => Path.Combine(EngineEnvironment.SavedDir, "Database");

    public int PendingCount
    {
        get { lock (_lock) return _pending.Count; }
    }

    // ------------------------------------------------------------------ connections and schema

    public DbConnection Open()
    {
        var connection = _factory.CreateConnection() ?? throw new InvalidOperationException("the driver cannot create connections");
        connection.ConnectionString = Config.ConnectionString;
        connection.Open();
        Dialect.OnOpen(connection);
        if (Dialect is SqliteDialect && !_walSet)
        {
            Sql.Execute(connection, "PRAGMA journal_mode = WAL");  // readers (the editor's browser) do not block the writer
            _walSet = true;
        }
        return connection;
    }

    /// <summary>Creates the table, adds missing columns (filled from the saved JSON) and indexes. Once per table shape.</summary>
    public void Ensure(DbConnection connection, TableSchema schema)
    {
        string signature = schema.Table + "|" + schema.KeyColumn + "|" + schema.KeyKind + "|" +
                           string.Join(",", schema.Indexes.Select(i => $"{i.Column}:{i.Kind}:{i.Unique}"));
        lock (_ensureLock)
        {
            if (_ensured.Contains(signature)) return;
            var d = Dialect;
            var columns = new List<string>
            {
                $"{d.Quote(schema.KeyColumn)} {d.ColumnType(schema.KeyKind, true)} NOT NULL PRIMARY KEY",
                $"{d.Quote(SqlDialect.DataColumn)} {d.DataType} NOT NULL",
                $"{d.Quote(SqlDialect.SavedColumn)} {d.BigIntType} NOT NULL",
            };
            columns.AddRange(schema.Indexes.Select(i => $"{d.Quote(i.Column)} {d.ColumnType(i.Kind, true)}"));
            Sql.Execute(connection, $"CREATE TABLE IF NOT EXISTS {d.Quote(schema.Table)} ({string.Join(", ", columns)}){d.CreateTableSuffix}");

            var existing = d.ExistingColumns(connection, schema.Table);
            foreach (var index in schema.Indexes)
            {
                if (existing.Contains(index.Column)) continue;
                Sql.Execute(connection, $"ALTER TABLE {d.Quote(schema.Table)} ADD COLUMN {d.Quote(index.Column)} {d.ColumnType(index.Kind, true)}");
                int filled = Sql.Execute(connection,
                    $"UPDATE {d.Quote(schema.Table)} SET {d.Quote(index.Column)} = {d.JsonValue(new[] { index.Column }, index.Kind)}");
                Log.Info($"database: {schema.Table}.{index.Column} is now indexed ({filled} saved records filled in)");
            }
            foreach (var index in schema.Indexes)
            {
                try { d.CreateIndex(connection, schema.Table, SqlDialect.IndexName(schema.Table, index.Column), index.Column, index.Unique); }
                catch (DbException ex) { Log.Error($"database: cannot create the index on {schema.Table}.{index.Column}: {ex.Message}"); }
            }
            if (schema.TypeName != null) Register(connection, schema);
            _ensured.Add(signature);
        }
    }

    /// <summary>_me_tables: which tables hold records and of which C# type (the editor's browser shows it).</summary>
    private void Register(DbConnection connection, TableSchema schema)
    {
        var d = Dialect;
        Sql.Execute(connection,
            $"CREATE TABLE IF NOT EXISTS {d.Quote(SqlDialect.TablesTable)} ({d.Quote("name")} {d.ColumnType(ColumnKind.Text, true)} NOT NULL PRIMARY KEY, " +
            $"{d.Quote("schema")} {d.ColumnType(ColumnKind.Text, false)} NOT NULL, {d.Quote("updated")} {d.BigIntType} NOT NULL){d.CreateTableSuffix}");
        using var command = connection.CreateCommand();
        command.CommandText = d.Upsert(SqlDialect.TablesTable, "name", new[] { "name", "schema", "updated" }, new[] { "@p0", "@p1", "@p2" });
        Sql.AddParameter(command, "@p0", schema.Table);
        Sql.AddParameter(command, "@p1", schema.ToJson().ToJsonString());
        Sql.AddParameter(command, "@p2", DateTimeOffset.UtcNow.ToUnixTimeMilliseconds());
        command.ExecuteNonQuery();
    }

    private string UpsertSql(TableSchema schema)
    {
        string signature = schema.Table + "|" + schema.KeyColumn + "|" + string.Join(",", schema.Indexes.Select(i => i.Column));
        return _upsertSql.GetOrAdd(signature, _ =>
        {
            var columns = new List<string> { schema.KeyColumn, SqlDialect.DataColumn, SqlDialect.SavedColumn };
            var values = new List<string> { "@k", Dialect.DataValue("@d"), "@s" };
            for (int i = 0; i < schema.Indexes.Length; i++)
            {
                columns.Add(schema.Indexes[i].Column);
                values.Add("@i" + i);
            }
            return Dialect.Upsert(schema.Table, schema.KeyColumn, columns, values);
        });
    }

    // ------------------------------------------------------------------ writes (queued)

    public void Enqueue(WriteOp op)
    {
        bool now;
        lock (_lock)
        {
            if (_disposed) throw new InvalidOperationException("the database is closed (the server world has stopped)");
            op.Seq = ++_seq;
            _pending[op.Id] = op;
            now = Config.FlushInterval <= 0;
        }
        if (now) _wake.Set();
    }

    /// <summary>The newest unwritten state of a record: (true, json) for a save, (true, null) for a delete.</summary>
    public bool TryGetPending(TableSchema schema, string keyText, out string? json)
    {
        lock (_lock)
        {
            if (_pending.TryGetValue(schema.Table + "\u0001" + keyText, out var op))
            {
                json = op.Delete ? null : op.Json;
                return true;
            }
        }
        json = null;
        return false;
    }

    /// <summary>Completes when everything queued before the call is in the database.</summary>
    public Task FlushAsync()
    {
        TaskCompletionSource tcs;
        lock (_lock)
        {
            if (_pending.Count == 0) return Task.CompletedTask;
            if (_disposed) return Task.FromException(new InvalidOperationException("the database is closed"));
            tcs = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            _waiters.Add((_seq, tcs));
        }
        _wake.Set();
        return tcs.Task;
    }

    private void WriterLoop()
    {
        int failures = 0;
        int interval = (int)Math.Round(Config.FlushInterval * 1000);
        while (true)
        {
            if (!_stopping)
            {
                int wait = failures > 0 ? (int)Math.Min(30_000, 500 * Math.Pow(2, Math.Min(failures - 1, 6))) : Math.Max(interval, 10);
                _wake.WaitOne(wait);
            }
            else if (failures > 0)
            {
                if (Environment.TickCount64 > _stopDeadline) return;
                Thread.Sleep(200);
            }

            WriteOp[] batch;
            long upTo;
            lock (_lock)
            {
                batch = _pending.Values.OrderBy(o => o.Seq).ToArray();
                upTo = _seq;
            }
            if (batch.Length == 0)
            {
                Committed(upTo);
                if (_stopping) return;
                continue;
            }

            try
            {
                WriteBatch(batch);
                Done(batch);
                Committed(upTo);
                if (failures > 0) Log.Info($"database: connection restored, {batch.Length} waiting write(s) saved");
                failures = 0;
            }
            catch (Exception ex)  // (any: an exception that left this thread would end the server)
            {
                if (Reachable())
                {
                    // the database works, so some of the writes are wrong: write them one by one, reject the bad ones
                    try
                    {
                        WriteOneByOne(batch);
                        Committed(upTo);
                        failures = 0;
                        continue;
                    }
                    catch (Exception again)
                    {
                        ex = again;
                    }
                }
                failures++;
                int waiting = PendingCount;
                ReportError($"database: cannot write ({ex.Message}); {waiting} write(s) kept and retried");
            }
        }
    }

    private void WriteBatch(IReadOnlyList<WriteOp> batch)
    {
        using var connection = Open();
        foreach (var schema in batch.Select(o => o.Schema).Distinct()) Ensure(connection, schema);
        for (int start = 0; start < batch.Count; start += BatchSize)
        {
            using var transaction = connection.BeginTransaction();
            for (int i = start; i < Math.Min(batch.Count, start + BatchSize); i++) Write(connection, transaction, batch[i]);
            transaction.Commit();
        }
    }

    private void WriteOneByOne(IReadOnlyList<WriteOp> batch)
    {
        DbConnection? connection = null;
        try
        {
            foreach (var op in batch)
            {
                connection ??= Open();
                try
                {
                    Ensure(connection, op.Schema);
                    Write(connection, null, op);
                }
                catch (Exception ex)  // the database's, or the driver's own (a value it cannot send)
                {
                    if (!Reachable()) throw;  // the connection went away: not this write's fault
                    Reject(op, ex.Message);
                    connection.Dispose();  // some drivers cannot go on with it
                    connection = null;
                }
                Done(new[] { op });
            }
        }
        finally
        {
            connection?.Dispose();
        }
    }

    private void Write(DbConnection connection, DbTransaction? transaction, WriteOp op)
    {
        using var command = connection.CreateCommand();
        command.Transaction = transaction;
        var d = Dialect;
        if (op.Delete)
        {
            command.CommandText = $"DELETE FROM {d.Quote(op.Schema.Table)} WHERE {d.Quote(op.Schema.KeyColumn)} = @k";
            Sql.AddParameter(command, "@k", op.Key);
        }
        else
        {
            Sql.AddParameter(command, "@k", op.Key);
            Sql.AddParameter(command, "@d", op.Json);
            Sql.AddParameter(command, "@s", op.SavedAt);
            for (int i = 0; i < op.Schema.Indexes.Length; i++) Sql.AddParameter(command, "@i" + i, i < op.IndexValues.Length ? op.IndexValues[i] : null);
            if (d.UpdateThenInsert)
            {
                var (update, insert) = UpdateInsertSql(op.Schema);
                command.CommandText = update;
                if (command.ExecuteNonQuery() > 0) return;
                command.CommandText = insert;
                try { command.ExecuteNonQuery(); }
                catch (DbException ex) when (ex.Message.Contains("PRIMARY", StringComparison.Ordinal))
                {
                    // the row exists after all (written by another server meanwhile, or unchanged with UseAffectedRows)
                    command.CommandText = update;
                    command.ExecuteNonQuery();
                }
                return;
            }
            command.CommandText = UpsertSql(op.Schema);
        }
        command.ExecuteNonQuery();
    }

    private (string Update, string Insert) UpdateInsertSql(TableSchema schema)
    {
        var d = Dialect;
        var sets = new List<string> { $"{d.Quote(SqlDialect.DataColumn)} = {d.DataValue("@d")}", $"{d.Quote(SqlDialect.SavedColumn)} = @s" };
        var columns = new List<string> { d.Quote(schema.KeyColumn), d.Quote(SqlDialect.DataColumn), d.Quote(SqlDialect.SavedColumn) };
        var values = new List<string> { "@k", d.DataValue("@d"), "@s" };
        for (int i = 0; i < schema.Indexes.Length; i++)
        {
            sets.Add($"{d.Quote(schema.Indexes[i].Column)} = @i{i}");
            columns.Add(d.Quote(schema.Indexes[i].Column));
            values.Add("@i" + i);
        }
        return ($"UPDATE {d.Quote(schema.Table)} SET {string.Join(", ", sets)} WHERE {d.Quote(schema.KeyColumn)} = @k",
                $"INSERT INTO {d.Quote(schema.Table)} ({string.Join(", ", columns)}) VALUES ({string.Join(", ", values)})");
    }

    private bool Reachable()
    {
        try
        {
            using var connection = Open();
            using var command = connection.CreateCommand();
            command.CommandText = "SELECT 1";
            command.ExecuteScalar();
            return true;
        }
        catch (Exception)
        {
            return false;
        }
    }

    /// <summary>Removes written ops from the queue, unless the record was saved again meanwhile.</summary>
    private void Done(IEnumerable<WriteOp> ops)
    {
        lock (_lock)
        {
            foreach (var op in ops)
                if (_pending.TryGetValue(op.Id, out var current) && ReferenceEquals(current, op)) _pending.Remove(op.Id);
        }
    }

    private void Committed(long upTo)
    {
        List<TaskCompletionSource> done = new();
        List<string> files = new();
        lock (_lock)
        {
            for (int i = _waiters.Count - 1; i >= 0; i--)
                if (_waiters[i].Seq <= upTo)
                {
                    done.Add(_waiters[i].Tcs);
                    _waiters.RemoveAt(i);
                }
            for (int i = _recovery.Count - 1; i >= 0; i--)
                if (_recovery[i].Seq <= upTo)
                {
                    files.Add(_recovery[i].File);
                    _recovery.RemoveAt(i);
                }
        }
        foreach (var file in files)
        {
            try
            {
                File.Delete(file);
                Log.Info($"database: writes left over from an earlier run are saved ({Path.GetFileName(file)} removed)");
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
        }
        // last: whoever waited for the save finds the recovery files gone
        foreach (var tcs in done) tcs.TrySetResult();
    }

    private void Reject(WriteOp op, string error)
    {
        error = error.Split('\n')[0].Trim().TrimEnd('.');
        Log.Error($"database: the database refused to save {op.Schema.Table} '{op.KeyText}': {error}. The record is in Saved/Database/rejected.jsonl.");
        try
        {
            Directory.CreateDirectory(FilesDir);
            var line = new JsonObject
            {
                ["time"] = DateTimeOffset.UtcNow.ToString("O", CultureInfo.InvariantCulture),
                ["table"] = op.Schema.Table,
                ["key"] = op.KeyText,
                ["delete"] = op.Delete,
                ["error"] = error,
                ["data"] = op.Json is null ? null : JsonNode.Parse(op.Json),
            };
            File.AppendAllText(Path.Combine(FilesDir, "rejected.jsonl"), line.ToJsonString() + "\n", Encoding.UTF8);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            Log.Error($"database: cannot write rejected.jsonl: {ex.Message}");
        }
    }

    private void ReportError(string message)
    {
        long now = Environment.TickCount64;
        if (message == _lastError && now - _lastErrorAt < 60_000) return;
        _lastError = message;
        _lastErrorAt = now;
        Log.Error(message);
    }

    // ------------------------------------------------------------------ reads

    public Task<T> Read<T>(Func<DbConnection, T> work) => Task.Run(() =>
    {
        using var connection = Open();
        return work(connection);
    });

    public static DbCommand Command(DbConnection connection, string sql, IReadOnlyList<object?>? parameters)
    {
        var command = connection.CreateCommand();
        command.CommandText = sql;
        if (parameters != null)
            for (int i = 0; i < parameters.Count; i++) Sql.AddParameter(command, "@p" + i, parameters[i]);
        return command;
    }

    // ------------------------------------------------------------------ shutdown and recovery

    /// <summary>World stopped: write everything (waiting up to <paramref name="timeout"/> for an unreachable database).</summary>
    public void Close(TimeSpan timeout)
    {
        lock (_lock)
        {
            if (_disposed) return;
            _disposed = true;
        }
        _stopDeadline = Environment.TickCount64 + (long)timeout.TotalMilliseconds;
        _stopping = true;
        _wake.Set();
        _writer.Join(timeout + TimeSpan.FromSeconds(2));

        List<WriteOp> left;
        List<TaskCompletionSource> waiters;
        lock (_lock)
        {
            left = _pending.Values.OrderBy(o => o.Seq).ToList();
            waiters = _waiters.Select(w => w.Tcs).ToList();
            _waiters.Clear();
        }
        if (left.Count == 0)
        {
            foreach (var w in waiters) w.TrySetResult();
            return;
        }
        string file = WriteRecoveryFile(left);
        var error = new InvalidOperationException($"database unreachable: {left.Count} unsaved write(s) kept in {file}");
        foreach (var w in waiters) w.TrySetException(error);
        Log.Error($"database: {left.Count} write(s) could not be saved before the server stopped. They are kept in {file} " +
                  "and are written automatically the next time the server starts with a working database.");
    }

    public void Dispose() => Close(TimeSpan.FromSeconds(Config.ShutdownTimeout));

    private static string WriteRecoveryFile(List<WriteOp> ops)
    {
        var list = new JsonArray();
        foreach (var op in ops)
        {
            var index = new JsonArray(op.IndexValues.Select(v => v switch
            {
                bool b => JsonValue.Create(b),
                long l => JsonValue.Create(l),
                double x => JsonValue.Create(x),
                string s => JsonValue.Create(s),
                _ => (JsonNode?)null,
            }).ToArray());
            list.Add(new JsonObject
            {
                ["schema"] = op.Schema.ToJson(),
                ["key"] = op.KeyText,
                ["delete"] = op.Delete,
                ["data"] = op.Json,
                ["index"] = index,
                ["saved"] = op.SavedAt,
            });
        }
        string file = Path.Combine(FilesDir, $"unsaved-{DateTime.Now:yyyyMMdd-HHmmss-fff}.json");
        try
        {
            AtomicFile.Write(file, new JsonObject { ["writes"] = list }.ToJsonString(EngineJson.Indented));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            Log.Error($"database: cannot keep unsaved writes in {file}: {ex.Message}");
        }
        return file;
    }

    private void LoadRecoveryFiles()
    {
        if (!Directory.Exists(FilesDir)) return;
        foreach (var file in Directory.GetFiles(FilesDir, "unsaved-*.json").OrderBy(f => f, StringComparer.Ordinal))
        {
            try
            {
                var root = JsonNode.Parse(File.ReadAllText(file)) as JsonObject;
                int count = 0;
                foreach (var w in (root?["writes"] as JsonArray ?? new JsonArray()).OfType<JsonObject>())
                {
                    var schema = TableSchema.FromJson((JsonObject)w["schema"]!);
                    var (key, text) = schema.NormalizeKey(w["key"]!.GetValue<string>());
                    var index = (w["index"] as JsonArray ?? new JsonArray()).Select((v, i) => IndexValue(v, schema.Indexes[i].Kind)).ToArray();
                    lock (_lock)
                    {
                        var op = new WriteOp
                        {
                            Schema = schema, Key = key, KeyText = text, Delete = w["delete"]?.GetValue<bool>() ?? false,
                            Json = w["data"]?.GetValue<string>(), IndexValues = index, SavedAt = w["saved"]?.GetValue<long>() ?? 0,
                            Seq = ++_seq,
                        };
                        _pending[op.Id] = op;
                    }
                    count++;
                }
                lock (_lock) _recovery.Add((_seq, file));
                Log.Warn($"database: {count} write(s) left over from an earlier run ({Path.GetFileName(file)}) will be saved now");
            }
            catch (Exception ex) when (ex is IOException or System.Text.Json.JsonException or InvalidOperationException or FormatException or ArgumentException)
            {
                Log.Error($"database: cannot read {file}: {ex.Message}");
            }
        }
    }

    private static object? IndexValue(JsonNode? node, ColumnKind kind) => node is null ? null : kind switch
    {
        ColumnKind.Bool => node.GetValue<bool>(),
        ColumnKind.Integer => node.GetValue<long>(),
        ColumnKind.Real => node.GetValue<double>(),
        _ => node.GetValue<string>(),
    };
}
