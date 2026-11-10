using System.Data.Common;
using System.Linq.Expressions;
using System.Text.Json;
using MultiEngine.Data;

namespace MultiEngine;

/// <summary>
/// Data that lives longer than one server session: player accounts and characters, inventories,
/// guilds, world state. Server systems use it through <see cref="Db"/> (<c>Db.Save(record)</c>; clients
/// never talk to the database). Records are ordinary C# classes; the engine creates tables and
/// columns by itself and writes SQL for you, so you never need to write a query (but can).
/// </summary>
/// <remarks>
/// <para><b>Where the data is.</b> Project Settings → Database. By default play mode uses SQLite: one
/// file in the project (<c>Saved/Database/editor.db</c>), nothing to install. For a live game set
/// the build profile to PostgreSQL or MySQL / MariaDB; the game code does not change. Window →
/// Database in the editor shows the tables and records and can edit them.</para>
/// <para><b>Records.</b> A record is a class with a key (<see cref="KeyAttribute"/>, or a member named
/// <c>Id</c>). It is stored as JSON, so it can hold lists, nested classes, Vector3 and enums, and
/// adding or removing fields needs no migration: missing fields get the class's default values.
/// Members you filter or sort by a lot can be <see cref="IndexedAttribute"/>.</para>
/// <para><b>Saving never blocks.</b> <see cref="Save{T}(T)"/> takes a snapshot of the record and returns
/// at once; a background thread writes the saves in batches (Project Settings → Database → flush
/// interval). A load right after a save already sees it. When the server stops, everything is written.</para>
/// <para><b>Loading is asynchronous.</b> <c>await</c> the methods that return a Task: the code after the
/// <c>await</c> continues on the server's thread at the start of the next tick, so it can use World
/// and Net as usual. If the world stops meanwhile (end of play mode, hot reload), it does not continue.</para>
/// </remarks>
/// <example>
/// <code>
/// // Scripts/Server/PlayerSave.cs
/// [Persistent("players")]
/// public sealed class PlayerSave
/// {
///     [Key] public string Account = "";
///     [Indexed] public string Name = "";
///     public int Level = 1;
///     public Vector3 Position;
///     public List&lt;string&gt; Items = new();
/// }
///
/// // Scripts/Server/PlayerPersistence.cs
/// public sealed class PlayerPersistence : ServerSystem
/// {
///     [Handler]
///     async void OnLogin(Player player, Login msg)
///     {
///         var save = await Db.LoadOrCreateAsync&lt;PlayerSave&gt;(msg.Account);
///         var hero = World.Instantiate(heroPrefab, save.Position);
///         // ... and later, e.g. in OnPlayerDisconnected:
///         Db.Save(save);
///     }
///
///     async void ShowTopPlayers()
///     {
///         var best = await Db.Query&lt;PlayerSave&gt;().Where(p =&gt; p.Level &gt;= 10).OrderByDescending(p =&gt; p.Level).Take(10).ToListAsync();
///     }
/// }
/// </code>
/// </example>
public sealed class Database : IDisposable
{
    private readonly object _lock = new();
    private DatabaseService? _service;
    private bool _closed;

    internal Database() { }

    internal DatabaseService Service
    {
        get
        {
            lock (_lock)
            {
                if (_service != null) return _service;
                if (_closed) throw new InvalidOperationException("the database is closed (the server world has stopped)");
                if (!Runtime.EngineEnvironment.ModuleEnabled("me.database"))
                    throw new InvalidOperationException("the Database module is disabled in this project: enable it in Window → Package Manager");
                var config = DatabaseConfig.ForThisProcess();
                _service = new DatabaseService(config);
                Log.Info($"database: {_service.Dialect.DisplayName} ({config.Redacted})");
                return _service;
            }
        }
    }

    internal bool IsOpen
    {
        get { lock (_lock) return _service != null; }
    }

    /// <summary>"sqlite", "postgres" or "mysql".</summary>
    public string Provider => Service.Config.Provider;

