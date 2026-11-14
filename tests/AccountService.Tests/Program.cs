// End-to-end: the account service template running on a free port (SQLite, mails into files) and the
// engine's ticket provider talking to it, as a game client and a game server would.
using System.Diagnostics;
using System.Net.Http.Json;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using AccountService;
using Microsoft.AspNetCore.Hosting.Server;
using Microsoft.AspNetCore.Hosting.Server.Features;
using Microsoft.Extensions.Configuration;
using Microsoft.Extensions.DependencyInjection;
using MultiEngine;
using MultiEngine.Authentication;

int passed = 0, failed = 0;
void Check(bool condition, string what)
{
    if (condition) passed++;
    else
    {
        failed++;
        Console.WriteLine($"  FAILED {what}");
    }
}

string root = Path.Combine(Path.GetTempPath(), "me-accounts-" + Guid.NewGuid().ToString("N")[..8]);
Directory.CreateDirectory(root);
string outbox = Path.Combine(root, "mail");
var app = AccountServiceApp.Build(["--environment", "Development", "--urls", "http://127.0.0.1:0"], builder =>
    builder.Configuration.AddInMemoryCollection(new Dictionary<string, string?>
    {
        ["Accounts:PublicUrl"] = "http://127.0.0.1",  // replaced below once the port is known: links and the issuer
        ["Accounts:GameIds:0"] = "my-game",
        ["Accounts:Database:Provider"] = "sqlite",
        ["Accounts:Database:Connection"] = $"Data Source={Path.Combine(root, "accounts.db")}",
        ["Accounts:SigningKey"] = "",
        ["Accounts:SigningKeyFile"] = Path.Combine(root, "keys", "signing.pem"),
        ["Accounts:Mail:Sender"] = "file",
        ["Accounts:Mail:Folder"] = outbox,
        ["Accounts:Mail:GameName"] = "Test Game",
        ["Accounts:ServeExamplePages"] = "false",
        ["Accounts:RequestsPerMinutePerAddress"] = "1000",
        ["Logging:LogLevel:Default"] = "Warning",
    }));
await app.StartAsync();
string url = app.Services.GetRequiredService<IServer>().Features.Get<IServerAddressesFeature>()!.Addresses.First();
var watch = Stopwatch.StartNew();
Console.WriteLine($"account service on {url}");

using var http = new HttpClient { BaseAddress = new Uri(url) };
async Task<(int Status, JsonObject Body)> Post(string path, JsonObject body, string? bearer = null, HttpMethod? method = null)
{
    using var request = new HttpRequestMessage(method ?? HttpMethod.Post, path) { Content = new StringContent(body.ToJsonString(), Encoding.UTF8, "application/json") };
    if (bearer is not null) request.Headers.Authorization = new("Bearer", bearer);
    using var response = await http.SendAsync(request);
    var json = await response.Content.ReadFromJsonAsync<JsonObject>() ?? new JsonObject();
    return ((int)response.StatusCode, json);
}
string[] Mails() => Directory.Exists(outbox) ? Directory.GetFiles(outbox).OrderBy(f => f).Select(File.ReadAllText).ToArray() : [];
string LastToken(string to) => Regex.Match(Mails().Last(m => m.StartsWith($"To: {to}")), @"token=([A-Za-z0-9_\-%]+)").Groups[1].Value is var t ? Uri.UnescapeDataString(t) : "";

// The game's side: the ticket provider, checking tickets with the service's JWKS.
var provider = new TicketProvider();
var game = new AuthGame("my-game", "Test Game", true);
var replay = new ReplayCache();
var store = new SecureStore(Path.Combine(root, "client")).For("ticket");
var clientSettings = new ProviderSettings(new JsonObject { ["serviceUrl"] = url });
var serverSettings = new ProviderSettings(new JsonObject { ["jwksUrl"] = url + "/.well-known/jwks.json" });
async Task<Credential?> SignIn(Dictionary<string, string>? parameters = null) =>
    await provider.AcquireAsync(new AcquireContext("ticket", clientSettings, game, 0, parameters is not null, parameters ?? new(), store), default);
async Task<Verdict> Verify(Credential credential) =>
    await provider.VerifyAsync(new VerifyContext("ticket", credential.Bytes, serverSettings, game, new Player(1), replay), default);

