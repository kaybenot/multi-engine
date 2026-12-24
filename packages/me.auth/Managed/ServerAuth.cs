using System.Collections.Concurrent;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>The verdict the server sends to the netcode (ServerHost::completeAuth).</summary>
internal sealed record Decision(bool Accepted, Account? Account, byte[]? SessionTicket, string Code, string Reason, JsonObject? Details)
{
    public static Decision Accept(Account account, byte[]? ticket) => new(true, account, ticket, "", "", null);
    public static Decision Reject(string code, string reason, JsonObject? details = null) => new(false, null, null, code, reason, details);

    public string ToJson()
    {
        var o = new JsonObject { ["accepted"] = Accepted, ["code"] = Code, ["reason"] = Reason };
        if (Account is not null) o["account"] = JsonNode.Parse(Account.ToJson());
        if (SessionTicket is { Length: > 0 }) o["sessionTicket"] = Convert.ToBase64String(SessionTicket);
        if (Details is not null) o["details"] = Details.ToJsonString();
        return o.ToJsonString();
    }
}

/// <summary>
/// One server process's sign-in: verifies every Hello (provider → account mapping → bans → whitelist
/// and limits → the game's admission rules → duplicate sign-ins), gives session tickets, and keeps
/// who is playing as which account. Never blocks the server: everything runs on worker threads and
/// the verdict goes back through <see cref="Complete"/>.
/// </summary>
internal sealed class ServerAuth
{
    private readonly ConcurrentDictionary<uint, CancellationTokenSource> _pending = new();
    private readonly ConcurrentDictionary<uint, Account> _players = new();
    private readonly object _admit = new();  // who is verified and who plays change together
    private volatile bool _stopped;

    public ServerAuth(AuthConfig config, Action<uint, Decision> complete, Action<uint, string, string> reject, BanList bans)
    {
        Config = config;
        Complete = complete;
        RejectPlayer = reject;
        Bans = bans;
        Tickets = new SessionTickets(config.SessionKey, config.Game.Id, TimeSpan.FromSeconds(config.SessionLifetime));
        Accepted = AcceptedProviders(config, AuthRegistry.Current);
        bans.Banned += OnBanned;
    }

    public AuthConfig Config { get; }
    public SessionTickets Tickets { get; }
    public ReplayCache Replay { get; } = new();
    public BanList Bans { get; }
    /// <summary>The providers this server takes ("session" always, when there is any other).</summary>
    public IReadOnlyList<string> Accepted { get; }
    /// <summary>Sends a verdict to the netcode (native, or a test's).</summary>
    public Action<uint, Decision> Complete { get; }
    /// <summary>Disconnects a player who is in the game (code, reason).</summary>
    public Action<uint, string, string> RejectPlayer { get; }
    /// <summary>Who plays as which account.</summary>
    public IReadOnlyDictionary<uint, Account> Players => _players;
    public int Verifying => _pending.Count;

    /// <summary>Which configured providers the server takes: known ones, and in builds not the insecure ones unless allowed.</summary>
    internal static IReadOnlyList<string> AcceptedProviders(AuthConfig config, AuthRegistry.Snapshot registry)
    {
        var list = new List<string>();
        foreach (string id in config.ServerProviders)
        {
            if (id == "session") continue;
            if (!registry.Providers.TryGetValue(id, out var provider))
            {
                Log.Error($"auth: the provider \"{id}\" is not there: enable its package (me.auth.{id}?) in Window → Package Manager");
                continue;
            }
            if (config.IsBuild && provider.Insecure && !(id == "dev" ? config.AllowDev : id == "guest" ? config.AllowGuest : false))
            {
                Log.Error($"auth: the \"{id}\" provider lets anyone claim any account: game servers refuse it (allow it in the build profile, or --allow-{id})");
                continue;
            }
            if (config.IsBuild && provider.Insecure) Log.Warn($"auth: \"{id}\" accounts are allowed: anyone can claim any of them");
            list.Add(id);
        }
        if (list.Count > 0) list.Add("session");
        return list;
    }

    // ------------------------------------------------------------------ the handshake