    /// <summary>Saves and deletes not written to the database yet (normally 0 or a few: they are written every flush interval).</summary>
    public int PendingWrites => Service.PendingCount;

    // ------------------------------------------------------------------ records

    /// <summary>
    /// Saves a record: inserts it, or replaces the stored one with the same key. Returns at once;
    /// the record is copied now (changing the object afterwards does not change what is saved) and
    /// written in the background. <see cref="LoadAsync{T}"/> sees it immediately.
    /// </summary>
    /// <typeparam name="T">A class with a key (<see cref="KeyAttribute"/> or a member named Id).</typeparam>
    /// <param name="record">The record to store.</param>
    public void Save<T>(T record) where T : class
    {
        ArgumentNullException.ThrowIfNull(record);
        var binding = RecordBinding.Of(record.GetType());
        object key = binding.Key.Get(record) ?? throw new ArgumentException($"{binding.Type.Name}.{binding.Key.Name} (the key) is null", nameof(record));
        var (value, text) = binding.Schema.NormalizeKey(key);
        if (text.Length == 0) throw new ArgumentException($"{binding.Type.Name}.{binding.Key.Name} (the key) is empty", nameof(record));
        Service.Enqueue(new WriteOp
        {
            Schema = binding.Schema,
            Key = value,
            KeyText = text,
            Json = JsonSerializer.Serialize(record, binding.Type, EngineJson.Compact),
            IndexValues = binding.IndexValues(record),
            SavedAt = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds(),
        });
    }

    /// <summary>Saves many records (see <see cref="Save{T}(T)"/>).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="records">The records to store.</param>
    public void SaveAll<T>(IEnumerable<T> records) where T : class
    {
        foreach (var record in records) Save(record);
    }

    /// <summary>The record with this key, or null if there is none.</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key: a string, Guid, int or long, as the class declares it.</param>
    public async Task<T?> LoadAsync<T>(object key) where T : class
    {
        ArgumentNullException.ThrowIfNull(key);
        var binding = RecordBinding.Of(typeof(T));
        var (value, text) = binding.Schema.NormalizeKey(key);
        var service = Service;
        if (service.TryGetPending(binding.Schema, text, out var pending)) return pending is null ? null : Parse<T>(pending, binding.Schema, text);
        string? json = await service.Read(connection =>
        {
            service.Ensure(connection, binding.Schema);
            var d = service.Dialect;
            using var command = DatabaseService.Command(connection,
                $"SELECT {d.Quote(SqlDialect.DataColumn)} FROM {d.Quote(binding.Schema.Table)} WHERE {d.Quote(binding.Schema.KeyColumn)} = @p0",
                new[] { value });
            return command.ExecuteScalar() as string;
        }).ConfigureAwait(false);
        return json is null ? null : Parse<T>(json, binding.Schema, text);
    }

    /// <summary>The record with this key, or a new one (with that key and the class's default values) if there is none. The new record is not saved until you <see cref="Save{T}(T)"/> it.</summary>
    /// <typeparam name="T">The record class; its key member must be writable.</typeparam>
    /// <param name="key">The key.</param>
    public async Task<T> LoadOrCreateAsync<T>(object key) where T : class, new()
    {
        var existing = await LoadAsync<T>(key).ConfigureAwait(false);
        if (existing != null) return existing;
        var binding = RecordBinding.Of(typeof(T));
        var record = new T();
        if (binding.Key.Set is null) throw new InvalidOperationException($"{typeof(T).Name}.{binding.Key.Name} is read-only, so LoadOrCreateAsync cannot set the key");
        var keyType = Nullable.GetUnderlyingType(binding.Key.Type) ?? binding.Key.Type;
        object converted = keyType == typeof(Guid) ? (key is Guid g ? g : Guid.Parse(key.ToString()!))
            : keyType == typeof(string) ? binding.Schema.NormalizeKey(key).Text
            : Convert.ChangeType(key, keyType, System.Globalization.CultureInfo.InvariantCulture);
        binding.Key.Set(record, converted);
        return record;
    }

