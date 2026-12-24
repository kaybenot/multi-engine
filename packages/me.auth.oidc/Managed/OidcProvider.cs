using System.Collections.Concurrent;
using System.Diagnostics;
using System.Net;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// Sign-in with an OpenID Connect or JWT service (provider "oidc"): Supabase, Firebase, Auth0,
/// Keycloak, Amazon Cognito, Epic Online Services Connect, Google, Apple, or any other that signs
/// its tokens with published keys. The server checks a token with the service's keys (discovery,
/// JWKS cached and refreshed when the service rotates them): signature, issuer, audience, expiry.
/// </summary>
/// <remarks>
/// <para>Settings (<c>providers.oidc</c>): <c>preset</c> (<see cref="OidcPresets"/>) and its parameters, or
/// <c>issuer</c> (discovery at issuer/.well-known/openid-configuration), <c>jwksUri</c>, <c>audience</c> (or
/// <c>audiences</c>), <c>audienceClaim</c>, <c>algorithms</c>, <c>idClaim</c> (default "sub"), <c>idPrefix</c> (default
/// "oidc:&lt;issuer&gt;|"), <c>nameClaims</c>, <c>copyClaims</c> (default email, email_verified), <c>clockSkew</c> (s),
/// <c>requireVerifiedEmail</c>; <c>jwtSecret</c> (server only) for services that sign with a secret (HS256).</para>
/// <para>The client gets a token in one of these ways: the game passes one it got from the service's SDK
/// (<c>Auth.LoginWithTokenAsync("oidc", token)</c>); an email and a password (presets supabase and firebase);
/// the system browser (authorization code + PKCE, a redirect to http://127.0.0.1:&lt;port&gt;; settings
/// <c>clientId</c>, <c>scopes</c>, <c>redirectPort</c>); a device code (<c>"flow": "device"</c>: the player types a code
/// on a website, <c>Auth.Prompt</c> shows it). A refresh token is kept encrypted and used silently next time.</para>
/// </remarks>
public sealed class OidcProvider : IAuthProvider
{
    /// <summary>"oidc".</summary>
    public const string ProviderId = "oidc";
    private const string RefreshKey = "refresh";

    /// <summary>Opens a URL in the player's browser (tests replace it). A process started for an AI assistant in the
    /// background (ME_BACKGROUND=1: the editor's --background and the games it starts) only logs the address: no
    /// browser window pops up over what the user is doing.</summary>
    public static Func<Uri, Task> OpenBrowser { get; set; } = uri =>
    {
        if (Environment.GetEnvironmentVariable("ME_BACKGROUND") == "1")
        {
            Log.Info($"oidc: sign in at {uri} (not opened: the game runs in the background)");
            return Task.CompletedTask;
        }
        Process.Start(new ProcessStartInfo(uri.ToString()) { UseShellExecute = true })?.Dispose();
        return Task.CompletedTask;
    };

    /// <inheritdoc/>
    public string Id => ProviderId;

    /// <inheritdoc/>
    public IReadOnlyCollection<string> ServerOnlySettings => ["jwtSecret", "clientSecret"];

    // ------------------------------------------------------------------ the server

    /// <inheritdoc/>
    public async Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        var settings = OidcPresets.Resolve(context.Settings);
        var jwt = Jwt.Parse(context.CredentialText);
        var issuers = settings.List("issuers").ToList();
        if (settings.Text("issuer") is { } issuer) issuers.Insert(0, issuer);
        var audiences = settings.List("audiences").ToList();
        if (settings.Text("audience") is { } audience) audiences.Insert(0, audience);
        if (audiences.Count == 0)
            throw new AuthException(RejectCodes.AuthNotConfigured, "Project Settings → Auth → oidc: set the audience (the client id or API the tokens are for)");

