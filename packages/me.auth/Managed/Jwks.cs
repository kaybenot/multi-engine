using System.Collections.Concurrent;
using System.Net.Http.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// The signing keys of services (JWKS documents), fetched once and kept: refreshed every
/// <see cref="Refresh"/>, and at once when a token names a key the cache does not know (the service
/// rotated its keys), at most every <see cref="MinRefetch"/>. When a service does not answer, keys
/// fetched earlier stay in use.
/// </summary>
public sealed class JwksCache
{
    private sealed class Entry
    {
        public IReadOnlyList<JwtKey> Keys = [];
        public DateTimeOffset FetchedAt = DateTimeOffset.MinValue;
        public readonly SemaphoreSlim Lock = new(1, 1);
    }

    private readonly ConcurrentDictionary<string, Entry> _entries = new(StringComparer.Ordinal);

    /// <summary>The cache providers share.</summary>
    public static JwksCache Shared { get; } = new();

    /// <summary>How often keys are fetched again anyway (default 1 hour).</summary>
    public TimeSpan Refresh { get; set; } = TimeSpan.FromHours(1);

    /// <summary>How often an unknown kid may make the cache fetch again (default 30 s).</summary>
    public TimeSpan MinRefetch { get; set; } = TimeSpan.FromSeconds(30);

    /// <summary>Times the documents were fetched (tests).</summary>
    public int Fetches { get; private set; }

    /// <summary>The keys of a JWKS URL, fetching it when needed.</summary>
    /// <param name="url">The JWKS URL (https, or http to localhost).</param>
    /// <param name="keyId">The kid the token names (null: any).</param>
    /// <param name="cancel">Cancels the fetch.</param>
    public async Task<IReadOnlyList<JwtKey>> KeysAsync(string url, string? keyId, CancellationToken cancel)
    {
        var entry = _entries.GetOrAdd(url, _ => new Entry());
        DateTimeOffset now = AuthClock.Now;
        bool stale = now - entry.FetchedAt > Refresh;
        bool unknown = keyId is not null && entry.Keys.All(k => k.KeyId != keyId) && now - entry.FetchedAt > MinRefetch;
        if (!stale && !unknown) return entry.Keys;
        await entry.Lock.WaitAsync(cancel);
        try
        {
            now = AuthClock.Now;  // another verification may have fetched meanwhile
            stale = now - entry.FetchedAt > Refresh;
            unknown = keyId is not null && entry.Keys.All(k => k.KeyId != keyId) && now - entry.FetchedAt > MinRefetch;
            if (!stale && !unknown) return entry.Keys;
            try
            {
                var uri = AuthHttp.RequireHttps(url, "the JWKS URL");
                var document = await AuthHttp.Client.GetFromJsonAsync<JsonObject>(uri, cancel)
                               ?? throw new HttpRequestException("an empty JWKS document");
                entry.Keys = JwtKey.FromJwks(document);
                entry.FetchedAt = now;
                Fetches++;
            }
            catch (Exception ex) when (ex is HttpRequestException or System.Text.Json.JsonException or TaskCanceledException && !cancel.IsCancellationRequested)
            {
                if (entry.Keys.Count == 0) throw new HttpRequestException($"cannot fetch the keys ({url}): {ex.Message}", ex);
                Log.Warn($"auth: cannot refresh the keys of {url} ({ex.Message}); using the ones fetched before");
                entry.FetchedAt = now - Refresh + MinRefetch;  // try again soon, not on every token
            }
            return entry.Keys;
        }
        finally
        {
            entry.Lock.Release();
        }
    }

    /// <summary>Forgets every document (tests).</summary>
    public void Clear() => _entries.Clear();
}

/// <summary>Something the player has to do outside the game while a provider signs them in (a device code to type on a website).</summary>
/// <param name="Message">For the player (English).</param>
/// <param name="UserCode">The code to type, or null.</param>
/// <param name="VerificationUri">Where to type it, or null.</param>
/// <param name="ExpiresAt">When the code stops working, or null.</param>
public sealed record AuthPrompt(string Message, string? UserCode = null, string? VerificationUri = null, DateTimeOffset? ExpiresAt = null);