    /// <summary>True if a record with this key is stored (or saved and not written yet).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key.</param>
    public async Task<bool> ExistsAsync<T>(object key) where T : class
    {
        var binding = RecordBinding.Of(typeof(T));
        var (value, text) = binding.Schema.NormalizeKey(key);
        var service = Service;
        if (service.TryGetPending(binding.Schema, text, out var pending)) return pending != null;
        return await service.Read(connection =>
        {
            service.Ensure(connection, binding.Schema);
            var d = service.Dialect;
            using var command = DatabaseService.Command(connection,
                $"SELECT COUNT(*) FROM {d.Quote(binding.Schema.Table)} WHERE {d.Quote(binding.Schema.KeyColumn)} = @p0", new[] { value });
            return Convert.ToInt64(command.ExecuteScalar()) > 0;
        }).ConfigureAwait(false);
    }

    /// <summary>Deletes a record (queued like a save).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="record">The record; only its key is used.</param>
    public void Delete<T>(T record) where T : class
    {
        ArgumentNullException.ThrowIfNull(record);
        var binding = RecordBinding.Of(record.GetType());
        DeleteKey(binding.Schema, binding.Key.Get(record) ?? throw new ArgumentException("the record's key is null", nameof(record)));
    }

    /// <summary>Deletes the record with this key, if there is one (queued like a save).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key.</param>
    public void Delete<T>(object key) where T : class => DeleteKey(RecordBinding.Of(typeof(T)).Schema, key);

    private void DeleteKey(TableSchema schema, object key)
    {
        var (value, text) = schema.NormalizeKey(key);
        Service.Enqueue(new WriteOp { Schema = schema, Key = value, KeyText = text, Delete = true });
    }

    /// <summary>
    /// Finds records by any of their members, written as C# lambdas and turned into SQL:
    /// <c>Db.Query&lt;PlayerSave&gt;().Where(p =&gt; p.Level &gt; 10 &amp;&amp; p.Name.StartsWith("A")).OrderBy(p =&gt; p.Name).ToListAsync()</c>.
    /// A query sees every save made before it.
    /// </summary>
    /// <typeparam name="T">The record class.</typeparam>
    public DbQuery<T> Query<T>() where T : class => new(this);

    // ------------------------------------------------------------------ global values

    /// <summary>
    /// Stores one value under a name, for state that is not a record: the world's day counter, the
    /// date of the last reset, a message of the day. Same rules as <see cref="Save{T}(T)"/>.
    /// </summary>
    /// <typeparam name="T">Any type that can be written as JSON.</typeparam>
    /// <param name="key">The name, e.g. "world.day".</param>
    /// <param name="value">The value.</param>
    public void Set<T>(string key, T value)
    {
        ArgumentException.ThrowIfNullOrEmpty(key);
        Service.Enqueue(new WriteOp
        {
            Schema = TableSchema.Values,
            Key = key,
            KeyText = key,
            Json = JsonSerializer.Serialize(value, EngineJson.Compact),
            SavedAt = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds(),
        });
    }

    /// <summary>A value stored with <see cref="Set{T}"/>, or <paramref name="defaultValue"/> when there is none.</summary>
    /// <typeparam name="T">The type it was stored with.</typeparam>
    /// <param name="key">The name.</param>
    /// <param name="defaultValue">Returned when nothing is stored under the name.</param>
    public async Task<T> GetAsync<T>(string key, T defaultValue = default!)
    {
        ArgumentException.ThrowIfNullOrEmpty(key);
        var service = Service;
        var schema = TableSchema.Values;
        if (!service.TryGetPending(schema, key, out var json))
        {
            json = await service.Read(connection =>
            {
                service.Ensure(connection, schema);
                var d = service.Dialect;
                using var command = DatabaseService.Command(connection,
                    $"SELECT {d.Quote(SqlDialect.DataColumn)} FROM {d.Quote(schema.Table)} WHERE {d.Quote(schema.KeyColumn)} = @p0", new object?[] { key });
                return command.ExecuteScalar() as string;
            }).ConfigureAwait(false);
        }
        return json is null ? defaultValue : Parse<T>(json, schema, key) ?? defaultValue;
    }

