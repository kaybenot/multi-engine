using System.Text;
using System.Text.Json.Nodes;
using MultiEngine.Authentication;

namespace MultiEngine.Tests;

// Package me.auth.steam without Steam: the Web API check against a fake, the ticket callback's layout,
// a missing SDK. With ME_TEST_STEAM_SDK (a Steamworks SDK folder) and Steam running it also gets a
// real ticket for app 480 (Spacewar), and checks it when STEAM_WEB_API_KEY is set.
internal static partial class Program
{
    private static async Task AuthSteam()
    {
        const string Ticket = "140000000A0B0C0D";
        using var steam = new TestHttpServer(r =>
        {
            var q = r.Query.Split('&').Select(p => p.Split('=', 2)).ToDictionary(p => p[0], p => Uri.UnescapeDataString(p[1]));
            if (q.GetValueOrDefault("key") != "web-key") return (403, "{}");
            if (r.Path.EndsWith("GetPlayerSummaries/v2/"))
                return TestHttpServer.Json(JsonNode.Parse("""{"response":{"players":[{"personaname":"Gaben"}]}}""")!);
            Check(q["appid"] == "480" && q["identity"] == "multi-engine", "app id and identity are sent");
            return q["ticket"] switch
            {
                Ticket => TestHttpServer.Json(JsonNode.Parse("""{"response":{"params":{"result":"OK","steamid":"76561197960287930","ownersteamid":"76561197960287930","vacbanned":false,"publisherbanned":false}}}""")!),
                "AAAA" => TestHttpServer.Json(JsonNode.Parse("""{"response":{"params":{"result":"OK","steamid":"76561197960287931","ownersteamid":"76561197960287930","vacbanned":true,"publisherbanned":false}}}""")!),
                "BBBB" => TestHttpServer.Json(JsonNode.Parse("""{"response":{"params":{"result":"OK","steamid":"76561197960287932","ownersteamid":"76561197960287932","vacbanned":false,"publisherbanned":true}}}""")!),
                _ => TestHttpServer.Json(JsonNode.Parse("""{"response":{"error":{"errorcode":101,"errordesc":"Invalid ticket"}}}""")!),
            };
        });
        var provider = new SteamProvider();
        var settings = new JsonObject { ["appId"] = 480, ["webApiKey"] = "web-key", ["apiHost"] = steam.Url };
        var ok = VerifyWith(provider, Ticket, settings);
        Check(ok.Account is { AccountId: "steam:76561197960287930", DisplayName: "Gaben", Provider: "steam" }, "a Steam ticket");
        Check(ok.Account!.Claim("steam.familyShared") == "false" && ok.Account.Claim("steam.vacBanned") == "false", "claims");
        var shared = VerifyWith(provider, "AAAA", settings);
        Check(shared.Accepted && shared.Account!.Claim("steam.familyShared") == "true" && shared.Account.Claim("steam.owner") == "76561197960287930"
              && shared.Account.Claim("steam.vacBanned") == "true", "family sharing and VAC are reported");
        var strict = new JsonObject(settings.Select(p => KeyValuePair.Create(p.Key, p.Value?.DeepClone()))) { ["denyVacBanned"] = true };
        Check(VerifyWith(provider, "AAAA", strict).Code == RejectCodes.Banned, "VAC-banned refused when asked");
        Check(VerifyWith(provider, "BBBB", settings).Code == RejectCodes.Banned, "publisher bans refuse by default");
        Check(VerifyWith(provider, "CCCC", settings).Reason.Contains("Invalid ticket"), "Steam's refusal");
        Check(VerifyWith(provider, "not hex!", settings).Code == RejectCodes.AuthFailed, "not a ticket");
        try
        {
            VerifyWith(provider, Ticket, new JsonObject { ["appId"] = 480, ["webApiKey"] = "wrong", ["apiHost"] = steam.Url });
            Check(false, "a wrong key is a setup problem");
        }
        catch (AuthException ex) { Check(ex.Code == RejectCodes.AuthNotConfigured, "a wrong key is a setup problem"); }
        Check(provider.ServerOnlySettings.Contains("webApiKey"), "the Web API key stays on the server");

        // GetTicketForWebApiResponse_t as the Steam client lays it out.
        var callback = new byte[12 + SteamClient.MaxTicketBytes];
        BitConverter.GetBytes(7u).CopyTo(callback, 0);
        BitConverter.GetBytes(1).CopyTo(callback, 4);
        BitConverter.GetBytes(3).CopyTo(callback, 8);
        callback[12] = 0xAB;
        callback[13] = 0x01;
        callback[14] = 0xFF;
        Check(SteamClient.ReadTicketResponse(callback, 7) == "AB01FF", "the ticket from the callback");
        Check(SteamClient.ReadTicketResponse(callback, 8) is null, "another ticket's callback");
        BitConverter.GetBytes(2).CopyTo(callback, 4);
        try
        {
            SteamClient.ReadTicketResponse(callback, 7);
            Check(false, "Steam's error is reported");
        }
        catch (AuthException ex) { Check(ex.Message.Contains("EResult 2"), "Steam's error is reported"); }

        string? sdk = Environment.GetEnvironmentVariable("ME_TEST_STEAM_SDK");
        var clientSettings = new JsonObject { ["appId"] = 480, ["sdkPath"] = sdk ?? Path.Combine(Path.GetTempPath(), "no-steamworks-here") };
        var store = new SecureStore(Path.Combine(Path.GetTempPath(), "me-steam-test"));
        if (sdk is null)
        {
            Check(await provider.AcquireAsync(Acquire(provider, clientSettings, store, false), default) is null, "no SDK: nothing silently");
            try
            {
                await provider.AcquireAsync(Acquire(provider, clientSettings, store, true), default);
                Check(false, "no SDK: a clear error when the player picks Steam");
            }
            catch (AuthException ex)
            {
                Check(ex.Code == "steam_unavailable" && ex.Message.Contains("sdkPath") && ex.Message.Contains(SteamClient.LibraryName), "no SDK: a clear error");
            }
            Check(await provider.AcquireAsync(Acquire(provider, clientSettings, store, false, new() { ["ticket"] = Ticket }), default) is { } passed
                  && Encoding.UTF8.GetString(passed.Bytes) == Ticket, "a ticket of the game's own Steam API is passed through");
            Console.WriteLine("    (a real Steam ticket skipped: set ME_TEST_STEAM_SDK to a Steamworks SDK folder and run Steam)");
            return;
        }
        var real = await provider.AcquireAsync(Acquire(provider, clientSettings, store, true), default);
        Check(real is { Bytes.Length: > 0 }, "a real ticket for app 480 from the Steam client");
        Console.WriteLine($"    Steam: {real!.DisplayName}, ticket of {real.Bytes.Length / 2} bytes");
        if (Environment.GetEnvironmentVariable("STEAM_WEB_API_KEY") is { Length: > 0 } key)
        {
            var verdict = VerifyWith(provider, Encoding.UTF8.GetString(real.Bytes),
                                     new JsonObject { ["appId"] = 480, ["webApiKey"] = key, ["apiHost"] = "https://api.steampowered.com" });
            Check(verdict.Accepted, $"the Steam Web API takes it: {verdict.Reason}");
            Console.WriteLine($"    Steam Web API: {verdict.Account}");
        }
    }
}
