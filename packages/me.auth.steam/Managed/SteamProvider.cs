using System.Globalization;
using System.Net.Http.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// Steam accounts (provider "steam"). The client asks the running Steam client for a ticket for the
/// Web API (GetAuthTicketForWebApi); the game server checks it with the Steam Web API
/// (ISteamUserAuth/AuthenticateUserTicket) and gets the SteamID, the license owner and bans. The
/// account is <c>steam:&lt;SteamID64&gt;</c>, the display name the Steam persona name.
/// </summary>
/// <remarks>
/// <para>Settings (<c>providers.steam</c>): <c>appId</c> (480 = Spacewar, for tests; default: the one of Project Settings → Steam), <c>webApiKey</c> (server only: a
/// publisher Web API key, as <c>${STEAM_WEB_API_KEY}</c>), <c>identity</c> (default "multi-engine": the same on both
/// sides), <c>sdkPath</c> or <c>library</c> (the client's Steamworks SDK or steam_api64.dll), <c>apiHost</c> (default
/// https://partner.steam-api.com), <c>fetchName</c> (default true), <c>denyVacBanned</c>, <c>denyFamilySharing</c>
/// (default false), <c>denyPublisherBanned</c> (default true).</para>
/// <para>Claims: <c>steam.owner</c> (the SteamID that owns the license), <c>steam.familyShared</c>,
/// <c>steam.vacBanned</c>, <c>steam.publisherBanned</c>.</para>
/// <para>A game that already runs the Steam API itself (Steamworks.NET, Facepunch.Steamworks) passes its own
/// Web API ticket: <c>Auth.LoginAsync("steam", new() { ["ticket"] = hex })</c>; set <c>"initSteam": false</c>.</para>
/// </remarks>
public sealed class SteamProvider : IAuthProvider
{
    /// <summary>"steam".</summary>
    public const string ProviderId = "steam";

    /// <inheritdoc/>
    public string Id => ProviderId;

    /// <inheritdoc/>
    public IReadOnlyCollection<string> ServerOnlySettings => ["webApiKey"];

    private static string Identity(ProviderSettings settings) => settings.Text("identity") ?? "multi-engine";

    /// <summary>The client of a build gets the Steam library of the SDK (sdkPath / library) for its platform.</summary>
    public IEnumerable<BuildFile> BuildFiles(ProviderSettings settings, string side, string platform)
    {
        if (side != "client" || settings.Bool("initSteam") == false) yield break;
        (string folder, string name) = platform switch
        {
            "Linux" => ("linux64", "libsteam_api.so"),
            "macOS" or "MacOS" => ("osx", "libsteam_api.dylib"),
            _ => ("win64", "steam_api64.dll"),
        };
        string? from = settings.Text("sdkPath") is { } sdk ? Path.Combine(sdk, "redistributable_bin", folder, name)
                       : Environment.GetEnvironmentVariable("ME_STEAMWORKS_SDK") is { Length: > 0 } env ? Path.Combine(env, "redistributable_bin", folder, name)
                       : settings.Text("library") ?? (Steamworks.SteamBuild.Library(platform).From);  // Project Settings → Steam
        if (from is null || !File.Exists(from))
            throw new AuthException(RejectCodes.AuthNotConfigured,
                $"the Steam library for {platform} is not there ({from ?? "set Project Settings → Auth → steam → sdkPath"}): the client could not sign in with Steam");
        yield return new BuildFile(from, name, "Steamworks SDK");
    }

    // ------------------------------------------------------------------ the client