    /// <summary>Removes a value stored with <see cref="Set{T}"/>.</summary>
    /// <param name="key">The name.</param>
    public void Remove(string key) => DeleteKey(TableSchema.Values, key);

    // ------------------------------------------------------------------ control and SQL

    /// <summary>Completes when every save and delete made before the call is in the database. Rarely needed: the engine writes them by itself, and when the server stops.</summary>
    public Task FlushAsync() => Service.FlushAsync();

    /// <summary>
    /// Runs your own SQL that changes data (UPDATE, DELETE, CREATE ...) and returns the number of
    /// rows changed. Values go in as parameters <c>@p0</c>, <c>@p1</c>, ... in the order given,
    /// never pasted into the text. Waits for earlier saves first.
    /// </summary>
    /// <param name="sql">SQL for the configured database (see <see cref="Provider"/>).</param>
    /// <param name="args">Values for @p0, @p1, ...</param>
    /// <example><code>await Db.ExecuteAsync("DELETE FROM \"sessions\" WHERE \"_saved\" &lt; @p0", cutoff);</code></example>
    public async Task<int> ExecuteAsync(string sql, params object?[] args)
    {
        var service = Service;
        await service.FlushAsync().ConfigureAwait(false);
        return await service.Read(connection =>
        {
            using var command = DatabaseService.Command(connection, sql, args);
            return command.ExecuteNonQuery();
        }).ConfigureAwait(false);
    }

    /// <summary>Runs your own SELECT and returns the rows as column name → value. Values go in as @p0, @p1, ... Waits for earlier saves first.</summary>
    /// <param name="sql">SQL for the configured database (see <see cref="Provider"/>).</param>
    /// <param name="args">Values for @p0, @p1, ...</param>
    public async Task<List<Dictionary<string, object?>>> SqlAsync(string sql, params object?[] args)
    {
        var service = Service;
        await service.FlushAsync().ConfigureAwait(false);
        return await service.Read(connection =>
        {
            using var command = DatabaseService.Command(connection, sql, args);
            using var reader = command.ExecuteReader();
            var rows = new List<Dictionary<string, object?>>();
            while (reader.Read())
            {
                var row = new Dictionary<string, object?>(StringComparer.Ordinal);
                for (int i = 0; i < reader.FieldCount; i++) row[reader.GetName(i)] = reader.IsDBNull(i) ? null : reader.GetValue(i);
                rows.Add(row);
            }
            return rows;
        }).ConfigureAwait(false);
    }

    /// <summary>The server world stopped: everything is written and the connection closed.</summary>
    void IDisposable.Dispose() => Close();

    /// <summary>World stopped: write everything and close.</summary>
    internal void Close()
    {
        DatabaseService? service;
        lock (_lock)
        {
            service = _service;
            _service = null;
            _closed = true;
        }
        service?.Dispose();
    }

    internal static T? Parse<T>(string json, TableSchema schema, string key)
    {
        try { return JsonSerializer.Deserialize<T>(json, EngineJson.Compact); }
        catch (JsonException ex)
        {
            throw new InvalidDataException($"database: {schema.Table} '{key}' cannot be read as {typeof(T).Name}: {ex.Message}", ex);
        }
    }
}