        var keys = new List<JwtKey>();
        var algorithms = settings.List("algorithms").ToList();
        if (algorithms.Count == 0) algorithms = ["RS256", "RS384", "RS512", "PS256", "PS384", "PS512", "ES256", "ES384", "ES512"];
        if (settings.Text("jwtSecret") is { } secret && jwt.Algorithm == "HS256")
        {
            keys.Add(JwtKey.FromSecret(secret));
            if (!algorithms.Contains("HS256")) algorithms.Add("HS256");
        }
        else
        {
            algorithms.Remove("HS256");  // never with a public key
            string jwks = settings.Text("jwksUri") ?? (await OidcDiscovery.GetAsync(Single(issuers), cancel)).JwksUri;
            keys.AddRange(await JwksCache.Shared.KeysAsync(jwks, jwt.KeyId, cancel));
        }
        var rules = new JwtRules
        {
            Issuers = issuers,
            Audiences = audiences,
            AudienceClaim = settings.Text("audienceClaim") ?? "aud",
            Algorithms = algorithms,
            ClockSkew = TimeSpan.FromSeconds(settings.Number("clockSkew") ?? 60),
        };
        if (JwtValidator.Check(jwt, keys, rules) is { } refused) return refused;

        string id = Path(jwt.Payload, settings.Text("idClaim") ?? "sub") ?? "";
        if (id.Length == 0) return Verdict.Reject(RejectCodes.AuthFailed, "the token names no user");
        var claims = new Dictionary<string, string>(StringComparer.Ordinal);
        var copy = settings.List("copyClaims");
        foreach (string name in copy.Count > 0 ? copy : ["email", "email_verified"])
            if (Path(jwt.Payload, name) is { } value) claims[name] = value;
        if (settings.Bool("requireVerifiedEmail") == true && Path(jwt.Payload, "email_verified") != "true")
            return Verdict.Reject(RejectCodes.Rejected, "confirm your email address first");
        if (jwt.Claim("iss") is { } iss) claims["iss"] = iss;
        string displayName = "";
        var nameClaims = settings.List("nameClaims");
        foreach (string name in nameClaims.Count > 0 ? nameClaims : ["name", "preferred_username", "nickname", "email"])
            if (Path(jwt.Payload, name) is { Length: > 0 } n)
            {
                displayName = n;
                break;
            }
        string prefix = settings.TextOr("idPrefix", $"oidc:{jwt.Claim("iss") ?? ""}|");
        return Verdict.Accept(prefix + id, displayName, claims, ProviderId);
    }

    private static string Single(IReadOnlyList<string> issuers) => issuers.FirstOrDefault(i => i.StartsWith("http", StringComparison.Ordinal))
        ?? throw new AuthException(RejectCodes.AuthNotConfigured, "Project Settings → Auth → oidc: set the issuer (or jwksUri)");

    /// <summary>A claim by a dotted path ("user_metadata.name"), as text; null when missing.</summary>
    internal static string? Path(JsonObject payload, string path)
    {
        JsonNode? node = payload[path];  // names with dots of their own ("cognito:username" has none, but some do)
        if (node is null)
        {
            node = payload;
            foreach (string part in path.Split('.')) node = node is JsonObject o ? o[part] : null;
        }
        return node switch
        {
            null => null,
            JsonValue v when v.TryGetValue(out string? s) => s,
            JsonValue v when v.TryGetValue(out bool b) => b ? "true" : "false",
            var other => other.ToJsonString(),
        };
    }

    // ------------------------------------------------------------------ the client

    /// <inheritdoc/>
    public async Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel)
    {
        if (context.Parameter("token") is { } given) return Credential.FromText(given);  // from the service's SDK
        var settings = OidcPresets.Resolve(context.Settings);

        if (context.Parameter("email") is { } email && context.Parameter("password") is { } password)
            return Keep(context, settings, await PasswordAsync(settings, email, password, cancel));

        if (context.Store.LoadText(RefreshKey) is { } refresh)
        {
            try { return Keep(context, settings, await RefreshAsync(settings, refresh, cancel)); }
            catch (AuthException ex) when (ex.Code is not (RejectCodes.AuthNotConfigured or RejectCodes.AuthUnavailable))  // (a service that is down: the sign-in stays)
            {
                Log.Info($"auth: oidc: the stored sign-in no longer works ({ex.Message})");
                context.Store.Delete(RefreshKey);
            }
        }
        if (!context.Interactive) return null;
        if (settings.Text("password") is not null && context.Parameter("browser") is null)
            return null;  // presets with email + password: the login screen asks for them
        var tokens = settings.Text("flow") == "device" ? await DeviceCodeAsync(context, settings, cancel) : await BrowserAsync(settings, cancel);
        return Keep(context, settings, tokens);
    }

    /// <inheritdoc/>
    public Task SignOutAsync(AcquireContext context)
    {
        context.Store.Delete(RefreshKey);
        return Task.CompletedTask;
    }

    private static Credential Keep(AcquireContext context, ProviderSettings settings, JsonObject tokens)
    {
        if (((string?)tokens["refresh_token"] ?? (string?)tokens["refreshToken"]) is { Length: > 0 } refresh) context.Store.SaveText(RefreshKey, refresh);
        string kind = settings.Text("tokenType") ?? "id_token";
        string? token = (string?)tokens[kind] ?? (string?)tokens["idToken"] ?? (string?)tokens["id_token"] ?? (string?)tokens["access_token"];
        if (token is null) throw new AuthException(RejectCodes.AuthFailed, $"the service sent no {kind}");
        string? name = null;
        try { name = Jwt.Parse(token) is var jwt ? jwt.Claim("name") ?? jwt.Claim("email") : null; }
        catch (AuthException) { }
        return Credential.FromText(token, name);
    }

    // Email + password of services that have it (no browser): Supabase, Firebase.
    private static async Task<JsonObject> PasswordAsync(ProviderSettings settings, string email, string password, CancellationToken cancel)
    {
        string apiKey = settings.Require("apiKey");
        switch (settings.Text("password"))
        {
            case "supabase":
            {
                var request = new HttpRequestMessage(HttpMethod.Post, $"{settings.Require("url").TrimEnd('/')}/auth/v1/token?grant_type=password")
                {
                    Content = AuthHttp.Json(new JsonObject { ["email"] = email, ["password"] = password }),
                };
                request.Headers.Add("apikey", apiKey);
                return await SendAsync(request, cancel);
            }
            case "firebase":
                return await SendAsync(new HttpRequestMessage(HttpMethod.Post, $"https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key={Uri.EscapeDataString(apiKey)}")
                {
                    Content = AuthHttp.Json(new JsonObject { ["email"] = email, ["password"] = password, ["returnSecureToken"] = true }),
                }, cancel);
            default:
                throw new AuthException(RejectCodes.AuthNotConfigured, "this oidc service signs in in the browser, not with a password");
        }
    }

    private static async Task<JsonObject> RefreshAsync(ProviderSettings settings, string refresh, CancellationToken cancel)
    {
        switch (settings.Text("password"))
        {
            case "supabase":
            {
                var request = new HttpRequestMessage(HttpMethod.Post, $"{settings.Require("url").TrimEnd('/')}/auth/v1/token?grant_type=refresh_token")
                {
                    Content = AuthHttp.Json(new JsonObject { ["refresh_token"] = refresh }),
                };
                request.Headers.Add("apikey", settings.Require("apiKey"));
                return await SendAsync(request, cancel);
            }
            case "firebase":
                return await SendAsync(new HttpRequestMessage(HttpMethod.Post, $"https://securetoken.googleapis.com/v1/token?key={Uri.EscapeDataString(settings.Require("apiKey"))}")
                {
                    Content = new FormUrlEncodedContent(new Dictionary<string, string> { ["grant_type"] = "refresh_token", ["refresh_token"] = refresh }),
                }, cancel);
            default:
            {
                var endpoints = await EndpointsAsync(settings, cancel);
                return await SendAsync(new HttpRequestMessage(HttpMethod.Post, endpoints.TokenEndpoint)
                {
                    Content = new FormUrlEncodedContent(new Dictionary<string, string>
                    {
                        ["grant_type"] = "refresh_token",
                        ["refresh_token"] = refresh,
                        ["client_id"] = settings.Require("clientId"),
                    }),
                }, cancel);
            }
        }
    }

    // Authorization code + PKCE (RFC 7636) in the system browser, the answer to a loopback redirect (RFC 8252).
    private static async Task<JsonObject> BrowserAsync(ProviderSettings settings, CancellationToken cancel)
    {
        var endpoints = await EndpointsAsync(settings, cancel);
        string authorize = endpoints.AuthorizationEndpoint ?? throw new AuthException(RejectCodes.AuthNotConfigured, "the service has no authorization endpoint");
        string clientId = settings.Require("clientId");
        string verifier = Base64Url.Encode(RandomNumberGenerator.GetBytes(32));
        string challenge = Base64Url.Encode(SHA256.HashData(Encoding.ASCII.GetBytes(verifier)));
        string state = Base64Url.Encode(RandomNumberGenerator.GetBytes(16));
        using var loopback = new LoopbackRedirect((int)(settings.Number("redirectPort") ?? 0));
        string redirect = loopback.RedirectUri;
        var query = new Dictionary<string, string>
        {
            ["response_type"] = "code",
            ["client_id"] = clientId,
            ["redirect_uri"] = redirect,
            ["scope"] = settings.Text("scopes") ?? "openid profile email offline_access",
            ["state"] = state,
            ["code_challenge"] = challenge,
            ["code_challenge_method"] = "S256",
        };
        if (settings.Text("audienceParameter") is { } api) query["audience"] = api;  // Auth0 APIs
        var url = new Uri(authorize + (authorize.Contains('?') ? "&" : "?") + string.Join("&", query.Select(p => $"{p.Key}={Uri.EscapeDataString(p.Value)}")));
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancel);
        timeout.CancelAfter(TimeSpan.FromMinutes(5));
        var waiting = loopback.WaitAsync(timeout.Token);  // listening before the browser can come back
        await OpenBrowser(url);
        var answer = await waiting;
        if (answer.GetValueOrDefault("state") != state) throw new AuthException(RejectCodes.AuthFailed, "the browser's answer is not for this sign-in");
        if (answer.GetValueOrDefault("error") is { } error) throw new AuthException("cancelled", $"the service said: {error}");
        string code = answer.GetValueOrDefault("code") ?? throw new AuthException(RejectCodes.AuthFailed, "no authorization code");
        return await SendAsync(new HttpRequestMessage(HttpMethod.Post, endpoints.TokenEndpoint)
        {
            Content = new FormUrlEncodedContent(new Dictionary<string, string>
            {
                ["grant_type"] = "authorization_code",
                ["code"] = code,
                ["redirect_uri"] = redirect,
                ["client_id"] = clientId,
                ["code_verifier"] = verifier,
            }),
        }, cancel);
    }

    // Device authorization grant (RFC 8628): consoles, a TV, a server-less tool.
    private static async Task<JsonObject> DeviceCodeAsync(AcquireContext context, ProviderSettings settings, CancellationToken cancel)
    {
        var endpoints = await EndpointsAsync(settings, cancel);
        string clientId = settings.Require("clientId");
        var start = await SendAsync(new HttpRequestMessage(HttpMethod.Post, endpoints.DeviceAuthorizationEndpoint
                                                           ?? throw new AuthException(RejectCodes.AuthNotConfigured, "the service has no device authorization endpoint"))
        {
            Content = new FormUrlEncodedContent(new Dictionary<string, string> { ["client_id"] = clientId, ["scope"] = settings.Text("scopes") ?? "openid profile email offline_access" }),
        }, cancel);
        string device = (string?)start["device_code"] ?? throw new AuthException(RejectCodes.AuthFailed, "no device code");
        var expires = AuthClock.Now.AddSeconds((double?)start["expires_in"] ?? 600);
        string? uri = (string?)start["verification_uri_complete"] ?? (string?)start["verification_uri"];
        context.ShowPrompt(new AuthPrompt($"Go to {uri} and enter the code {(string?)start["user_code"]}", (string?)start["user_code"], uri, expires));
        try
        {
            double interval = (double?)start["interval"] ?? 5;
            while (AuthClock.Now < expires)
            {
                await Task.Delay(TimeSpan.FromSeconds(interval), cancel);
                using var response = await AuthHttp.Client.PostAsync(endpoints.TokenEndpoint, new FormUrlEncodedContent(new Dictionary<string, string>
                {
                    ["grant_type"] = "urn:ietf:params:oauth:grant-type:device_code",
                    ["device_code"] = device,
                    ["client_id"] = clientId,
                }), cancel);
                var answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel) ?? new JsonObject();
                if (response.IsSuccessStatusCode) return answer;
                switch ((string?)answer["error"])
                {
                    case "authorization_pending": continue;
                    case "slow_down": interval += 5; continue;
                    case "access_denied": throw new AuthException("cancelled", "the sign-in was refused on the website");
                    default: throw new AuthException(RejectCodes.AuthFailed, (string?)answer["error_description"] ?? (string?)answer["error"] ?? "the device code did not work");
                }
            }
            throw new AuthException(RejectCodes.AuthExpired, "the device code expired");
        }
        finally
        {
            context.ShowPrompt(null);
        }
    }

    private static async Task<OidcDiscovery.Document> EndpointsAsync(ProviderSettings settings, CancellationToken cancel)
    {
        if (settings.Text("tokenEndpoint") is { } token)
            return new OidcDiscovery.Document(settings.Text("jwksUri") ?? "", settings.Text("authorizationEndpoint"), token, settings.Text("deviceAuthorizationEndpoint"));
        var issuers = settings.List("issuers").ToList();
        if (settings.Text("issuer") is { } issuer) issuers.Insert(0, issuer);
        return await OidcDiscovery.GetAsync(Single(issuers), cancel);
    }

    private static async Task<JsonObject> SendAsync(HttpRequestMessage request, CancellationToken cancel)
    {
        AuthHttp.RequireHttps(request.RequestUri!.ToString(), "the service URL");
        using (request)
        using (var response = await AuthHttp.Client.SendAsync(request, cancel))
        {
            JsonObject? answer = null;
            try { answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel); }
            catch (System.Text.Json.JsonException) { }
            if (response.IsSuccessStatusCode && answer is not null) return answer;
            string message = (string?)answer?["error_description"] ?? (string?)answer?["msg"] ?? (string?)answer?["error"]?["message"]
                             ?? (string?)answer?["error"] ?? $"the service answered {(int)response.StatusCode}";
            string code = response.StatusCode is HttpStatusCode.BadRequest or HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden
                ? message.Contains("INVALID", StringComparison.OrdinalIgnoreCase) || message.Contains("invalid", StringComparison.OrdinalIgnoreCase) ? "invalid_credentials" : RejectCodes.AuthFailed
                : RejectCodes.AuthUnavailable;
            throw new AuthException(code, message);
        }
    }
}

