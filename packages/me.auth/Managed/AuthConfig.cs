using System.Text.Json.Nodes;
using MultiEngine.Runtime;

namespace MultiEngine.Authentication;

/// <summary>
/// Project Settings → Auth (<c>ProjectSettings/Auth.json</c>) as this process uses it:
/// <code>
/// {
///   "gameId": "my-game",
///   "editor": { "providers": ["dev"] },
///   "build":  { "providers": ["steam", "ticket"], "allowDev": false, "allowGuest": false },
///   "client": { "providers": ["session", "steam", "ticket"] },
///   "dev": { "accounts": ["Player 1", "Player 2"] },
///   "session": { "lifetime": 600, "key": "${GAME_SESSION_KEY}" },
///   "admission": { "whitelist": [], "maxAccounts": 0, "duplicateLogin": "kick-old" },
///   "providers": { "steam": { ... }, "ticket": { ... } }
/// }
/// </code>
/// "editor" is play mode, "build" the dedicated server and the client of a game build. The server's
/// command line (<c>--auth-providers steam,ticket</c>, <c>--allow-dev</c>, <c>--allow-guest</c>) and the
/// environment (<c>ME_AUTH_PROVIDERS</c>) override the build profile.
/// </summary>
internal sealed class AuthConfig
{
    public const string Section = "Auth";

    public required bool IsBuild { get; init; }
    public required AuthGame Game { get; init; }
    /// <summary>The providers the server takes, in order.</summary>
    public required IReadOnlyList<string> ServerProviders { get; init; }
    /// <summary>The providers the client tries without asking the player, in order ("session" first: reconnecting).</summary>
    public required IReadOnlyList<string> ClientProviders { get; init; }
    public required bool AllowDev { get; init; }
    public required bool AllowGuest { get; init; }
    public required IReadOnlyList<string> DevAccounts { get; init; }
    public required double SessionLifetime { get; init; }
    public required string? SessionKey { get; init; }
    public required IReadOnlyList<string> Whitelist { get; init; }
    public required int MaxAccounts { get; init; }
    public required DuplicateLogin DuplicateLogin { get; init; }
    public required double VerifyTimeout { get; init; }
    public required JsonObject Providers { get; init; }

    public ProviderSettings SettingsOf(string provider) => new(Providers[provider] as JsonObject);

    /// <summary>The configuration of this process (play mode: "editor", game builds: "build").</summary>
    public static AuthConfig ForThisProcess() => Read(EngineEnvironment.Section(Section), EngineEnvironment.Role != EngineRole.Editor,
                                                      EngineEnvironment.ProductName, EngineEnvironment.Arg);

    /// <summary>Reads the settings (tests pass their own section and arguments).</summary>
    public static AuthConfig Read(JsonObject? section, bool isBuild, string productName, Func<string, string?> arg)
    {
        section ??= new JsonObject();
        var profile = section[isBuild ? "build" : "editor"] as JsonObject;
        var client = section["client"] as JsonObject;

        List<string> server = Strings(profile?["providers"]);
        if (!isBuild && server.Count == 0 && profile?["providers"] is null) server.Add("dev");  // play mode works without settings
        bool allowDev = !isBuild || Bool(profile?["allowDev"]);
        bool allowGuest = !isBuild || Bool(profile?["allowGuest"]);
        if (isBuild)
        {
            string? overrideProviders = arg("authProviders") ?? Environment.GetEnvironmentVariable("ME_AUTH_PROVIDERS");
            if (!string.IsNullOrWhiteSpace(overrideProviders))
                server = overrideProviders.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).ToList();
            allowDev |= arg("allowDev") == "true";
            allowGuest |= arg("allowGuest") == "true";
        }
        List<string> clientProviders = Strings(client?["providers"]);
        if (clientProviders.Count == 0)
        {
            clientProviders.Add("session");
            clientProviders.AddRange(server.Where(p => p != "session"));
        }
        else if (!clientProviders.Contains("session"))
        {
            clientProviders.Insert(0, "session");
        }

        var dev = section["dev"] as JsonObject;
        var session = section["session"] as JsonObject;
        var admission = section["admission"] as JsonObject;
        string gameId = EngineEnvironment.Text(section["gameId"]) is { Length: > 0 } id ? id : Slug(productName);
        return new AuthConfig
        {
            IsBuild = isBuild,
            Game = new AuthGame(gameId, productName, isBuild),
            ServerProviders = server.Distinct(StringComparer.Ordinal).ToList(),
            ClientProviders = clientProviders.Distinct(StringComparer.Ordinal).ToList(),
            AllowDev = allowDev,
            AllowGuest = allowGuest,
            DevAccounts = Strings(dev?["accounts"]),
            SessionLifetime = Math.Clamp(EngineEnvironment.Number(session?["lifetime"]) ?? 600, 10, 7 * 24 * 3600),
            SessionKey = EngineEnvironment.Text(session?["key"]) is { Length: > 0 } key ? ProviderSettings.Expand(key) : null,
            Whitelist = Strings(admission?["whitelist"]),
            MaxAccounts = (int)Math.Max(0, EngineEnvironment.Number(admission?["maxAccounts"]) ?? 0),
            DuplicateLogin = (EngineEnvironment.Text(admission?["duplicateLogin"]) ?? "kick-old") switch
            {
                "reject-new" => DuplicateLogin.RejectNew,
                "allow" => DuplicateLogin.Allow,
                _ => DuplicateLogin.KickOld,
            },
            VerifyTimeout = Math.Clamp(EngineEnvironment.Number(section["verifyTimeout"]) ?? 12, 1, 120),
            Providers = (section["providers"] as JsonObject)?.DeepClone() as JsonObject ?? new JsonObject(),
        };
    }

    private static bool Bool(JsonNode? node) => EngineEnvironment.Bool(node) == true;

    private static List<string> Strings(JsonNode? node) => node switch
    {
        JsonArray a => a.Select(n => EngineEnvironment.Text(n)?.Trim() ?? "").Where(s => s.Length > 0).ToList(),
        JsonValue v when EngineEnvironment.Text(v) is { } s => s.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).ToList(),
        _ => new List<string>(),
    };

    /// <summary>"My Game!" → "my-game".</summary>
    internal static string Slug(string text)
    {
        var chars = text.Trim().ToLowerInvariant().Select(c => char.IsAsciiLetterOrDigit(c) ? c : '-').ToArray();
        string slug = string.Join('-', new string(chars).Split('-', StringSplitOptions.RemoveEmptyEntries));
        return slug.Length == 0 ? "game" : slug;
    }
}

/// <summary>What happens when an account that is already playing signs in again.</summary>
public enum DuplicateLogin
{
    /// <summary>The old connection is kicked (code duplicate_login), the new one plays (default: a crashed client can come back at once).</summary>
    KickOld,
    /// <summary>The new connection is refused while the old one plays.</summary>
    RejectNew,
    /// <summary>Both play (several characters of one account at once).</summary>
    Allow,
}