/// <summary>
/// A query over the records of one class, built with C# lambdas and run by the database. Each
/// method returns a new query, so a query can be kept and extended. Nothing runs until one of the
/// <c>...Async</c> methods is awaited.
/// </summary>
/// <typeparam name="T">The record class.</typeparam>
/// <remarks>
/// Supported in Where: comparisons (<c>== != &lt; &lt;= &gt; &gt;=</c>) between a member and a value (or two members),
/// <c>&amp;&amp; || !</c>, bool members, <c>== null</c>, string <c>StartsWith / EndsWith / Contains / ToLower / ToUpper</c>,
/// <c>string.IsNullOrEmpty</c>, <c>list.Contains(p.Member)</c>, and nested members (<c>p.Stats.Strength</c>).
/// Anything else throws NotSupportedException: load the records and filter them in C#.
/// Members that are the key or <see cref="IndexedAttribute"/> are fast to search on big tables; the others are read from the record's JSON.
/// Text comparisons follow the database: PostgreSQL is case sensitive, SQLite and MySQL are not for LIKE (StartsWith, Contains).
/// </remarks>
public sealed class DbQuery<T> where T : class
{
    private readonly Database _db;
    private readonly LambdaExpression[] _where;
    private readonly (LambdaExpression Key, bool Descending)[] _order;
    private readonly int? _skip;
    private readonly int? _take;

    internal DbQuery(Database db) : this(db, Array.Empty<LambdaExpression>(), Array.Empty<(LambdaExpression, bool)>(), null, null) { }

    private DbQuery(Database db, LambdaExpression[] where, (LambdaExpression, bool)[] order, int? skip, int? take)
    {
        _db = db;
        _where = where;
        _order = order;
        _skip = skip;
        _take = take;
    }

    /// <summary>Only records for which <paramref name="predicate"/> is true (several Where = all must be true).</summary>
    /// <param name="predicate">A condition on the record, e.g. <c>p =&gt; p.Level &gt; 10</c>.</param>
    public DbQuery<T> Where(Expression<Func<T, bool>> predicate) => new(_db, [.. _where, predicate], _order, _skip, _take);

    /// <summary>Sorts by a member, smallest first.</summary>
    /// <typeparam name="TKey">The member's type.</typeparam>
    /// <param name="key">The member, e.g. <c>p =&gt; p.Name</c>.</param>
    public DbQuery<T> OrderBy<TKey>(Expression<Func<T, TKey>> key) => new(_db, _where, [(key, false)], _skip, _take);

    /// <summary>Sorts by a member, largest first.</summary>
    /// <typeparam name="TKey">The member's type.</typeparam>
    /// <param name="key">The member, e.g. <c>p =&gt; p.Level</c>.</param>
    public DbQuery<T> OrderByDescending<TKey>(Expression<Func<T, TKey>> key) => new(_db, _where, [(key, true)], _skip, _take);

    /// <summary>Then sorts records that are equal so far by another member, smallest first.</summary>
    /// <typeparam name="TKey">The member's type.</typeparam>
    /// <param name="key">The member.</param>
    public DbQuery<T> ThenBy<TKey>(Expression<Func<T, TKey>> key) => new(_db, _where, [.. _order, (key, false)], _skip, _take);

    /// <summary>Then sorts records that are equal so far by another member, largest first.</summary>
    /// <typeparam name="TKey">The member's type.</typeparam>
    /// <param name="key">The member.</param>
    public DbQuery<T> ThenByDescending<TKey>(Expression<Func<T, TKey>> key) => new(_db, _where, [.. _order, (key, true)], _skip, _take);

    /// <summary>Skips the first <paramref name="count"/> records (paging: Skip(page * size).Take(size)).</summary>
    /// <param name="count">How many to skip.</param>
    public DbQuery<T> Skip(int count) => new(_db, _where, _order, Math.Max(0, count), _take);

    /// <summary>At most <paramref name="count"/> records.</summary>
    /// <param name="count">The maximum.</param>
    public DbQuery<T> Take(int count) => new(_db, _where, _order, _skip, Math.Max(0, count));