/// <summary>OpenID Connect discovery documents (issuer/.well-known/openid-configuration), cached for an hour.</summary>
internal static class OidcDiscovery
{
    public sealed record Document(string JwksUri, string? AuthorizationEndpoint, string TokenEndpoint, string? DeviceAuthorizationEndpoint);

    private static readonly ConcurrentDictionary<string, (Document Doc, DateTimeOffset At)> s_cache = new(StringComparer.Ordinal);

    public static async Task<Document> GetAsync(string issuer, CancellationToken cancel)
    {
        if (s_cache.TryGetValue(issuer, out var hit) && AuthClock.Now - hit.At < TimeSpan.FromHours(1)) return hit.Doc;
        var uri = AuthHttp.RequireHttps(issuer.TrimEnd('/') + "/.well-known/openid-configuration", "the issuer");
        var json = await AuthHttp.Client.GetFromJsonAsync<JsonObject>(uri, cancel) ?? throw new HttpRequestException("an empty discovery document");
        var doc = new Document((string?)json["jwks_uri"] ?? throw new HttpRequestException("the discovery document has no jwks_uri"),
                               (string?)json["authorization_endpoint"], (string?)json["token_endpoint"] ?? "", (string?)json["device_authorization_endpoint"]);
        s_cache[issuer] = (doc, AuthClock.Now);
        return doc;
    }

