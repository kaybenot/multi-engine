using System.Collections.Concurrent;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace MultiEngine.Authentication;

/// <summary>
/// The settings of one provider: <c>providers.&lt;id&gt;</c> in Project Settings → Auth
/// (<c>ProjectSettings/Auth.json</c>). <c>${NAME}</c> in any text is replaced by the environment
/// variable NAME, so keys and secrets never have to be in the project (or in git).
/// </summary>
public sealed class ProviderSettings
{
    private static readonly Regex s_variable = new(@"\$\{([A-Za-z_][A-Za-z0-9_]*)\}", RegexOptions.Compiled);

    /// <summary>Settings from JSON (null: none).</summary>
    /// <param name="json">The provider's object.</param>
    public ProviderSettings(JsonObject? json) => Json = json ?? new JsonObject();

    /// <summary>The raw object, as in the file (no ${NAME} replaced).</summary>
    public JsonObject Json { get; }

    /// <summary>A text setting with ${NAME} replaced, or null when it is missing or empty.</summary>
    /// <param name="name">The setting.</param>
    public string? Text(string name)
    {
        string? raw = Json[name] is JsonValue v ? (v.TryGetValue(out string? s) ? s : v.ToJsonString()) : null;
        if (raw is null) return null;
        string value = Expand(raw);
        return value.Length == 0 ? null : value;
    }

    /// <summary>A text setting that must be there.</summary>
    /// <param name="name">The setting.</param>
    /// <exception cref="AuthException">auth_not_configured, naming the setting.</exception>
    public string Require(string name) => Text(name) ?? throw new AuthException(RejectCodes.AuthNotConfigured,
        $"Project Settings → Auth: the setting \"{name}\" is missing (or its environment variable is not set)");

    /// <summary>A text setting that may be empty on purpose (an id prefix ""): the value, or <paramref name="fallback"/> when the setting is not there at all.</summary>
    /// <param name="name">The setting.</param>
    /// <param name="fallback">When it is missing.</param>
    public string TextOr(string name, string fallback) => Json.ContainsKey(name) ? Text(name) ?? "" : fallback;

    /// <summary>A number, or null.</summary>
    /// <param name="name">The setting.</param>
    public double? Number(string name) => double.TryParse(Text(name), System.Globalization.NumberStyles.Float,
        System.Globalization.CultureInfo.InvariantCulture, out double d) ? d : null;

    /// <summary>A yes / no setting, or null.</summary>
    /// <param name="name">The setting.</param>
    public bool? Bool(string name) => Json[name] is JsonValue v && v.TryGetValue(out bool b) ? b
        : Text(name) is { } t && bool.TryParse(t, out bool p) ? p : null;

    /// <summary>A list of texts (a JSON array, or one text with commas), ${NAME} replaced; empty when missing.</summary>
    /// <param name="name">The setting.</param>
    public IReadOnlyList<string> List(string name)
    {
        if (Json[name] is JsonArray a)
            return a.Select(n => n is JsonValue v && v.TryGetValue(out string? s) ? Expand(s) : n?.ToJsonString() ?? "").Where(s => s.Length > 0).ToList();
        return Text(name)?.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries) ?? Array.Empty<string>();
    }

    /// <summary>A nested object as settings (for mappings, presets), or empty.</summary>
    /// <param name="name">The setting.</param>
    public ProviderSettings Section(string name) => new(Json[name] as JsonObject);

    /// <summary>Replaces ${NAME} with the environment variable NAME ("" when it is not set).</summary>
    /// <param name="text">The text.</param>
    public static string Expand(string text) => s_variable.Replace(text, m => Environment.GetEnvironmentVariable(m.Groups[1].Value) ?? "");

    /// <summary>The names of ${NAME} variables in a text that are not set (for the settings page and the server's start).</summary>
    /// <param name="text">The text.</param>
    public static IEnumerable<string> MissingVariables(string text) =>
        s_variable.Matches(text).Select(m => m.Groups[1].Value).Where(n => Environment.GetEnvironmentVariable(n) is null).Distinct();
}