    /// <inheritdoc/>
    public async Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel)
    {
        if (context.Parameter("ticket") is { } given) return Credential.FromText(given);
        if (context.Settings.Bool("initSteam") == false) return null;  // the game passes tickets itself
        // The Steam client has one user, the first player. The others on the screen (LocalPlayers) sign in another way:
        // the same account twice would throw the first player out.
        if (context.ClientIndex > 0 && !MultiEngine.Editor.EditorApplication.IsEditor)
            return context.Interactive ? throw new AuthException("steam_first_player_only", "Steam signs in only the first player of a screen") : null;
        uint appId = (uint)(context.Settings.Number("appId") ?? 0);  // 0: the one of Project Settings → Steam
        try { SteamClient.Load(context.Settings, appId); }
        catch (AuthException) when (!context.Interactive)
        {
            return null;  // no Steam now: other providers, or the login screen (which shows why when the player picks Steam)
        }
        return Credential.FromText(await SteamClient.TicketForWebApiAsync(Identity(context.Settings), TimeSpan.FromSeconds(10), cancel), SteamClient.PersonaName);
    }

    // ------------------------------------------------------------------ the server

    /// <inheritdoc/>
    public async Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        var settings = context.Settings;
        string ticket = context.CredentialText.Trim();
        if (ticket.Length is 0 or > SteamClient.MaxTicketBytes * 2 || !ticket.All(Uri.IsHexDigit))
            return Verdict.Reject(RejectCodes.AuthFailed, "not a Steam ticket");
        string key = settings.Require("webApiKey");
        uint shared = ProjectSettings.Get("Steam", "appId", 0u);
        string appId = settings.Text("appId") ?? (shared != 0 ? shared.ToString(CultureInfo.InvariantCulture) : settings.Require("appId"));
        string host = (settings.Text("apiHost") ?? "https://partner.steam-api.com").TrimEnd('/');
        AuthHttp.RequireHttps(host, "apiHost");
        string url = $"{host}/ISteamUserAuth/AuthenticateUserTicket/v1/?key={Uri.EscapeDataString(key)}&appid={Uri.EscapeDataString(appId)}" +
                     $"&ticket={ticket}&identity={Uri.EscapeDataString(Identity(settings))}";
        using var response = await context.Http.GetAsync(url, cancel);
        if ((int)response.StatusCode is 401 or 403)
            throw new AuthException(RejectCodes.AuthNotConfigured, "the Steam Web API refused the key (a publisher key for this app id is needed)");
        if (!response.IsSuccessStatusCode) throw new HttpRequestException($"the Steam Web API answered {(int)response.StatusCode}");
        var answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel);
        if (answer?["response"]?["error"] is JsonObject error)
            return Verdict.Reject(RejectCodes.AuthFailed, $"Steam: {(string?)error["errordesc"]} ({(int?)error["errorcode"]})");
        if (answer?["response"]?["params"] is not JsonObject p || (string?)p["result"] != "OK")
            return Verdict.Reject(RejectCodes.AuthFailed, "Steam did not accept the ticket");

        string steamId = (string?)p["steamid"] ?? "";
        if (steamId.Length == 0 || !ulong.TryParse(steamId, NumberStyles.None, CultureInfo.InvariantCulture, out _))
            return Verdict.Reject(RejectCodes.AuthFailed, "Steam gave no SteamID");
        string owner = (string?)p["ownersteamid"] ?? steamId;
        bool vac = (bool?)p["vacbanned"] == true, publisher = (bool?)p["publisherbanned"] == true, borrowed = owner != steamId;
        if (publisher && settings.Bool("denyPublisherBanned") != false) return Verdict.Reject(RejectCodes.Banned, "this Steam account is banned from the game");
        if (vac && settings.Bool("denyVacBanned") == true) return Verdict.Reject(RejectCodes.Banned, "VAC-banned accounts cannot join this server");
        if (borrowed && settings.Bool("denyFamilySharing") == true) return Verdict.Reject(RejectCodes.Rejected, "a family-shared copy cannot join this server");

        var claims = new Dictionary<string, string>
        {
            ["steam.owner"] = owner,
            ["steam.familyShared"] = borrowed ? "true" : "false",
            ["steam.vacBanned"] = vac ? "true" : "false",
            ["steam.publisherBanned"] = publisher ? "true" : "false",
        };
        string name = settings.Bool("fetchName") == false ? "" : await PersonaNameAsync(context, host, key, steamId, cancel);
        return Verdict.Accept("steam:" + steamId, name, claims, ProviderId);
    }

    private static async Task<string> PersonaNameAsync(VerifyContext context, string host, string key, string steamId, CancellationToken cancel)
    {
        // The name is a courtesy: the player is verified without it.
        try
        {
            var answer = await context.Http.GetFromJsonAsync<JsonObject>(
                $"{host}/ISteamUser/GetPlayerSummaries/v2/?key={Uri.EscapeDataString(key)}&steamids={steamId}", cancel);
            return (string?)answer?["response"]?["players"]?[0]?["personaname"] ?? "";
        }
        catch (Exception ex) when (ex is HttpRequestException or System.Text.Json.JsonException or TaskCanceledException && !cancel.IsCancellationRequested)
        {
            Log.Info($"auth: steam: no persona name for {steamId} ({ex.Message})");
            return "";
        }
    }
}
