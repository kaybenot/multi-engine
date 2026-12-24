using System.Collections.Concurrent;
using System.Text;
using System.Text.Json.Nodes;
using MultiEngine;
using MultiEngine.Authentication;
using MultiEngine.Authentication.Providers;

namespace MultiEngine.Tests;

// Package me.auth without the C++ engine: settings, session tickets, the server's pipeline (with the
// verdicts going to a list instead of the netcode), the client's sign-in, secure storage, bans.
internal static partial class Program
{
    // A provider whose verification waits until the test lets it go (the server must not wait for it).
    public sealed class SlowProvider : IAuthProvider
    {
        public static TaskCompletionSource Gate = new(TaskCreationOptions.RunContinuationsAsynchronously);
        public string Id => "slow";
        public async Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
        {
            await Gate.Task.WaitAsync(cancel);
            return Verdict.Accept("slow:" + context.CredentialText, "Slow " + context.CredentialText);
        }
        public Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel) =>
            Task.FromResult<Credential?>(context.Parameter("who") is { } who ? Credential.FromText(who) : null);
    }

    // The game's rule: account dev:13 may not join.
    public sealed class NoThirteen : IPlayerAdmission
    {
        public Task<Admission> AdmitAsync(Account account, AdmissionContext context, CancellationToken cancel) =>
            Task.FromResult(account.AccountId == "dev:13" ? Admission.Deny("unlucky number") : Admission.Allow);
    }

    private sealed class MemoryBans : IBanStore
    {
        public List<Ban> Saved = new();
        public IReadOnlyList<Ban> Load() => Saved;
        public void Save(IReadOnlyList<Ban> bans) => Saved = bans.ToList();
    }

    // The first saves take the longest: written side by side, the oldest list would come last.
    private sealed class SlowBans : IBanStore
    {
        public int Saves;
        public IReadOnlyList<Ban> Saved = [];
        public IReadOnlyList<Ban> Load() => [];
        public void Save(IReadOnlyList<Ban> bans)
        {
            Thread.Sleep(Math.Max(0, 20 - bans.Count) * 3);
            Saved = bans;
            Interlocked.Increment(ref Saves);
        }
    }

    private sealed class Verdicts
    {
        public readonly ConcurrentDictionary<uint, Decision> Got = new();
        public readonly ConcurrentQueue<(uint Client, string Code)> Kicked = new();
        public Decision Wait(uint client)
        {
            var until = DateTime.UtcNow.AddSeconds(5);
            while (DateTime.UtcNow < until)
            {
                if (Got.TryGetValue(client, out var d)) return d;
                Thread.Sleep(2);
            }
            throw new Exception($"no verdict for client {client}");
        }
    }

    private static AuthConfig Config(string json, bool build = false, Dictionary<string, string>? args = null) =>
        AuthConfig.Read(JsonNode.Parse(json) as JsonObject, build, "My Game!", name => args?.GetValueOrDefault(name));

    private static (ServerAuth Server, Verdicts Verdicts) Server(AuthConfig config, BanList? bans = null)
    {
        AuthRegistry.Scan(typeof(AuthPackage).Assembly.GetTypes().Concat([typeof(SlowProvider), typeof(NoThirteen)]));
        var verdicts = new Verdicts();
        var server = new ServerAuth(config, (c, d) => verdicts.Got[c] = d, (c, code, _) => verdicts.Kicked.Enqueue((c, code)),
                                    bans ?? new BanList(new MemoryBans()));
        return (server, verdicts);
    }

    private static byte[] Dev(int account) => Encoding.UTF8.GetBytes($"{{\"account\":{account}}}");

    private static void AuthSettings()
    {
        var play = Config("{}");
        Check(play.ServerProviders.SequenceEqual(["dev"]), "play mode signs in with dev without any settings");
        Check(play.ClientProviders.SequenceEqual(["session", "dev"]), "clients try a session ticket first");
        Check(play.Game.Id == "my-game" && !play.Game.IsBuild, "the game id comes from the product name");

        var build = Config("""{"gameId":"rpg","build":{"providers":["steam","dev"]},"client":{"providers":["steam"]}}""", build: true);
        Check(build.ServerProviders.SequenceEqual(["steam", "dev"]) && !build.AllowDev && !build.AllowGuest, "build profile");
        Check(build.ClientProviders.SequenceEqual(["session", "steam"]), "session goes first on the client");
        Check(build.Game.Id == "rpg", "game id");

        var overridden = Config("""{"build":{"providers":["steam"]}}""", build: true, new() { ["authProviders"] = "ticket, oidc", ["allowDev"] = "true" });
        Check(overridden.ServerProviders.SequenceEqual(["ticket", "oidc"]) && overridden.AllowDev, "--auth-providers and --allow-dev override the build profile");

        Environment.SetEnvironmentVariable("ME_TEST_AUTH_SECRET", "s3cret");
        var settings = new ProviderSettings(JsonNode.Parse("""{"key":"${ME_TEST_AUTH_SECRET}","missing":"${ME_TEST_AUTH_NOPE}","list":"a, b","n":5,"on":true}""") as JsonObject);
        Check(settings.Text("key") == "s3cret" && settings.Text("missing") is null, "${NAME} is replaced; an unset one is missing");
        Check(settings.List("list").SequenceEqual(["a", "b"]) && settings.Number("n") == 5 && settings.Bool("on") == true, "lists, numbers, bools");
        Check(ProviderSettings.MissingVariables("${ME_TEST_AUTH_SECRET} ${ME_TEST_AUTH_NOPE}").SequenceEqual(["ME_TEST_AUTH_NOPE"]), "missing variables are listed");
        try
        {
            settings.Require("missing");
            Check(false, "Require throws");
        }
        catch (AuthException ex) { Check(ex.Code == RejectCodes.AuthNotConfigured && ex.Message.Contains("missing"), "Require names the setting"); }
    }

    private static void AuthSessionTickets()
    {
        try
        {
            AuthClock.Override = DateTimeOffset.Parse("2026-01-01T12:00:00Z");
            var tickets = new SessionTickets("key-1", "my-game", TimeSpan.FromMinutes(10));
            var replay = new ReplayCache();
            var account = new Account("steam:1", "Ala", "steam", new Dictionary<string, string> { ["steam.vacBanned"] = "false" });
            byte[] ticket = tickets.Issue(account);
            Check(SessionTickets.ExpiryOf(ticket) == AuthClock.Override.Value.AddMinutes(10), "the client can read when it expires");
            var ok = tickets.Verify(ticket, replay);
            Check(ok.Accepted && ok.Account!.AccountId == "steam:1" && ok.Account.DisplayName == "Ala" && ok.Account.Claim("steam.vacBanned") == "false", "a ticket gives the account back");
            Check(tickets.Verify(ticket, replay).Code == RejectCodes.AuthExpired, "a ticket works once");
            // the same ticket sent by several connections at the same moment
            for (int round = 0; round < 50; round++)
            {
                int accepted = 0;
                string id = $"ticket:{round}";
                Parallel.For(0, 8, _ => { if (replay.TryUse(id, AuthClock.Now.AddMinutes(1))) Interlocked.Increment(ref accepted); });
                if (accepted != 1) Check(false, $"{accepted} connections got in with one ticket");
            }

            var other = new SessionTickets("key-1", "my-game", TimeSpan.FromMinutes(10));
            Check(other.Verify(tickets.Issue(account), replay).Accepted, "another server with the same key takes it");
            Check(new SessionTickets("key-2", "my-game", TimeSpan.FromMinutes(10)).Verify(tickets.Issue(account), replay).Code == RejectCodes.AuthExpired,
                  "another key: refused");
            Check(new SessionTickets("key-1", "other-game", TimeSpan.FromMinutes(10)).Verify(tickets.Issue(account), replay).Code == RejectCodes.AuthFailed,
                  "another game: refused");

            byte[] tampered = tickets.Issue(account);
            string text = Encoding.ASCII.GetString(tampered);
            string[] parts = text.Split('.');
            string payload = Encoding.UTF8.GetString(Base64Url.TryDecode(parts[1])!).Replace("steam:1", "steam:2");
            tampered = Encoding.ASCII.GetBytes(parts[0] + "." + Base64Url.Encode(Encoding.UTF8.GetBytes(payload)) + "." + parts[2]);
            Check(!tickets.Verify(tampered, replay).Accepted, "a changed ticket is refused");
            Check(!tickets.Verify(Encoding.ASCII.GetBytes("garbage"), replay).Accepted, "garbage is refused");

            byte[] later = tickets.Issue(account);
            AuthClock.Override = AuthClock.Override.Value.AddMinutes(11);
            Check(tickets.Verify(later, replay).Code == RejectCodes.AuthExpired, "an expired ticket is refused");
        }
        finally { AuthClock.Override = null; }
    }

    private static void AuthServerPipeline()
    {
        var (server, verdicts) = Server(Config("""{"editor":{"providers":["dev","slow"]},"admission":{"duplicateLogin":"kick-old"}}"""));
        Check(server.Accepted.SequenceEqual(["dev", "slow", "session"]), "accepted providers (+ session)");

        server.Begin(1, "dev", Dev(1));
        var d1 = verdicts.Wait(1);
        Check(d1.Accepted && d1.Account!.AccountId == "dev:1" && d1.Account.DisplayName == "Player 1" && d1.SessionTicket is { Length: > 0 }, "a dev account");
        Check(server.Players[1].AccountId == "dev:1", "the server knows who plays");
        var json = JsonNode.Parse(d1.ToJson())!;
        Check((bool?)json["accepted"] == true && (string?)json["account"]?["accountId"] == "dev:1" && (string?)json["sessionTicket"] is { Length: > 0 },
              "the verdict as JSON for the netcode");

        server.Begin(2, "steam", Encoding.UTF8.GetBytes("x"));
        var d2 = verdicts.Wait(2);
        Check(!d2.Accepted && d2.Code == RejectCodes.ProviderNotAccepted, "a provider this server does not take");
        Check(d2.Details?["accepted"] is JsonArray a && a.Select(n => (string?)n).SequenceEqual(["dev", "slow"]), "...and which it takes");

        server.Begin(3, "", []);
        Check(verdicts.Wait(3).Code == RejectCodes.ProviderNotAccepted, "no provider at all");

        server.Begin(4, "dev", Encoding.UTF8.GetBytes("{nope"));
        Check(verdicts.Wait(4).Code == RejectCodes.AuthFailed, "a malformed credential");

        server.Begin(5, "dev", Dev(13));
        var d5 = verdicts.Wait(5);
        Check(!d5.Accepted && d5.Code == RejectCodes.Rejected && d5.Reason == "unlucky number", "the game's admission rule");

        // Verification never blocks: Begin returns at once, the verdict comes when the provider answers.
        SlowProvider.Gate = new(TaskCreationOptions.RunContinuationsAsynchronously);
        var watch = System.Diagnostics.Stopwatch.StartNew();
        server.Begin(6, "slow", Encoding.UTF8.GetBytes("ola"));
        server.Begin(7, "slow", Encoding.UTF8.GetBytes("ewa"));
        Check(watch.ElapsedMilliseconds < 200 && server.Verifying == 2, "Begin returns at once");
        Thread.Sleep(50);
        Check(!verdicts.Got.ContainsKey(6), "no verdict while the provider waits");
        server.Cancel(7);  // left meanwhile
        SlowProvider.Gate.SetResult();
        Check(verdicts.Wait(6).Account!.AccountId == "slow:ola", "the verdict after the provider answered");
        Thread.Sleep(50);
        Check(!verdicts.Got.ContainsKey(7), "a cancelled verification sends nothing");

        // The same account again: the old connection is kicked (duplicate_login).
        server.Begin(8, "dev", Dev(1));
        Check(verdicts.Wait(8).Accepted, "signing in again");
        Check(verdicts.Kicked.Contains((1u, RejectCodes.DuplicateLogin)) && !server.Players.ContainsKey(1), "the old connection is kicked");

        // Reconnecting with the session ticket.
        server.Ended(8);
        server.Begin(9, "session", d1.SessionTicket!);
        var d9 = verdicts.Wait(9);
        Check(d9.Accepted && d9.Account!.AccountId == "dev:1", "a session ticket signs the player in again");
        server.Begin(10, "session", d1.SessionTicket!);
        Check(verdicts.Wait(10).Code == RejectCodes.AuthExpired, "...once");

        // Bans: refused in the handshake, kicked when playing.
        server.Bans.Add("dev:2", "cheating", TimeSpan.FromDays(1), "test");
        server.Begin(11, "dev", Dev(2));
        var d11 = verdicts.Wait(11);
        Check(d11.Code == RejectCodes.Banned && d11.Reason.StartsWith("cheating (until"), "a banned account is refused");
        server.Begin(12, "dev", Dev(3));
        verdicts.Wait(12);
        var ban = server.Admin(JsonNode.Parse("""{"command":"ban","player":"12","reason":"spam"}""") as JsonObject ?? new JsonObject());
        Check((bool?)ban["ok"] == true && verdicts.Kicked.Contains((12u, RejectCodes.Banned)), "banning a player kicks them");
        var sessions = server.Admin(new JsonObject { ["command"] = "sessions" });
        Check(sessions["sessions"] is JsonArray s && s.Any(n => (string?)n?["accountId"] == "dev:1") && !s.Any(n => (string?)n?["accountId"] == "dev:3"),
              "the admin channel lists who plays");
        Check(server.Admin(new JsonObject { ["command"] = "bans" })["bans"] is JsonArray { Count: 2 }, "and the bans");
        Check((bool?)server.Admin(new JsonObject { ["command"] = "unban", ["account"] = "dev:2" })["ok"] == true && server.Bans.Find("dev:2") is null, "unban");
        Check((bool?)server.Admin(new JsonObject { ["command"] = "nonsense" })["handled"] == false, "unknown commands go to the netcode");
        Check(ServerAuth.ParseDuration("30m") == TimeSpan.FromMinutes(30) && ServerAuth.ParseDuration("7d") == TimeSpan.FromDays(7)
              && ServerAuth.ParseDuration("2") == TimeSpan.FromMinutes(2) && ServerAuth.ParseDuration("x") is null, "durations");

        // After Stop nothing more is sent.
        SlowProvider.Gate = new(TaskCreationOptions.RunContinuationsAsynchronously);
        server.Begin(13, "slow", Encoding.UTF8.GetBytes("late"));
        server.Stop();
        SlowProvider.Gate.SetResult();
        Thread.Sleep(50);
        Check(!verdicts.Got.ContainsKey(13), "a stopped server gets no verdicts");
    }

    private static void AuthBuildsRefuseDev()
    {
        var (refusing, v1) = Server(Config("""{"build":{"providers":["dev"]}}""", build: true));
        Check(refusing.Accepted.Count == 0, "a build does not take dev accounts");
        refusing.Begin(1, "dev", Dev(1));
        Check(v1.Wait(1).Code == RejectCodes.AuthNotConfigured, "...so nobody can join");

        var (allowing, v2) = Server(Config("""{"build":{"providers":["dev"]}}""", build: true, new() { ["allowDev"] = "true" }));
        allowing.Begin(1, "dev", Dev(1));
        Check(v2.Wait(1).Accepted, "--allow-dev lets dev accounts in");

        var (whitelisted, v3) = Server(Config("""{"editor":{"providers":["dev"]},"admission":{"whitelist":["dev:2"],"maxAccounts":1}}"""));
        whitelisted.Begin(1, "dev", Dev(1));
        Check(v3.Wait(1).Code == RejectCodes.NotWhitelisted, "whitelist");
        whitelisted.Begin(2, "dev", Dev(2));
        Check(v3.Wait(2).Accepted, "a listed account");

        var (rejectNew, v4) = Server(Config("""{"editor":{"providers":["dev"]},"admission":{"duplicateLogin":"reject-new"}}"""));
        rejectNew.Begin(1, "dev", Dev(1));
        v4.Wait(1);
        rejectNew.Begin(2, "dev", Dev(1));
        Check(v4.Wait(2).Code == RejectCodes.DuplicateLogin && v4.Kicked.IsEmpty, "reject-new keeps the old connection");

        // Many sign-ins of one account verified at the same moment: one of them plays.
        foreach (string policy in new[] { "reject-new", "kick-old" })
        {
            var (server, verdicts) = Server(Config("{\"editor\":{\"providers\":[\"slow\"]},\"admission\":{\"duplicateLogin\":\"" + policy + "\"}}"));
            SlowProvider.Gate = new(TaskCreationOptions.RunContinuationsAsynchronously);
            for (uint c = 1; c <= 16; c++) server.Begin(c, "slow", Encoding.UTF8.GetBytes("twin"));
            SlowProvider.Gate.SetResult();
            int accepted = 0;
            for (uint c = 1; c <= 16; c++) accepted += verdicts.Wait(c).Accepted ? 1 : 0;
            Check(server.Players.Count == 1, $"{policy}: an account plays once, however many sign in at once ({server.Players.Count})");
            Check(accepted - verdicts.Kicked.Count == 1, $"{policy}: the others are refused or kicked");
        }

        // Bans one right after another: the file has them all in the end.
        var store = new SlowBans();
        var bans = new BanList(store);
        for (int i = 0; i < 20; i++) bans.Add($"dev:{i}", "spam");
        var until = DateTime.UtcNow.AddSeconds(5);
        while (Volatile.Read(ref store.Saves) < 20 && DateTime.UtcNow < until) Thread.Sleep(5);
        Check(store.Saved.Count == 20, $"every ban is saved ({store.Saved.Count} of 20)");
    }

    private static async Task AuthClientSignIn(string root)
    {
        AuthRegistry.Scan(typeof(AuthPackage).Assembly.GetTypes().Concat([typeof(SlowProvider)]));
        var config = Config("""{"editor":{"providers":["dev"]}}""");
        var client = new ClientAuth(0, () => config, new SecureStore(Path.Combine(root, "client-auth")));
        client.HostStarted();
        var first = client.Poll();
        Check((string?)first["state"] == "ready" && (string?)first["provider"] == "dev", "play mode: a dev credential at once");
        Check(client.State == AuthState.SigningIn && client.PendingName == "Player 1", "signing in");

        var (server, verdicts) = Server(config);
        server.Begin(1, "dev", Convert.FromBase64String((string)first["credential"]!));
        var decision = verdicts.Wait(1);
        client.Welcomed(decision.Account!, decision.SessionTicket!);
        Check(client.State == AuthState.SignedIn && client.Account!.AccountId == "dev:1", "welcomed");

        // A connection that ends before the server answers (no server at the address): the player is told.
        var nobody = new ClientAuth(2, () => config, new SecureStore(Path.Combine(root, "client-auth-2")));
        nobody.HostStarted();
        Check((string?)nobody.Poll()["state"] == "ready", "a credential for a server that is not there");
        nobody.HostStopped();
        Check(nobody.State == AuthState.Failed && nobody.LastError!.Code == RejectCodes.ServerUnreachable, "no answer: server_unreachable");
        nobody.HostStarted();
        Check((string?)nobody.Poll()["state"] == "needsUser", "...and the login screen, no endless signing in");

        // Reconnecting: the session ticket first.
        client.HostStopped();
        client.HostStarted();
        var again = client.Poll();
        Check((string?)again["provider"] == "session", "reconnecting uses the session ticket");
        server.Begin(2, "session", Convert.FromBase64String((string)again["credential"]!));
        Check(verdicts.Wait(2).Accepted, "...and the server takes it");

        // A refusal the player must act on: the login screen, no silent retry.
        client.Rejected(RejectCodes.Banned, "cheating", "");
        client.HostStarted();
        Check((string?)client.Poll()["state"] == "needsUser" && client.LastError!.Code == RejectCodes.Banned, "banned: the login screen shows why");
        Check(client.LastError!.Text.Contains("cheating"), "the error's text has the detail");

        // The login screen signs in with a provider that needs parameters.
        var login = client.LoginAsync("slow", new Dictionary<string, string> { ["who"] = "ola" }, CancellationToken.None);
        await Task.Delay(20);
        var ready = client.Poll();
        Check((string?)ready["state"] == "ready" && (string?)ready["provider"] == "slow", "LoginAsync gives the credential to the next poll");
        client.Welcomed(new Account("slow:ola", "Ola", "slow"), []);
        var result = await login;
        Check(result.Succeeded && result.Account!.AccountId == "slow:ola", "LoginAsync ends when the server took the client");
        var twice = await client.LoginAsync("slow", new Dictionary<string, string> { ["who"] = "x" }, CancellationToken.None);
        Check(!twice.Succeeded && twice.Error!.Code == "already_signed_in", "no second login while connected");

        // A provider that has nothing without the player: needsUser.
        var lonely = new ClientAuth(1, () => Config("""{"editor":{"providers":["slow"]}}"""), new SecureStore(Path.Combine(root, "client-auth-1")));
        lonely.HostStarted();
        Check((string?)lonely.Poll()["state"] == "needsUser", "nothing to sign in with silently: the login screen");
        var failed = await lonely.LoginAsync("nope", new Dictionary<string, string>(), CancellationToken.None);
        Check(!failed.Succeeded && failed.Error!.Code == RejectCodes.AuthNotConfigured, "an unknown provider");
        await client.LogoutAsync();
        Check(client.State == AuthState.SignedOut && (string?)client.Poll()["state"] == "needsUser", "signed out: the login screen");
    }

    private static void AuthStorageAndGuests(string root)
    {
        var store = new SecureStore(Path.Combine(root, "secure")).For("ticket");
        store.SaveText("refresh", "very-secret-refresh-token");
        Check(store.LoadText("refresh") == "very-secret-refresh-token", "stored and read back");
        string file = Directory.GetFiles(Path.Combine(root, "secure"), "ticket.refresh.bin").Single();
        Check(!Encoding.UTF8.GetString(File.ReadAllBytes(file)).Contains("very-secret"), "the file is encrypted");
        store.Delete("refresh");
        Check(store.LoadText("refresh") is null, "deleted");
        try
        {
            store.Save("../x", []);
            Check(false, "keys cannot leave the folder");
        }
        catch (ArgumentException) { }

        var guest = new GuestProvider();
        var guestStore = new SecureStore(Path.Combine(root, "guest"));
        var game = new AuthGame("g", "G", false);
        var none = guest.AcquireAsync(new AcquireContext("guest", new ProviderSettings(null), game, 0, false, new Dictionary<string, string>(), guestStore), default).Result;
        Check(none is null, "a guest needs a nickname first");
        var named = guest.AcquireAsync(new AcquireContext("guest", new ProviderSettings(null), game, 0, true, new Dictionary<string, string> { ["name"] = " Zuza " }, guestStore), default).Result!;
        var verify = guest.VerifyAsync(new VerifyContext("guest", named.Bytes, new ProviderSettings(null), game, new Player(1), new ReplayCache()), default).Result;
        Check(verify.Accepted && verify.Account!.AccountId.StartsWith("guest:") && verify.Account.DisplayName == "Zuza", "a guest account");
        var again = guest.AcquireAsync(new AcquireContext("guest", new ProviderSettings(null), game, 0, false, new Dictionary<string, string>(), guestStore), default).Result!;
        var verify2 = guest.VerifyAsync(new VerifyContext("guest", again.Bytes, new ProviderSettings(null), game, new Player(2), new ReplayCache()), default).Result;
        Check(verify2.Account!.AccountId == verify.Account!.AccountId, "the same guest account next time on this device");

        var bans = new FileBanStore(Path.Combine(root, "bans.json"));
        var list = new BanList(bans);
        list.Add("steam:9", "toxic", null, "admin");
        Thread.Sleep(100);  // saved in the background
        Check(new BanList(bans).Find("steam:9") is { Reason: "toxic", Until: null }, "bans survive a restart");

        var account = Account.FromJson("""{"accountId":"oidc:https://x|1","displayName":"A","provider":"oidc","claims":{"email":"a@b.c","roles":["x"]}}""");
        Check(account is { LocalId: "https://x|1" } && account.Claim("email") == "a@b.c" && account.Claim("roles") == "[\"x\"]", "accounts from the netcode's JSON");
        Check(Account.FromJson("""{"accountId":"","displayName":"A"}""") is null && Account.FromJson("nope") is null, "no id: no account");
    }
}