/// <summary>What <see cref="IAuthProvider.VerifyAsync"/> gets on the server.</summary>
public sealed class VerifyContext
{
    /// <summary>A context for calling a provider outside the engine (tests, tools).</summary>
    /// <param name="provider">The provider id.</param>
    /// <param name="credential">The credential.</param>
    /// <param name="settings">Its settings.</param>
    /// <param name="game">The game.</param>
    /// <param name="player">The connection.</param>
    /// <param name="replay">The replay cache.</param>
    public VerifyContext(string provider, byte[] credential, ProviderSettings settings, AuthGame game, Player player, ReplayCache replay)
    {
        Provider = provider;
        Credential = credential;
        Settings = settings;
        Game = game;
        Player = player;
        Replay = replay;
    }

    /// <summary>The provider id the client named.</summary>
    public string Provider { get; }
    /// <summary>The credential as sent (at most 16 KiB; anything may be in it).</summary>
    public byte[] Credential { get; }
    /// <summary>The credential as UTF-8 text (JWTs, hex tickets).</summary>
    public string CredentialText => Encoding.UTF8.GetString(Credential);
    /// <summary>This provider's settings.</summary>
    public ProviderSettings Settings { get; }
    /// <summary>The game: its id (the audience of tokens) and whether this is a build or play mode.</summary>
    public AuthGame Game { get; }
    /// <summary>The connection being verified (no account yet).</summary>
    public Player Player { get; }
    /// <summary>Remembers one-time ids (a token's jti) until they expire, so a credential cannot be used twice.</summary>
    public ReplayCache Replay { get; }
    /// <summary>A shared HTTP client (keep-alive, 10 s timeout; pass the CancellationToken).</summary>
    public HttpClient Http => AuthHttp.Client;
    /// <summary>Now (tests can move the clock: <see cref="AuthClock"/>).</summary>
    public DateTimeOffset Now => AuthClock.Now;
}

/// <summary>What <see cref="IAuthProvider.AcquireAsync"/> gets on the client.</summary>
public sealed class AcquireContext
{
    private readonly Action<AuthPrompt?>? _prompt;

    /// <summary>A context for calling a provider outside the engine (tests, tools).</summary>
    /// <param name="provider">The provider id.</param>
    /// <param name="settings">Its settings.</param>
    /// <param name="game">The game.</param>
    /// <param name="clientIndex">Which client (0).</param>
    /// <param name="interactive">Whether the player asked.</param>
    /// <param name="parameters">What the login screen passed.</param>
    /// <param name="store">Storage.</param>
    /// <param name="prompt">Receives <see cref="ShowPrompt"/>, or null.</param>
    public AcquireContext(string provider, ProviderSettings settings, AuthGame game, int clientIndex, bool interactive,
                          IReadOnlyDictionary<string, string> parameters, SecureStore store, Action<AuthPrompt?>? prompt = null)
    {
        Provider = provider;
        Settings = settings;
        Game = game;
        ClientIndex = clientIndex;
        Interactive = interactive;
        Parameters = parameters;
        Store = store;
        _prompt = prompt;
    }

    /// <summary>Shows the player what to do outside the game (<see cref="MultiEngine.Auth.Prompt"/>), e.g. a device code; null clears it.</summary>
    /// <param name="prompt">What to show.</param>
    public void ShowPrompt(AuthPrompt? prompt) => _prompt?.Invoke(prompt);

    /// <summary>The provider id.</summary>
    public string Provider { get; }
    /// <summary>This provider's settings (client builds: without its <see cref="IAuthProvider.ServerOnlySettings"/>).</summary>
    public ProviderSettings Settings { get; }
    /// <summary>The game: its id, its name, build or play mode.</summary>
    public AuthGame Game { get; }
    /// <summary>Which client of play mode this is (0 in a game build).</summary>
    public int ClientIndex { get; }
    /// <summary>
    /// False while the client starts (sign in silently: a stored refresh token, Steam), true when the
    /// player asked (the login screen): the provider may open a browser or ask for a password then.
    /// </summary>
    public bool Interactive { get; }
    /// <summary>What the login screen passed (<see cref="MultiEngine.Auth.LoginAsync"/>): "email", "password", "token", "name", ...</summary>
    public IReadOnlyDictionary<string, string> Parameters { get; }
    /// <summary>A parameter, or null.</summary>
    /// <param name="name">Its name.</param>
    public string? Parameter(string name) => Parameters.TryGetValue(name, out var v) && v.Length > 0 ? v : null;
    /// <summary>Encrypted storage of this provider for this player (refresh tokens): never in Prefs.</summary>
    public SecureStore Store { get; }
    /// <summary>A shared HTTP client (keep-alive, 10 s timeout; pass the CancellationToken).</summary>
    public HttpClient Http => AuthHttp.Client;
    /// <summary>Now (tests can move the clock: <see cref="AuthClock"/>).</summary>
    public DateTimeOffset Now => AuthClock.Now;
}

