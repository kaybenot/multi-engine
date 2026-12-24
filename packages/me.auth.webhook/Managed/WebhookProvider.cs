using System.Collections.Concurrent;
using System.Net;
using System.Net.Http.Json;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// Sign-in through a backend of yours (provider "webhook"): the game server sends the player's
/// token to a URL and gets back yes or no and the account. For services without JWTs and for studio
/// backends that already know their players. The client passes the token it got
/// (<c>Auth.LoginWithTokenAsync("webhook", token)</c>).
/// </summary>
/// <remarks>
/// <para>Settings (<c>providers.webhook</c>): <c>url</c> (https; http only to localhost), <c>secret</c> (server only:
/// sent as <c>Authorization: Bearer</c>, so the backend knows the request is from your game server),
/// <c>idPrefix</c> (default "webhook:"; "" takes the backend's ids as they are), <c>timeout</c> (s, default 5),
/// <c>retries</c> (default 1: only when the backend did not answer or answered 5xx), <c>cacheSeconds</c>
/// (default 0: the same token is asked about again).</para>
/// <para>The request: <c>POST url</c> with <c>{"token": "...", "gameId": "...", "player": 3}</c>. The answer:
/// <c>{"ok": true, "accountId": "42", "displayName": "Ala", "claims": {"tier": "gold"}}</c> or
/// <c>{"ok": false, "code": "banned", "reason": "..."}</c>.</para>
/// <para><c>"mode": "playfab"</c> checks a PlayFab session ticket with PlayFab itself (Server API
/// AuthenticateSessionTicket; settings <c>titleId</c> and <c>secretKey</c>, server only): no backend of yours.</para>
/// </remarks>
public sealed class WebhookProvider : IAuthProvider
{
    /// <summary>"webhook".</summary>
    public const string ProviderId = "webhook";

    private static readonly ConcurrentDictionary<string, (Verdict Verdict, DateTimeOffset Until)> s_cache = new(StringComparer.Ordinal);

    /// <inheritdoc/>
    public string Id => ProviderId;

    /// <inheritdoc/>
    public IReadOnlyCollection<string> ServerOnlySettings => ["secret", "secretKey", "url"];

    /// <inheritdoc/>
    public Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel) =>
        Task.FromResult(context.Parameter("token") is { } token ? Credential.FromText(token) : null);

    /// <inheritdoc/>
    public async Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        var settings = context.Settings;
        string token = context.CredentialText;
        if (token.Length == 0) return Verdict.Reject(RejectCodes.AuthFailed, "no token");
        double cacheSeconds = settings.Number("cacheSeconds") ?? 0;
        string cacheKey = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(token)));
        if (cacheSeconds > 0 && s_cache.TryGetValue(cacheKey, out var hit) && hit.Until > AuthClock.Now) return hit.Verdict;

        bool playfab = settings.Text("mode") == "playfab";
        int retries = (int)Math.Clamp(settings.Number("retries") ?? 1, 0, 5);
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancel);
        timeout.CancelAfter(TimeSpan.FromSeconds(Math.Clamp(settings.Number("timeout") ?? 5, 1, 60)));
        for (int attempt = 0; ; attempt++)
        {
            try
            {
                Verdict verdict = playfab ? await PlayFabAsync(context, token, timeout.Token) : await AskAsync(context, token, timeout.Token);
                if (verdict.Accepted && cacheSeconds > 0)
                {
                    foreach (var (key, old) in s_cache)  // (as many as players signed in within cacheSeconds)
                        if (old.Until <= AuthClock.Now) s_cache.TryRemove(key, out _);
                    s_cache[cacheKey] = (verdict, AuthClock.Now.AddSeconds(cacheSeconds));
                }
                return verdict;
            }
            catch (Exception ex) when (attempt < retries && !cancel.IsCancellationRequested
                                       && ex is HttpRequestException { StatusCode: null or >= HttpStatusCode.InternalServerError })
            {
                await Task.Delay(200 * (attempt + 1), timeout.Token);
            }
        }
    }

    private static async Task<Verdict> AskAsync(VerifyContext context, string token, CancellationToken cancel)
    {
        var settings = context.Settings;
        var url = AuthHttp.RequireHttps(settings.Require("url"), "url");
        using var request = new HttpRequestMessage(HttpMethod.Post, url)
        {
            Content = AuthHttp.Json(new JsonObject { ["token"] = token, ["gameId"] = context.Game.Id, ["player"] = context.Player.Id }),
        };
        if (settings.Text("secret") is { } secret) request.Headers.Authorization = new("Bearer", secret);
        using var response = await context.Http.SendAsync(request, cancel);
        if ((int)response.StatusCode >= 500) throw new HttpRequestException($"the webhook answered {(int)response.StatusCode}", null, response.StatusCode);
        JsonObject? answer = null;
        try { answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel); }
        catch (System.Text.Json.JsonException) { }
        if (answer is null) return Verdict.Reject(RejectCodes.AuthUnavailable, $"the webhook answered {(int)response.StatusCode} without JSON");
        if ((bool?)answer["ok"] != true || !response.IsSuccessStatusCode)
            return Verdict.Reject((string?)answer["code"] ?? RejectCodes.AuthFailed, (string?)answer["reason"] ?? "the backend refused the token");
        string id = (string?)answer["accountId"] ?? "";
        if (id.Length == 0) return Verdict.Reject(RejectCodes.AuthFailed, "the webhook gave no accountId");
        var claims = Verdict.ClaimsFrom(answer["claims"] as JsonObject);
        return Verdict.Accept(settings.TextOr("idPrefix", "webhook:") + id, (string?)answer["displayName"] ?? "", claims, ProviderId);
    }

    // PlayFab: Server/AuthenticateSessionTicket with the title's secret key.
    private static async Task<Verdict> PlayFabAsync(VerifyContext context, string ticket, CancellationToken cancel)
    {
        var settings = context.Settings;
        string title = settings.Require("titleId");
        string url = settings.Text("url") ?? $"https://{title}.playfabapi.com/Server/AuthenticateSessionTicket";
        using var request = new HttpRequestMessage(HttpMethod.Post, AuthHttp.RequireHttps(url, "url"))
        {
            Content = AuthHttp.Json(new JsonObject { ["SessionTicket"] = ticket }),
        };
        request.Headers.Add("X-SecretKey", settings.Require("secretKey"));
        using var response = await context.Http.SendAsync(request, cancel);
        if ((int)response.StatusCode >= 500) throw new HttpRequestException($"PlayFab answered {(int)response.StatusCode}", null, response.StatusCode);
        var answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel);
        var info = answer?["data"]?["UserInfo"] as JsonObject;
        if (!response.IsSuccessStatusCode || info is null || (bool?)answer?["data"]?["IsSessionTicketExpired"] == true)
            return Verdict.Reject(RejectCodes.AuthFailed, (string?)answer?["errorMessage"] ?? "PlayFab did not accept the session ticket");
        string id = (string?)info["PlayFabId"] ?? "";
        if (id.Length == 0) return Verdict.Reject(RejectCodes.AuthFailed, "PlayFab gave no PlayFabId");
        string name = (string?)info["TitleInfo"]?["DisplayName"] ?? (string?)info["Username"] ?? "";
        var claims = new Dictionary<string, string> { ["playfab.title"] = title };
        if ((string?)info["PrivateInfo"]?["Email"] is { } email) claims["email"] = email;
        return Verdict.Accept(settings.TextOr("idPrefix", "playfab:") + id, name, claims, ProviderId);
    }

    internal static void ClearCache() => s_cache.Clear();
}