    public void Begin(uint client, string provider, byte[] credential)
    {
        if (_stopped) return;
        var cancel = new CancellationTokenSource(TimeSpan.FromSeconds(Config.VerifyTimeout));
        if (_pending.TryRemove(client, out var old)) old.Cancel();
        _pending[client] = cancel;
        _ = Task.Run(async () =>
        {
            Decision decision;
            try { decision = await VerifyAsync(client, provider, credential, cancel.Token); }
            catch (OperationCanceledException) when (cancel.IsCancellationRequested)
            {
                decision = Decision.Reject(RejectCodes.AuthTimeout, "the sign-in took too long");
            }
            catch (AuthException ex) { decision = Decision.Reject(ex.Code, ex.Message); }
            catch (HttpRequestException ex) { decision = Decision.Reject(RejectCodes.AuthUnavailable, $"the {provider} service did not answer: {ex.Message}"); }
            catch (Exception ex)
            {
                Log.Error($"auth: verifying player {client} ({provider}) failed: {ex}");
                decision = Decision.Reject(RejectCodes.AuthUnavailable, "the server could not verify the sign-in");
            }
            var replaced = new List<uint>();
            lock (_admit)
            {
                // Gone meanwhile (left, timed out, the server stopped): nobody waits for the verdict.
                if (!_pending.TryRemove(new KeyValuePair<uint, CancellationTokenSource>(client, cancel)) || _stopped) return;
                // Asked again, now that nobody else can come in between: two sign-ins of one account may be verified at once.
                if (decision.Accepted && Refusal(client, decision.Account!, replaced) is { } refused) decision = refused;
                if (decision.Accepted)
                {
                    foreach (uint old in replaced) _players.TryRemove(old, out _);
                    _players[client] = decision.Account!;
                }
            }
            cancel.Dispose();
            if (decision.Accepted)
                foreach (uint old in replaced) RejectPlayer(old, RejectCodes.DuplicateLogin, "this account signed in somewhere else");
            else Log.Info($"auth: player {client} refused ({provider}): {decision.Reason} [{decision.Code}]");
            Complete(client, decision);
            if (decision.Accepted) AuthServer.RaiseAuthenticated(new Player(client), decision.Account!);
        });
    }

    internal async Task<Decision> VerifyAsync(uint client, string provider, byte[] credential, CancellationToken cancel)
    {
        if (Accepted.Count == 0)
            return Decision.Reject(RejectCodes.AuthNotConfigured, "this server has no sign-in set up (Project Settings → Auth)");
        if (!Accepted.Contains(provider))
            return Decision.Reject(RejectCodes.ProviderNotAccepted,
                                   provider.Length == 0 ? "this server needs a sign-in" : $"this server does not take {provider} accounts",
                                   new JsonObject { ["accepted"] = new JsonArray(Accepted.Where(p => p != "session").Select(p => (JsonNode?)p).ToArray()) });

        Verdict verdict;
        if (provider == "session")
        {
            verdict = Tickets.Verify(credential, Replay);
        }
        else
        {
            var source = AuthRegistry.Provider(provider)!;
            var context = new VerifyContext(provider, credential, Config.SettingsOf(provider), Config.Game, new Player(client), Replay);
            verdict = await source.VerifyAsync(context, cancel);
        }
        if (!verdict.Accepted) return Decision.Reject(verdict.Code.Length > 0 ? verdict.Code : RejectCodes.AuthFailed, verdict.Reason, verdict.Details);
        Account account = verdict.Account!;
        if (AuthRegistry.Current.Mapper is { } mapper && provider != "session") account = await mapper.MapAsync(account, cancel);

        if (Bans.Find(account.AccountId) is { } ban)
            return Decision.Reject(RejectCodes.Banned, BanText(ban), new JsonObject { ["until"] = ban.Until?.ToString("O") });
        if (Config.Whitelist.Count > 0 && !Config.Whitelist.Contains(account.AccountId))
            return Decision.Reject(RejectCodes.NotWhitelisted, "this server is only for invited players");
        if (Refusal(client, account, []) is { } refused) return refused;  // (before the game's rules, which may take long)

        var admissionContext = new AdmissionContext(new Player(client), provider, _players.Count, Config.Game);
        foreach (var rule in AuthRegistry.Current.Admissions)
        {
            Admission admission = await rule.AdmitAsync(account, admissionContext, cancel);
            if (!admission.Allowed)
                return Decision.Reject(admission.Code.Length > 0 ? admission.Code : RejectCodes.Rejected, admission.Reason);
        }

        return Decision.Accept(account, Tickets.Issue(account));
    }

    /// <summary>Why the account may not play now (the server is full, it plays already), or null. <paramref name="replaced"/>: whom it throws out.</summary>
    private Decision? Refusal(uint client, Account account, List<uint> replaced)
    {
        var others = _players.Where(p => p.Key != client && p.Value.AccountId == account.AccountId).Select(p => p.Key).ToList();
        if (Config.MaxAccounts > 0 && _players.Count - others.Count >= Config.MaxAccounts)
            return Decision.Reject(RejectCodes.ServerFull, "the server is full");
        if (others.Count > 0 && Config.DuplicateLogin == DuplicateLogin.RejectNew)
            return Decision.Reject(RejectCodes.DuplicateLogin, "this account is already playing");
        if (Config.DuplicateLogin == DuplicateLogin.KickOld) replaced.AddRange(others);
        return null;
    }

