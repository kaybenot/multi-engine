using System.Net;
using System.Net.Http.Json;
using System.Security.Cryptography;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// The engine's own accounts (provider "ticket"): the player signs in at an account service with an
/// email and a password; the service gives a refresh token (kept encrypted on the client) and a game
/// ticket — a JWT signed with ES256, valid for minutes — which the client sends to the game server.
/// The game server checks it with the service's public key alone.
/// </summary>
/// <remarks>
/// <para>Settings (<c>providers.ticket</c>):</para>
/// <list type="table">
/// <item><term>serviceUrl</term><description>the account service (https; http only to localhost). The client signs in there.</description></item>
/// <item><term>publicKey</term><description>the service's public key (PEM): the server checks tickets with it. Or <c>publicKeys</c> (a list, while keys rotate), or <c>jwksUrl</c>.</description></item>
/// <item><term>issuer</term><description>the "iss" tickets must have (default: not checked; set it when several services share keys).</description></item>
/// <item><term>audience</term><description>the "aud" tickets must have (default: the game id).</description></item>
/// <item><term>idPrefix</term><description>default "me:": the account id is the prefix and the ticket's "sub".</description></item>
/// <item><term>maxAge</term><description>seconds: tickets issued longer ago are refused whatever their exp says (default 600).</description></item>
/// <item><term>unverifiedEmail</term><description>"allow" (default: the claim email_verified says so, the game decides) or "deny".</description></item>
/// </list>
/// <para>The service's API is in templates/services/AccountService: POST /api/login, /api/refresh, /api/logout,
/// GET /.well-known/jwks.json. Any backend that issues the same tickets works (e.g. with <see cref="Jwt.Sign"/>).</para>
/// </remarks>
public sealed class TicketProvider : IAuthProvider
{
    /// <summary>"ticket".</summary>
    public const string ProviderId = "ticket";
    private const string RefreshKey = "refresh";

    /// <inheritdoc/>
    public string Id => ProviderId;

    // ------------------------------------------------------------------ the server