try
{
    // Registration: weak passwords are refused; the answer never says whether the email had an account.
    var weak = await Post("/api/register", new JsonObject { ["email"] = "ala@example.com", ["password"] = "short" });
    Check(weak.Status == 400 && (string?)weak.Body["error"] == "weak_password", "a weak password");
    var reg = await Post("/api/register", new JsonObject { ["email"] = "Ala@Example.com", ["password"] = "correct horse battery", ["name"] = "Ala", ["lang"] = "pl" });
    Check(reg.Status == 202, "registered");
    Check(Mails().Length == 1 && Mails()[0].Contains("Subject: Potwierdź adres e-mail w Test Game") && Mails()[0].Contains("/confirm.html?token="),
          "a confirmation mail in Polish with a link");
    string confirm = LastToken("ala@example.com");
    var again = await Post("/api/register", new JsonObject { ["email"] = "ala@example.com", ["password"] = "something else entirely" });
    Check(again.Status == 202 && again.Body.ToJsonString() == reg.Body.ToJsonString(), "registering a taken email answers the same");
    Check(Mails().Length == 2 && Mails()[1].Contains("already"), "...and tells the owner");

    // Signing in before confirming: allowed (RequireConfirmedEmail false), the ticket says so.
    var early = await SignIn(new() { ["email"] = "ala@example.com", ["password"] = "correct horse battery" });
    var earlyVerdict = await Verify(early!);
    Check(earlyVerdict.Accepted && earlyVerdict.Account!.AccountId.StartsWith("me:") && earlyVerdict.Account.Claim("email_verified") == "false",
          "an unconfirmed account plays; email_verified=false");
    string accountId = earlyVerdict.Account!.AccountId;
    Check(earlyVerdict.Account.DisplayName == "Ala" && earlyVerdict.Account.Claim("email") == "ala@example.com", "name and email in the ticket");
    Check(!(await Verify(early!)).Accepted, "a ticket works once");

    // Confirming: the link works once.
    Check((await Post("/api/confirm", new JsonObject { ["token"] = confirm })).Status == 200, "confirmed");
    Check((await Post("/api/confirm", new JsonObject { ["token"] = confirm })).Body["error"]?.ToString() == "invalid_link", "the link works once");

    // The game client: sign in, then silently next time (refresh tokens rotate).
    store.Delete("refresh");
    var login = await SignIn(new() { ["email"] = "ala@example.com", ["password"] = "correct horse battery" });
    var verdict = await Verify(login!);
    Check(verdict.Account?.AccountId == accountId && verdict.Account.Claim("email_verified") == "true", "signed in, confirmed");
    string first = store.LoadText("refresh")!;
    var silent = await SignIn();
    Check(silent is not null && (await Verify(silent)).Accepted, "the next start signs in silently");
    string second = store.LoadText("refresh")!;
    Check(first != second, "the refresh token rotated");

    // A stolen refresh token used again: every session of the account ends.
    var reuse = await Post("/api/refresh", new JsonObject { ["refreshToken"] = first, ["gameId"] = "my-game" });
    Check(reuse.Status == 401, "an old refresh token is refused");
    Check((await Post("/api/refresh", new JsonObject { ["refreshToken"] = second, ["gameId"] = "my-game" })).Status == 401,
          "...and its reuse signed the account out everywhere");
    Check(await SignIn() is null && store.LoadText("refresh") is null, "the client is back at the login screen");

    // Wrong passwords: the same answer for unknown emails; then locked (for unknown emails too).
    var wrong = await Post("/api/login", new JsonObject { ["email"] = "ala@example.com", ["password"] = "nope nope nope" });
    var unknown = await Post("/api/login", new JsonObject { ["email"] = "nobody@example.com", ["password"] = "nope nope nope" });
    Check(wrong.Status == 401 && unknown.Status == 401 && wrong.Body.ToJsonString() == unknown.Body.ToJsonString(), "no telling which emails exist");
    for (int i = 0; i < 4; i++)
    {
        await Post("/api/login", new JsonObject { ["email"] = "ala@example.com", ["password"] = "nope nope nope" });
        await Post("/api/login", new JsonObject { ["email"] = "nobody@example.com", ["password"] = "nope nope nope" });
    }
    var locked = await Post("/api/login", new JsonObject { ["email"] = "ala@example.com", ["password"] = "correct horse battery" });
    var lockedUnknown = await Post("/api/login", new JsonObject { ["email"] = "nobody@example.com", ["password"] = "x" });
    Check(locked.Status == 429 && lockedUnknown.Status == 429 && (string?)locked.Body["error"] == "account_locked", "locked after 5 failures, known or not");
    app.Services.GetRequiredService<Lockout>().Succeeded("ala@example.com");

    // A forgotten password: the reset link sets a new one and signs out everywhere.
    var signedIn = await Post("/api/login", new JsonObject { ["email"] = "ala@example.com", ["password"] = "correct horse battery", ["gameId"] = "my-game" });
    Check((await Post("/api/password/forgot", new JsonObject { ["email"] = "ala@example.com", ["lang"] = "en" })).Status == 202, "a reset link was asked for");
    Check((await Post("/api/password/forgot", new JsonObject { ["email"] = "nobody@example.com" })).Status == 202, "...the same answer for an unknown email");
    string reset = LastToken("ala@example.com");
    Check((await Post("/api/password/reset", new JsonObject { ["token"] = reset, ["password"] = "a brand new password" })).Status == 200, "a new password");
    Check((await Post("/api/refresh", new JsonObject { ["refreshToken"] = (string?)signedIn.Body["refreshToken"] })).Status == 401, "the reset signed out everywhere");
    Check((await Post("/api/login", new JsonObject { ["email"] = "ala@example.com", ["password"] = "correct horse battery" })).Status == 401, "the old password no longer works");

    // The website: the access token, renaming, changing the email (confirmed at the new address).
    var web = await Post("/api/login", new JsonObject { ["email"] = "ala@example.com", ["password"] = "a brand new password" });
    string access = (string?)web.Body["accessToken"] ?? "";
    Check(web.Status == 200 && web.Body["ticket"] is null, "a website signs in without a game: no ticket");
    using (var me = new HttpRequestMessage(HttpMethod.Get, "/api/me"))
    {
        me.Headers.Authorization = new("Bearer", access);
        var answer = await (await http.SendAsync(me)).Content.ReadFromJsonAsync<JsonObject>();
        Check((string?)answer?["email"] == "ala@example.com", "/api/me with the access token");
    }
    Check((await Post("/api/me", new JsonObject { ["name"] = "Ala K." }, access, HttpMethod.Patch)).Status == 200, "renamed");
    Check((await Post("/api/email/change", new JsonObject { ["newEmail"] = "ala.k@example.com", ["password"] = "a brand new password" }, access)).Status == 202, "an email change");
    Check((await Post("/api/confirm", new JsonObject { ["token"] = LastToken("ala.k@example.com") })).Status == 200, "the new address confirmed");
    var renamed = await SignIn(new() { ["email"] = "ala.k@example.com", ["password"] = "a brand new password" });
    var renamedVerdict = await Verify(renamed!);
    Check(renamedVerdict.Account?.AccountId == accountId && renamedVerdict.Account.DisplayName == "Ala K.", "the same account under its new email and name");
    Check((await Post("/api/login", new JsonObject { ["email"] = "a@b.c", ["password"] = "a brand new password", ["gameId"] = "other" })).Body["error"]?.ToString() == "unknown_game",
          "tickets only for listed games");

    // Deleting the account (GDPR).
    Check((await Post("/api/me", new JsonObject { ["password"] = "wrong password!" }, access, HttpMethod.Delete)).Status == 401, "deleting needs the password");
    Check((await Post("/api/me", new JsonObject { ["password"] = "a brand new password" }, access, HttpMethod.Delete)).Status == 200, "deleted");
    Check((await Post("/api/login", new JsonObject { ["email"] = "ala.k@example.com", ["password"] = "a brand new password" })).Status == 401, "a deleted account cannot sign in");
}
catch (Exception ex)
{
    failed++;
    Console.WriteLine($"  FAILED with {ex}");
}
finally
{
    await app.StopAsync();
    try { Directory.Delete(root, true); }
    catch (IOException) { }
}
Console.WriteLine($"account service: {passed} checks, {failed} failed ({watch.ElapsedMilliseconds} ms)");
return failed == 0 ? 0 : 1;