    internal static string BanText(Ban ban) =>
        (ban.Reason.Length > 0 ? ban.Reason : "banned") + (ban.Until is { } until ? $" (until {until:yyyy-MM-dd HH:mm} UTC)" : "");

    public void Cancel(uint client)
    {
        CancellationTokenSource? cancel;
        lock (_admit)
        {
            _pending.TryRemove(client, out cancel);
            _players.TryRemove(client, out _);  // left after the verdict, before the netcode read it
        }
        cancel?.Cancel();
    }

    public void Ended(uint client)
    {
        lock (_admit) _players.TryRemove(client, out _);
    }

    public void Stop()
    {
        _stopped = true;
        Bans.Banned -= OnBanned;
        foreach (var (_, cancel) in _pending) cancel.Cancel();
        _pending.Clear();
        _players.Clear();
    }

    private void OnBanned(Ban ban)
    {
        foreach (var (client, account) in _players)
            if (account.AccountId == ban.AccountId)
            {
                _players.TryRemove(client, out _);
                RejectPlayer(client, RejectCodes.Banned, BanText(ban));
            }
    }

    // ------------------------------------------------------------------ admin channel (sessions, ban, unban, bans)

    public JsonObject Admin(JsonObject command)
    {
        string name = (string?)command["command"] ?? "";
        switch (name)
        {
            case "sessions":
            {
                var list = new JsonArray();
                foreach (var (client, account) in _players.OrderBy(p => p.Key))
                    list.Add(new JsonObject
                    {
                        ["player"] = client,
                        ["accountId"] = account.AccountId,
                        ["displayName"] = account.DisplayName,
                        ["provider"] = account.Provider,
                    });
                return new JsonObject { ["ok"] = true, ["sessions"] = list, ["verifying"] = Verifying, ["providers"] = new JsonArray(Accepted.Select(p => (JsonNode?)p).ToArray()) };
            }
            case "ban":
            {
                string target = Text(command, "account");
                if (target.Length == 0 && uint.TryParse(Text(command, "player"), out uint player) && _players.TryGetValue(player, out var a)) target = a.AccountId;
                if (target.Length == 0) return Fail("ban needs \"account\" (an account id) or \"player\" (a player's number)");
                TimeSpan? duration = ParseDuration(Text(command, "duration"));
                if (Text(command, "duration").Length > 0 && duration is null) return Fail("duration: e.g. 30m, 12h, 7d (empty: forever)");
                var ban = Bans.Add(target, Text(command, "reason"), duration, Text(command, "by") is { Length: > 0 } by ? by : "admin");
                return new JsonObject { ["ok"] = true, ["ban"] = BanJson(ban) };
            }
            case "unban":
            {
                string target = Text(command, "account");
                if (target.Length == 0) return Fail("unban needs \"account\"");
                return Bans.Remove(target) ? new JsonObject { ["ok"] = true } : Fail($"{target} is not banned");
            }
            case "bans":
                return new JsonObject { ["ok"] = true, ["bans"] = new JsonArray(Bans.All.Select(b => (JsonNode?)BanJson(b)).ToArray()) };
            default:
                return new JsonObject { ["ok"] = false, ["handled"] = false };
        }
    }

    private static JsonObject BanJson(Ban b) => new()
    {
        ["accountId"] = b.AccountId,
        ["reason"] = b.Reason,
        ["until"] = b.Until?.ToString("O"),
        ["by"] = b.By,
        ["at"] = b.At.ToString("O"),
        ["active"] = b.Active,
    };

    private static string Text(JsonObject o, string key) => o[key] is JsonValue v ? (v.TryGetValue(out string? s) ? s : v.ToJsonString()).Trim() : "";

    private static JsonObject Fail(string why) => new() { ["ok"] = false, ["error"] = why };

    /// <summary>"30m", "12h", "7d", "90s" (or a number of minutes); null for anything else.</summary>
    internal static TimeSpan? ParseDuration(string text)
    {
        text = text.Trim().ToLowerInvariant();
        if (text.Length == 0) return null;
        char unit = char.IsAsciiLetter(text[^1]) ? text[^1] : 'm';
        string number = char.IsAsciiLetter(text[^1]) ? text[..^1] : text;
        if (!double.TryParse(number, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double n) || n <= 0)
            return null;
        return unit switch
        {
            's' => TimeSpan.FromSeconds(n),
            'm' => TimeSpan.FromMinutes(n),
            'h' => TimeSpan.FromHours(n),
            'd' => TimeSpan.FromDays(n),
            'w' => TimeSpan.FromDays(7 * n),
            _ => null,
        };
    }
}