    /// <summary>Runs the query and returns the matching records.</summary>
    public async Task<List<T>> ToListAsync()
    {
        var (service, binding, parameters, where) = Prepare();
        string order = OrderSql(service.Dialect, binding, parameters, _skip != null || _take != null);
        var d = service.Dialect;
        string sql = $"SELECT {d.Quote(SqlDialect.DataColumn)}, {d.Quote(binding.Schema.KeyColumn)} FROM {d.Quote(binding.Schema.Table)}{where}{order}{d.Limit(_take, _skip)}";
        await service.FlushAsync().ConfigureAwait(false);
        var rows = await service.Read(connection =>
        {
            service.Ensure(connection, binding.Schema);
            using var command = DatabaseService.Command(connection, sql, parameters);
            using var reader = command.ExecuteReader();
            var list = new List<(string Json, string Key)>();
            while (reader.Read()) list.Add((reader.GetString(0), Convert.ToString(reader.GetValue(1)) ?? ""));
            return list;
        }).ConfigureAwait(false);
        return rows.Select(r => Database.Parse<T>(r.Json, binding.Schema, r.Key)!).ToList();
    }

    /// <summary>The first matching record (in the query's order), or null.</summary>
    public async Task<T?> FirstOrDefaultAsync() => (await Take(1).ToListAsync().ConfigureAwait(false)).FirstOrDefault();

    /// <summary>How many records match (Skip / Take are ignored).</summary>
    public async Task<int> CountAsync()
    {
        var (service, binding, parameters, where) = Prepare();
        var d = service.Dialect;
        await service.FlushAsync().ConfigureAwait(false);
        return await service.Read(connection =>
        {
            service.Ensure(connection, binding.Schema);
            using var command = DatabaseService.Command(connection, $"SELECT COUNT(*) FROM {d.Quote(binding.Schema.Table)}{where}", parameters);
            return Convert.ToInt32(command.ExecuteScalar());
        }).ConfigureAwait(false);
    }

    /// <summary>True if at least one record matches.</summary>
    public async Task<bool> AnyAsync() => (await Take(1).ToListAsync().ConfigureAwait(false)).Count > 0;

    /// <summary>Deletes every matching record now (Skip / Take are ignored) and returns how many were deleted.</summary>
    public async Task<int> DeleteAsync()
    {
        var (service, binding, parameters, where) = Prepare();
        var d = service.Dialect;
        await service.FlushAsync().ConfigureAwait(false);
        return await service.Read(connection =>
        {
            service.Ensure(connection, binding.Schema);
            using var command = DatabaseService.Command(connection, $"DELETE FROM {d.Quote(binding.Schema.Table)}{where}", parameters);
            return command.ExecuteNonQuery();
        }).ConfigureAwait(false);
    }

    /// <summary>The SQL this query runs (for debugging).</summary>
    public override string ToString()
    {
        try
        {
            var (service, binding, parameters, where) = Prepare();
            var d = service.Dialect;
            return $"SELECT ... FROM {d.Quote(binding.Schema.Table)}{where}{OrderSql(d, binding, parameters, _skip != null || _take != null)}{d.Limit(_take, _skip)}";
        }
        catch (Exception ex) { return ex.Message; }
    }

    private (DatabaseService, RecordBinding, List<object?>, string) Prepare()
    {
        var service = _db.Service;
        var binding = RecordBinding.Of(typeof(T));
        var parameters = new List<object?>();
        var translator = new QueryTranslator(service.Dialect, binding, parameters);
        string where = _where.Length == 0 ? "" : " WHERE " + string.Join(" AND ", _where.Select(translator.Where));
        return (service, binding, parameters, where);
    }

    private string OrderSql(SqlDialect d, RecordBinding binding, List<object?> parameters, bool paged)
    {
        var translator = new QueryTranslator(d, binding, parameters);
        var parts = _order.Select(o => translator.OrderBy(o.Key) + (o.Descending ? " DESC" : " ASC")).ToList();
        if (paged || parts.Count > 0) parts.Add(d.Quote(binding.Schema.KeyColumn) + " ASC");  // stable pages
        return parts.Count == 0 ? "" : " ORDER BY " + string.Join(", ", parts);
    }
}