/// <summary>The game as providers see it.</summary>
/// <param name="Id">The game's id: what tokens are issued for (their audience). Project Settings → Auth → Game id (default: the product name).</param>
/// <param name="Name">The game's name for people.</param>
/// <param name="IsBuild">True in a game build, false in the editor's play mode.</param>
public sealed record AuthGame(string Id, string Name, bool IsBuild);

/// <summary>
/// One-time ids (a token's jti, a session ticket's id) remembered until they expire: a credential
/// that was seen once is refused the second time (someone replaying a captured handshake).
/// </summary>
public sealed class ReplayCache
{
    private readonly ConcurrentDictionary<string, DateTimeOffset> _seen = new(StringComparer.Ordinal);
    private long _uses;

    /// <summary>
    /// True the first time an id is used; false if it was used before and has not expired. The id is
    /// kept until <paramref name="expires"/> (plus clock skew).
    /// </summary>
    /// <param name="id">The one-time id (prefix it with the provider: "ticket:" + jti).</param>
    /// <param name="expires">When the credential expires.</param>
    public bool TryUse(string id, DateTimeOffset expires)
    {
        DateTimeOffset now = AuthClock.Now;
        if (Interlocked.Increment(ref _uses) % 256 == 0)
            foreach (var (key, until) in _seen)
                if (until < now) _seen.TryRemove(key, out _);
        // Two handshakes with the same credential can be verified at the same time: exactly one of them gets it.
        DateTimeOffset keep = expires + TimeSpan.FromMinutes(2);
        while (!_seen.TryAdd(id, keep))
        {
            if (!_seen.TryGetValue(id, out var existing)) continue; // forgotten just now
            if (existing >= now) return false;
            if (_seen.TryUpdate(id, keep, existing)) return true;
        }
        return true;
    }

    /// <summary>How many ids are remembered.</summary>
    public int Count => _seen.Count;
}

/// <summary>The clock providers check expiry with; tests set <see cref="Override"/>.</summary>
public static class AuthClock
{
    /// <summary>A fixed time for tests, or null for the real clock.</summary>
    public static DateTimeOffset? Override { get; set; }
    /// <summary>Now (UTC).</summary>
    public static DateTimeOffset Now => Override ?? DateTimeOffset.UtcNow;
}

/// <summary>The HTTP client providers share.</summary>
public static class AuthHttp
{
    private static readonly Lazy<HttpClient> s_client = new(() =>
    {
        var handler = new SocketsHttpHandler { PooledConnectionLifetime = TimeSpan.FromMinutes(5), ConnectTimeout = TimeSpan.FromSeconds(5) };
        var client = new HttpClient(handler) { Timeout = TimeSpan.FromSeconds(10) };
        client.DefaultRequestHeaders.UserAgent.ParseAdd("MultiEngine-Auth/1.0");
        return client;
    });

    /// <summary>Keep-alive, 10 s timeout. Requests to http:// URLs are refused by providers outside localhost (see <see cref="RequireHttps"/>).</summary>
    public static HttpClient Client => s_client.Value;

    /// <summary>A JSON body with its length known (not chunked: some serverless backends refuse chunked requests).</summary>
    /// <param name="json">The body.</param>
    public static HttpContent Json(JsonNode json) => new StringContent(json.ToJsonString(), Encoding.UTF8, "application/json");

    /// <summary>
    /// Throws unless the URL is https, or http to this machine (localhost, 127.0.0.1, ::1: development).
    /// Tokens and secrets never go over plain HTTP to another machine.
    /// </summary>
    /// <param name="url">The URL from settings.</param>
    /// <param name="setting">The setting's name, for the message.</param>
    public static Uri RequireHttps(string url, string setting)
    {
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri))
            throw new AuthException(RejectCodes.AuthNotConfigured, $"Project Settings → Auth: {setting} is not a URL: {url}");
        if (uri.Scheme == Uri.UriSchemeHttps || (uri.Scheme == Uri.UriSchemeHttp && uri.IsLoopback)) return uri;
        throw new AuthException(RejectCodes.AuthNotConfigured, $"Project Settings → Auth: {setting} must be https:// (http:// only to localhost): {url}");
    }
}
