using System.Data.Common;

namespace AccountService;

public sealed record AccountRow(string Id, string Email, bool EmailConfirmed, string Name, string PasswordHash, long CreatedAt);
public sealed record SessionRow(string Id, string AccountId, long ExpiresAt, long? RevokedAt, string? ReplacedBy);
public sealed record EmailTokenRow(string AccountId, string Purpose, string? NewEmail, long ExpiresAt, long? UsedAt);

/// <summary>
/// The service's tables (SQLite, PostgreSQL or MySQL / MariaDB through ADO.NET). They belong to the
/// service: the game server never writes them (one table, one owner), at most reads `accounts`.
/// Times are Unix milliseconds; secrets (refresh tokens, email links) are stored only as SHA-256 hashes.
/// </summary>
public sealed class Store
{
    private readonly DbProviderFactory _factory;
    private readonly string _connection;
    private readonly string _provider;

    public Store(DatabaseOptions options)
    {
        _provider = options.Provider.Trim().ToLowerInvariant() switch
        {
            "postgresql" or "pgsql" => "postgres",
            "mariadb" => "mysql",
            var p => p,
        };
        _factory = _provider switch
        {
            "sqlite" => Microsoft.Data.Sqlite.SqliteFactory.Instance,
            "postgres" => Npgsql.NpgsqlFactory.Instance,
            "mysql" => MySqlConnector.MySqlConnectorFactory.Instance,
            _ => throw new InvalidOperationException($"Accounts:Database:Provider: sqlite, postgres or mysql (not {options.Provider})"),
        };
        _connection = options.Connection;
    }

    public string Provider => _provider;

    public async Task CreateTablesAsync()
    {
        string text = _provider == "mysql" ? "VARCHAR(320)" : "TEXT";
        string key = _provider == "mysql" ? "VARCHAR(64)" : "TEXT";
        await ExecAsync($"""
            CREATE TABLE IF NOT EXISTS accounts (
              id {key} PRIMARY KEY, email {text} NOT NULL UNIQUE, email_confirmed INTEGER NOT NULL, name {text} NOT NULL,
              password_hash {text} NOT NULL, created_at BIGINT NOT NULL)
            """);
        await ExecAsync($"""
            CREATE TABLE IF NOT EXISTS sessions (
              id {key} PRIMARY KEY, account_id {key} NOT NULL, token_hash {key} NOT NULL UNIQUE, created_at BIGINT NOT NULL,
              expires_at BIGINT NOT NULL, revoked_at BIGINT NULL, replaced_by {key} NULL, client {text} NULL)
            """);
        await ExecAsync($"""
            CREATE TABLE IF NOT EXISTS email_tokens (
              token_hash {key} PRIMARY KEY, account_id {key} NOT NULL, purpose {key} NOT NULL, new_email {text} NULL,
              expires_at BIGINT NOT NULL, used_at BIGINT NULL)
            """);
        try { await ExecAsync("CREATE INDEX sessions_account ON sessions (account_id)"); }
        catch (DbException) { }  // already there
    }

    // ------------------------------------------------------------------ accounts

    public Task<AccountRow?> AccountByEmailAsync(string email) =>
        OneAsync("SELECT id, email, email_confirmed, name, password_hash, created_at FROM accounts WHERE email = @p0", ReadAccount, email);

    public Task<AccountRow?> AccountAsync(string id) =>
        OneAsync("SELECT id, email, email_confirmed, name, password_hash, created_at FROM accounts WHERE id = @p0", ReadAccount, id);

    /// <summary>False when the email is taken (also by a concurrent registration).</summary>
    public async Task<bool> InsertAccountAsync(AccountRow a)
    {
        try
        {
            await ExecAsync("INSERT INTO accounts (id, email, email_confirmed, name, password_hash, created_at) VALUES (@p0, @p1, @p2, @p3, @p4, @p5)",
                            a.Id, a.Email, a.EmailConfirmed ? 1 : 0, a.Name, a.PasswordHash, a.CreatedAt);
            return true;
        }
        catch (DbException)
        {
            if (await AccountByEmailAsync(a.Email) is not null) return false;  // taken (a unique violation)
            throw;
        }
    }

    public Task ConfirmEmailAsync(string id) => ExecAsync("UPDATE accounts SET email_confirmed = 1 WHERE id = @p0", id);
    public Task SetPasswordAsync(string id, string hash) => ExecAsync("UPDATE accounts SET password_hash = @p1 WHERE id = @p0", id, hash);
    public Task SetEmailAsync(string id, string email) => ExecAsync("UPDATE accounts SET email = @p1, email_confirmed = 1 WHERE id = @p0", id, email);
    public Task SetNameAsync(string id, string name) => ExecAsync("UPDATE accounts SET name = @p1 WHERE id = @p0", id, name);