    /// <inheritdoc/>
    public async Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        var jwt = Jwt.Parse(context.CredentialText);
        var settings = context.Settings;
        IReadOnlyList<JwtKey> keys;
        if (settings.Text("jwksUrl") is { } jwks) keys = await JwksCache.Shared.KeysAsync(jwks, jwt.KeyId, cancel);
        else keys = PublicKeys(settings);
        var rules = new JwtRules
        {
            Algorithms = ["ES256", "ES384", "ES512"],
            Issuers = settings.Text("issuer") is { } iss ? [iss] : [],
            Audiences = [settings.Text("audience") ?? context.Game.Id],
            MaxAge = TimeSpan.FromSeconds(settings.Number("maxAge") ?? 600),
        };
        if (JwtValidator.Check(jwt, keys, rules) is { } refused) return refused;
        string sub = jwt.Claim("sub") ?? "";
        if (sub.Length == 0) return Verdict.Reject(RejectCodes.AuthFailed, "the ticket names no account");
        string? jti = jwt.Claim("jti");
        if (jti is null) return Verdict.Reject(RejectCodes.AuthFailed, "the ticket has no jti");
        if (!context.Replay.TryUse("ticket:" + jti, DateTimeOffset.FromUnixTimeSeconds(jwt.Seconds("exp")!.Value)))
            return Verdict.Reject(RejectCodes.AuthExpired, "the ticket was used already");
        string verified = jwt.Payload["email_verified"] is JsonValue v && v.TryGetValue(out bool b) ? (b ? "true" : "false") : jwt.Claim("email_verified") ?? "true";
        if (verified == "false" && settings.Text("unverifiedEmail") == "deny")
            return Verdict.Reject(RejectCodes.Rejected, "confirm your email address first");
        var claims = new Dictionary<string, string> { ["email_verified"] = verified };
        foreach (string name in new[] { "email", "roles", "iss" })
            if (jwt.Claim(name) is { } value) claims[name] = value;
        string name2 = jwt.Claim("name") ?? jwt.Claim("preferred_username") ?? "";
        return Verdict.Accept(settings.TextOr("idPrefix", "me:") + sub, name2, claims, ProviderId);
    }

    private static readonly Dictionary<string, IReadOnlyList<JwtKey>> s_pemKeys = new(StringComparer.Ordinal);

    private static IReadOnlyList<JwtKey> PublicKeys(ProviderSettings settings)
    {
        var pems = settings.List("publicKeys").ToList();
        if (settings.Text("publicKey") is { } one) pems.Insert(0, one);
        if (pems.Count == 0)
            throw new AuthException(RejectCodes.AuthNotConfigured, "Project Settings → Auth → ticket: set the account service's publicKey (or jwksUrl)");
        string cacheKey = string.Join("\n--\n", pems);
        lock (s_pemKeys)
        {
            if (!s_pemKeys.TryGetValue(cacheKey, out var keys)) s_pemKeys[cacheKey] = keys = pems.Select(p => JwtKey.FromPem(p)).ToList();
            return keys;
        }
    }

    // ------------------------------------------------------------------ the client

    /// <inheritdoc/>
    public async Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel)
    {
        // A ticket the game got itself (its own backend issues them).
        if (context.Parameter("ticket") is { } given) return Credential.FromText(given);
        string service = context.Settings.Require("serviceUrl").TrimEnd('/');
        AuthHttp.RequireHttps(service, "serviceUrl");

        if (context.Parameter("email") is { } email && context.Parameter("password") is { } password)
        {
            var answer = await PostAsync(context, $"{service}/api/login", new JsonObject
            {
                ["email"] = email,
                ["password"] = password,
                ["gameId"] = context.Game.Id,
            }, cancel);
            return Keep(context, answer);
        }

        string? refresh = context.Parameter("refreshToken") ?? context.Store.LoadText(RefreshKey);
        if (refresh is null) return null;  // the login screen asks for the email and password
        try
        {
            var answer = await PostAsync(context, $"{service}/api/refresh", new JsonObject { ["refreshToken"] = refresh, ["gameId"] = context.Game.Id }, cancel);
            return Keep(context, answer);
        }
        catch (AuthException ex) when (ex.Code is "invalid_refresh_token" or RejectCodes.AuthExpired or RejectCodes.AuthFailed)
        {
            context.Store.Delete(RefreshKey);  // signed out elsewhere, expired, revoked: sign in again
            return null;
        }
    }

    /// <inheritdoc/>
    public async Task SignOutAsync(AcquireContext context)
    {
        string? refresh = context.Store.LoadText(RefreshKey);
        context.Store.Delete(RefreshKey);
        if (refresh is null || context.Settings.Text("serviceUrl") is not { } service) return;
        try
        {
            using var cancel = new CancellationTokenSource(TimeSpan.FromSeconds(5));
            await PostAsync(context, $"{service.TrimEnd('/')}/api/logout", new JsonObject { ["refreshToken"] = refresh }, cancel.Token);
        }
        catch (Exception ex) when (ex is AuthException or HttpRequestException or OperationCanceledException)
        {
            Log.Info($"auth: the account service did not confirm the sign-out ({ex.Message}); the token is forgotten here");
        }
    }

    private static Credential Keep(AcquireContext context, JsonObject answer)
    {
        string ticket = (string?)answer["ticket"] ?? throw new AuthException(RejectCodes.AuthFailed, "the account service sent no ticket");
        if ((string?)answer["refreshToken"] is { Length: > 0 } refresh) context.Store.SaveText(RefreshKey, refresh);
        return Credential.FromText(ticket, (string?)answer["account"]?["name"]);
    }

    private static async Task<JsonObject> PostAsync(AcquireContext context, string url, JsonObject body, CancellationToken cancel)
    {
        using var response = await context.Http.PostAsync(url, AuthHttp.Json(body), cancel);
        JsonObject? answer = null;
        try { answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel); }
        catch (System.Text.Json.JsonException) { }
        if (response.IsSuccessStatusCode && answer is not null) return answer;
        string code = (string?)answer?["error"] ?? response.StatusCode switch
        {
            HttpStatusCode.Unauthorized => "invalid_credentials",
            HttpStatusCode.TooManyRequests => "account_locked",
            _ => RejectCodes.AuthUnavailable,
        };
        throw new AuthException(code, (string?)answer?["message"] ?? $"the account service answered {(int)response.StatusCode}");
    }

    // ------------------------------------------------------------------ keys

    /// <summary>A new key pair for an account service: the private key (PEM, PKCS#8: keep it secret, on the service only) and the public one (PEM: Project Settings → Auth).</summary>
    public static (string PrivateKeyPem, string PublicKeyPem) GenerateKeys()
    {
        using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        return (key.ExportPkcs8PrivateKeyPem(), key.ExportSubjectPublicKeyInfoPem());
    }
}
