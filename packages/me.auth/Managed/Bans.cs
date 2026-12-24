using System.Text.Json;
using System.Text.Json.Nodes;
using MultiEngine.Runtime;

namespace MultiEngine.Authentication;

/// <summary>A banned account.</summary>
/// <param name="AccountId">The account ("steam:7656...").</param>
/// <param name="Reason">Why (shown to the player).</param>
/// <param name="Until">When it ends; null: forever.</param>
/// <param name="By">Who banned (an admin's name, "console", the game).</param>
/// <param name="At">When.</param>
public sealed record Ban(string AccountId, string Reason, DateTimeOffset? Until, string By, DateTimeOffset At)
{
    /// <summary>True while it holds.</summary>
    public bool Active => Until is null || Until > AuthClock.Now;
}

/// <summary>Where bans are kept. The default is a JSON file (<c>Saved/Auth/bans.json</c>); a game can keep them in its database instead.</summary>
/// <example>
/// <code>
/// // Scripts/Server/DbBans.cs: bans in the game's database (shared by every server)
/// public sealed class DbBans : IBanStore
/// {
///     public IReadOnlyList&lt;Ban&gt; Load() =&gt; Db.Query&lt;BanRecord&gt;().ToList().Select(b =&gt; b.ToBan()).ToList();
///     public void Save(IReadOnlyList&lt;Ban&gt; bans) { foreach (var b in bans) Db.Save(BanRecord.From(b)); }
/// }
/// </code>
/// </example>
public interface IBanStore
{
    /// <summary>Every ban (called when the server starts).</summary>
    IReadOnlyList<Ban> Load();
    /// <summary>Every ban after a change (called on a worker thread).</summary>
    /// <param name="bans">The whole list.</param>
    void Save(IReadOnlyList<Ban> bans);
}

/// <summary>The bans of this server: checked in the handshake (code <c>banned</c>); the admin channel's ban / unban change them.</summary>
public sealed class BanList
{
    private readonly object _lock = new();
    private readonly object _saving = new();
    private readonly Dictionary<string, Ban> _bans = new(StringComparer.Ordinal);
    private IBanStore _store;

    internal BanList(IBanStore store)
    {
        _store = store;
        Reload();
    }

    /// <summary>Raised after a ban (any thread): the engine kicks the account where it plays.</summary>
    internal event Action<Ban>? Banned;

    /// <summary>Uses another store (the game's): loads its bans.</summary>
    /// <param name="store">Where bans are kept from now on.</param>
    public void UseStore(IBanStore store)
    {
        _store = store ?? throw new ArgumentNullException(nameof(store));
        Reload();
    }

    /// <summary>Reads the store again.</summary>
    public void Reload()
    {
        IReadOnlyList<Ban> loaded;
        try { loaded = _store.Load(); }
        catch (Exception ex)
        {
            Log.Error($"auth: cannot read the bans: {ex.Message}");
            return;
        }
        lock (_lock)
        {
            _bans.Clear();
            foreach (var b in loaded) _bans[b.AccountId] = b;
        }
    }

    /// <summary>Bans an account (replacing an earlier ban of it); a player on it is kicked.</summary>
    /// <param name="accountId">The account.</param>
    /// <param name="reason">Why (shown to the player).</param>
    /// <param name="duration">How long; null: forever.</param>
    /// <param name="by">Who bans.</param>
    public Ban Add(string accountId, string reason, TimeSpan? duration = null, string by = "game")
    {
        if (string.IsNullOrWhiteSpace(accountId)) throw new ArgumentException("an account id is needed", nameof(accountId));
        DateTimeOffset now = AuthClock.Now;
        var ban = new Ban(accountId.Trim(), reason ?? "", duration is { } d ? now + d : null, by, now);
        lock (_lock) _bans[ban.AccountId] = ban;
        Persist();
        Banned?.Invoke(ban);
        return ban;
    }

    /// <summary>Lifts a ban. False when the account was not banned.</summary>
    /// <param name="accountId">The account.</param>
    public bool Remove(string accountId)
    {
        bool removed;
        lock (_lock) removed = _bans.Remove(accountId);
        if (removed) Persist();
        return removed;
    }

    /// <summary>The ban holding for an account now, or null.</summary>
    /// <param name="accountId">The account.</param>
    public Ban? Find(string accountId)
    {
        lock (_lock) return _bans.TryGetValue(accountId, out var b) && b.Active ? b : null;
    }

    /// <summary>Every ban, expired ones included.</summary>
    public IReadOnlyList<Ban> All
    {
        get { lock (_lock) return _bans.Values.OrderBy(b => b.At).ToList(); }
    }

    private void Persist()
    {
        var store = _store;
        Task.Run(() =>
        {
            // One save at a time, each of the list as it is then: of two bans at once, the last save has both.
            lock (_saving)
            {
                List<Ban> copy;
                lock (_lock) copy = _bans.Values.ToList();
                try { store.Save(copy); }
                catch (Exception ex) { Log.Error($"auth: cannot save the bans: {ex.Message}"); }
            }
        });
    }
}

/// <summary>Bans in a JSON file (default: <c>Saved/Auth/bans.json</c> of the project or next to the server).</summary>
public sealed class FileBanStore : IBanStore
{
    private readonly object _lock = new();

    /// <summary>A store in a file.</summary>
    /// <param name="file">The file (created when the first ban is saved).</param>
    public FileBanStore(string file) => File = file;

    /// <summary>The default file of this process.</summary>
    public static string DefaultFile => Path.Combine(EngineEnvironment.SavedDir, "Auth", "bans.json");

    /// <summary>The file.</summary>
    public string File { get; }

    /// <inheritdoc/>
    public IReadOnlyList<Ban> Load()
    {
        lock (_lock)
        {
            if (!System.IO.File.Exists(File)) return Array.Empty<Ban>();
            var list = new List<Ban>();
            if (JsonNode.Parse(System.IO.File.ReadAllText(File)) is not JsonArray array) return list;
            foreach (var node in array.OfType<JsonObject>())
            {
                string id = (string?)node["accountId"] ?? "";
                if (id.Length == 0) continue;
                list.Add(new Ban(id, (string?)node["reason"] ?? "", ReadTime(node["until"]), (string?)node["by"] ?? "", ReadTime(node["at"]) ?? DateTimeOffset.UnixEpoch));
            }
            return list;
        }
    }

    /// <inheritdoc/>
    public void Save(IReadOnlyList<Ban> bans)
    {
        var array = new JsonArray();
        foreach (var b in bans.OrderBy(b => b.At))
            array.Add(new JsonObject
            {
                ["accountId"] = b.AccountId,
                ["reason"] = b.Reason,
                ["until"] = b.Until?.ToString("O"),
                ["by"] = b.By,
                ["at"] = b.At.ToString("O"),
            });
        lock (_lock) AtomicFile.Write(File, array.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
    }

    private static DateTimeOffset? ReadTime(JsonNode? node) =>
        (string?)node is { Length: > 0 } s && DateTimeOffset.TryParse(s, System.Globalization.CultureInfo.InvariantCulture,
                                                                        System.Globalization.DateTimeStyles.AssumeUniversal, out var t) ? t : null;
}