    public async Task DeleteAccountAsync(string id)
    {
        await ExecAsync("DELETE FROM sessions WHERE account_id = @p0", id);
        await ExecAsync("DELETE FROM email_tokens WHERE account_id = @p0", id);
        await ExecAsync("DELETE FROM accounts WHERE id = @p0", id);
    }

    // ------------------------------------------------------------------ sessions (refresh tokens)

    public Task InsertSessionAsync(string id, string accountId, string tokenHash, long now, long expires, string? client) =>
        ExecAsync("INSERT INTO sessions (id, account_id, token_hash, created_at, expires_at, client) VALUES (@p0, @p1, @p2, @p3, @p4, @p5)",
                  id, accountId, tokenHash, now, expires, client);

    public Task<SessionRow?> SessionByTokenAsync(string tokenHash) =>
        OneAsync("SELECT id, account_id, expires_at, revoked_at, replaced_by FROM sessions WHERE token_hash = @p0",
                 r => new SessionRow(r.GetString(0), r.GetString(1), r.GetInt64(2), r.IsDBNull(3) ? null : r.GetInt64(3), r.IsDBNull(4) ? null : r.GetString(4)),
                 tokenHash);

    /// <summary>Revokes a session if it is still live (true), so two refreshes with the same token cannot both win.</summary>
    public async Task<bool> RevokeSessionAsync(string id, long now, string? replacedBy) =>
        await ExecAsync("UPDATE sessions SET revoked_at = @p1, replaced_by = @p2 WHERE id = @p0 AND revoked_at IS NULL", id, now, replacedBy) == 1;

    public Task RevokeAllSessionsAsync(string accountId, long now) =>
        ExecAsync("UPDATE sessions SET revoked_at = @p1 WHERE account_id = @p0 AND revoked_at IS NULL", accountId, now);

    public Task PurgeAsync(long now) => ExecAsync("DELETE FROM sessions WHERE expires_at < @p0", now - 7L * 24 * 3600 * 1000)
        .ContinueWith(_ => ExecAsync("DELETE FROM email_tokens WHERE expires_at < @p0", now - 7L * 24 * 3600 * 1000)).Unwrap();

    // ------------------------------------------------------------------ email links

    public Task InsertEmailTokenAsync(string tokenHash, string accountId, string purpose, string? newEmail, long expires) =>
        ExecAsync("INSERT INTO email_tokens (token_hash, account_id, purpose, new_email, expires_at) VALUES (@p0, @p1, @p2, @p3, @p4)",
                  tokenHash, accountId, purpose, newEmail, expires);

    /// <summary>The token if it was unused (it is used now), else null: a link works once.</summary>
    public async Task<EmailTokenRow?> UseEmailTokenAsync(string tokenHash, long now)
    {
        var row = await OneAsync("SELECT account_id, purpose, new_email, expires_at, used_at FROM email_tokens WHERE token_hash = @p0",
                                 r => new EmailTokenRow(r.GetString(0), r.GetString(1), r.IsDBNull(2) ? null : r.GetString(2), r.GetInt64(3), r.IsDBNull(4) ? null : r.GetInt64(4)),
                                 tokenHash);
        if (row is null || row.UsedAt is not null) return null;
        return await ExecAsync("UPDATE email_tokens SET used_at = @p1 WHERE token_hash = @p0 AND used_at IS NULL", tokenHash, now) == 1 ? row : null;
    }

    public Task ForgetEmailTokensAsync(string accountId, string purpose) =>
        ExecAsync("UPDATE email_tokens SET used_at = expires_at WHERE account_id = @p0 AND purpose = @p1 AND used_at IS NULL", accountId, purpose);

    // ------------------------------------------------------------------ ADO.NET

    private static AccountRow ReadAccount(DbDataReader r) =>
        new(r.GetString(0), r.GetString(1), Convert.ToInt64(r.GetValue(2)) != 0, r.GetString(3), r.GetString(4), r.GetInt64(5));

    private async Task<DbConnection> OpenAsync()
    {
        var connection = _factory.CreateConnection()!;
        connection.ConnectionString = _connection;
        await connection.OpenAsync();
        return connection;
    }

    private static DbCommand Command(DbConnection connection, string sql, object?[] args)
    {
        var command = connection.CreateCommand();
        command.CommandText = sql;
        for (int i = 0; i < args.Length; i++)
        {
            var p = command.CreateParameter();
            p.ParameterName = "@p" + i;
            p.Value = args[i] ?? DBNull.Value;
            command.Parameters.Add(p);
        }
        return command;
    }

    private async Task<int> ExecAsync(string sql, params object?[] args)
    {
        await using var connection = await OpenAsync();
        await using var command = Command(connection, sql, args);
        return await command.ExecuteNonQueryAsync();
    }

    private async Task<T?> OneAsync<T>(string sql, Func<DbDataReader, T> read, params object?[] args) where T : class
    {
        await using var connection = await OpenAsync();
        await using var command = Command(connection, sql, args);
        await using var reader = await command.ExecuteReaderAsync();
        return await reader.ReadAsync() ? read(reader) : null;
    }
}