    public static void Clear() => s_cache.Clear();
}

/// <summary>
/// A one-request HTTP server on 127.0.0.1 and a free port: where the browser comes back after the
/// player signed in (RFC 8252 loopback redirect). A raw socket, so it needs no URL reservation.
/// </summary>
internal sealed class LoopbackRedirect : IDisposable
{
    private readonly TcpListener _listener;

    public LoopbackRedirect(int port)
    {
        _listener = new TcpListener(IPAddress.Loopback, port);
        _listener.Start();
        RedirectUri = $"http://127.0.0.1:{((IPEndPoint)_listener.LocalEndpoint).Port}/callback";
    }

    public string RedirectUri { get; }

    /// <summary>The query of the first request to /callback.</summary>
    public async Task<Dictionary<string, string>> WaitAsync(CancellationToken cancel)
    {
        // Every connection on its own: browsers open some in advance and send nothing on them.
        using var stop = CancellationTokenSource.CreateLinkedTokenSource(cancel);
        var answer = new TaskCompletionSource<Dictionary<string, string>>(TaskCreationOptions.RunContinuationsAsynchronously);
        using var cancelled = cancel.Register(() => answer.TrySetCanceled(cancel));
        _ = AcceptAsync();
        try { return await answer.Task; }
        finally { stop.Cancel(); }

        async Task AcceptAsync()
        {
            try
            {
                while (true) _ = ServeAsync(await _listener.AcceptTcpClientAsync(stop.Token));
            }
            catch (OperationCanceledException) { }
            catch (Exception ex) { answer.TrySetException(ex); }
        }

        async Task ServeAsync(TcpClient client)
        {
            try
            {
                if (await ReadAsync(client, stop.Token) is { } query) answer.TrySetResult(query);
            }
            catch (Exception ex) when (ex is IOException or SocketException or OperationCanceledException or ObjectDisposedException or UriFormatException) { }
        }
    }

