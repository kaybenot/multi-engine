namespace MultiEngine;

/// <summary>
/// The server's database, for server systems: <c>Db.Save(record)</c>,
/// <c>await Db.LoadAsync&lt;PlayerSave&gt;(account)</c>, <c>await Db.Query&lt;PlayerSave&gt;().Where(...).ToListAsync()</c>.
/// Every method acts on the database of the server world whose code is running
/// (<see cref="CurrentWorld"/>); <see cref="Database"/> describes them in detail.
/// </summary>
/// <example>
/// <code>
/// public sealed class PlayerPersistence : ServerSystem
/// {
///     public override async void OnPlayerConnected(Player player)
///     {
///         var save = await Db.LoadOrCreateAsync&lt;PlayerSave&gt;(player.ToString());
///         Log.Info($"level {save.Level}");
///     }
/// }
/// </code>
/// </example>
public static class Db
{
    /// <summary>The database of the current server world (opened on first use).</summary>
    /// <exception cref="InvalidOperationException">Not on a server (clients never talk to the database).</exception>
    public static Database Current =>
        CurrentWorld.IsServer ? CurrentWorld.Service<Database>() : throw new InvalidOperationException("the database is only available on the server");

    /// <summary>"sqlite", "postgres" or "mysql".</summary>
    public static string Provider => Current.Provider;
    /// <summary>Saves and deletes not written yet (see <see cref="Database.PendingWrites"/>).</summary>
    public static int PendingWrites => Current.PendingWrites;

    /// <summary>Saves a record (see <see cref="Database.Save{T}(T)"/>).</summary>
    /// <typeparam name="T">A class with a key.</typeparam>
    /// <param name="record">The record to store.</param>
    public static void Save<T>(T record) where T : class => Current.Save(record);
    /// <summary>Saves several records (see <see cref="Database.SaveAll{T}"/>).</summary>
    /// <typeparam name="T">A class with a key.</typeparam>
    /// <param name="records">The records to store.</param>
    public static void SaveAll<T>(IEnumerable<T> records) where T : class => Current.SaveAll(records);
    /// <summary>Loads a record by its key, or null (see <see cref="Database.LoadAsync{T}"/>).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key.</param>
    /// <returns>The record, or null.</returns>
    public static Task<T?> LoadAsync<T>(object key) where T : class => Current.LoadAsync<T>(key);
    /// <summary>Loads a record, or a new one with this key (see <see cref="Database.LoadOrCreateAsync{T}"/>).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key.</param>
    /// <returns>The stored or the new record.</returns>
    public static Task<T> LoadOrCreateAsync<T>(object key) where T : class, new() => Current.LoadOrCreateAsync<T>(key);
    /// <summary>Is there a record with this key?</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key.</param>
    /// <returns>True if it exists.</returns>
    public static Task<bool> ExistsAsync<T>(object key) where T : class => Current.ExistsAsync<T>(key);
    /// <summary>Deletes a record.</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="record">The record (its key is used).</param>
    public static void Delete<T>(T record) where T : class => Current.Delete(record);
    /// <summary>Deletes the record with this key.</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <param name="key">The key.</param>
    public static void Delete<T>(object key) where T : class => Current.Delete<T>(key);
    /// <summary>A query over the records of a class (see <see cref="DbQuery{T}"/>).</summary>
    /// <typeparam name="T">The record class.</typeparam>
    /// <returns>A query; nothing runs until it is awaited.</returns>
    public static DbQuery<T> Query<T>() where T : class => Current.Query<T>();
    /// <summary>Stores a single value under a name (see <see cref="Database.Set{T}"/>).</summary>
    /// <typeparam name="T">Any type JSON can hold.</typeparam>
    /// <param name="key">The name.</param>
    /// <param name="value">The value.</param>
    public static void Set<T>(string key, T value) => Current.Set(key, value);
    /// <summary>A value stored with <see cref="Set{T}"/>, or the default.</summary>
    /// <typeparam name="T">Its type.</typeparam>
    /// <param name="key">The name.</param>
    /// <param name="defaultValue">What to return when nothing is stored.</param>
    /// <returns>The value.</returns>
    public static Task<T> GetAsync<T>(string key, T defaultValue = default!) => Current.GetAsync(key, defaultValue);
    /// <summary>Removes a value stored with <see cref="Set{T}"/>.</summary>
    /// <param name="key">The name.</param>
    public static void Remove(string key) => Current.Remove(key);
    /// <summary>Writes everything pending now.</summary>
    /// <returns>Completes when it is written.</returns>
    public static Task FlushAsync() => Current.FlushAsync();
    /// <summary>Runs SQL that changes data (see <see cref="Database.ExecuteAsync"/>).</summary>
    /// <param name="sql">The statement, with parameters @p0, @p1, ...</param>
    /// <param name="args">Values of the parameters.</param>
    /// <returns>Rows affected.</returns>
    public static Task<int> ExecuteAsync(string sql, params object?[] args) => Current.ExecuteAsync(sql, args);
    /// <summary>Runs a SQL query (see <see cref="Database.SqlAsync"/>).</summary>
    /// <param name="sql">The query, with parameters @p0, @p1, ...</param>
    /// <param name="args">Values of the parameters.</param>
    /// <returns>The rows.</returns>
    public static Task<List<Dictionary<string, object?>>> SqlAsync(string sql, params object?[] args) => Current.SqlAsync(sql, args);
}

/// <summary>The engine's view of package me.database: the editor's database browser, type caches.</summary>
internal sealed class DatabasePackage : ManagedPackage
{
    public override string Id => "me.database";
    public override void OnTypesUnloading() => Data.RecordBinding.ClearCache();
    public override string? HandleRequest(string json) => Data.DatabaseBrowser.Handle(json);
}