    // One connection: the query of a request to /callback, null for anything else.
    private static async Task<Dictionary<string, string>?> ReadAsync(TcpClient client, CancellationToken cancel)
    {
        using (client)
        {
            using var stream = client.GetStream();
            var buffer = new byte[8192];
            int length = 0;
            while (length < buffer.Length)
            {
                int n = await stream.ReadAsync(buffer.AsMemory(length), cancel);
                if (n == 0) break;
                length += n;
                if (Encoding.ASCII.GetString(buffer, 0, length).Contains("\r\n\r\n")) break;
            }
            string request = Encoding.ASCII.GetString(buffer, 0, length);
            string target = request.Split(' ').ElementAtOrDefault(1) ?? "";
            if (!target.StartsWith("/callback", StringComparison.Ordinal))
            {
                if (target.Length > 0) await Reply(stream, "404 Not Found", "", cancel);  // a favicon, a probe
                return null;
            }
            var query = new Dictionary<string, string>(StringComparer.Ordinal);
            int q = target.IndexOf('?');
            if (q >= 0)
                foreach (string pair in target[(q + 1)..].Split('&', StringSplitOptions.RemoveEmptyEntries))
                {
                    int eq = pair.IndexOf('=');
                    string key = Uri.UnescapeDataString(eq < 0 ? pair : pair[..eq]);
                    query[key] = eq < 0 ? "" : Uri.UnescapeDataString(pair[(eq + 1)..].Replace('+', ' '));
                }
            await Reply(stream, "200 OK", "<!doctype html><meta charset=utf-8><title>Signed in</title><body style=\"font-family:sans-serif;margin:3em\"><p>You can close this tab and go back to the game.</p><p>Możesz zamknąć tę kartę i wrócić do gry.</p>", cancel);
            return query;
        }
    }

    private static async Task Reply(NetworkStream stream, string status, string html, CancellationToken cancel)
    {
        byte[] body = Encoding.UTF8.GetBytes(html);
        byte[] head = Encoding.ASCII.GetBytes($"HTTP/1.1 {status}\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {body.Length}\r\nConnection: close\r\n\r\n");
        await stream.WriteAsync(head, cancel);
        await stream.WriteAsync(body, cancel);
    }

    public void Dispose() => _listener.Stop();
}
