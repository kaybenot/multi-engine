using System.Text.Json;
using System.Text.Json.Nodes;

namespace MultiEngine;

/// <summary>
/// Who a player is: the account the server verified when the player connected (package me.auth:
/// Steam, OpenID Connect services, the engine's own accounts, ...). Get it from
/// <see cref="Player.Account"/> on the server.
/// </summary>
/// <remarks>
/// <para><see cref="AccountId"/> never changes for the same person and the same provider, so it is the key
/// for everything saved about them (<c>Db.LoadOrCreateAsync&lt;PlayerSave&gt;(player.Account!.AccountId)</c>).
/// It starts with the provider: <c>steam:76561198000000000</c>, <c>oidc:https://issuer|subject</c>,
/// <c>me:3f2a...</c> (the engine's account service), <c>guest:...</c>, <c>dev:1</c> (play mode).</para>
/// <para><see cref="DisplayName"/> is for people and may change between sessions: never use it as a key.</para>
/// </remarks>
public sealed class Account
{
    private static readonly IReadOnlyDictionary<string, string> s_noClaims = new Dictionary<string, string>();

    /// <summary>Creates an account (providers and tests; the server's accounts come from the handshake).</summary>
    /// <param name="accountId">The stable id, prefixed by the provider ("steam:7656...").</param>
    /// <param name="displayName">The name to show.</param>
    /// <param name="provider">The provider that verified it ("steam", "oidc", "ticket", "dev", ...).</param>
    /// <param name="claims">More facts from the provider (may be null).</param>
    public Account(string accountId, string displayName, string provider, IReadOnlyDictionary<string, string>? claims = null)
    {
        AccountId = accountId ?? throw new ArgumentNullException(nameof(accountId));
        DisplayName = displayName ?? "";
        Provider = provider ?? "";
        Claims = claims ?? s_noClaims;
    }

    /// <summary>The stable id, prefixed by the provider: "steam:7656...", "oidc:issuer|sub", "me:&lt;guid&gt;", "dev:1".</summary>
    public string AccountId { get; }

    /// <summary>The name to show (Steam persona, the account's nickname, ...). May change between sessions.</summary>
    public string DisplayName { get; }

    /// <summary>The provider that verified the account ("steam", "oidc", "ticket", "webhook", "guest", "dev", ...).</summary>
    public string Provider { get; }

    /// <summary>
    /// More facts the provider gave (all as text): e.g. "email", "email_verified", "steam.vacBanned",
    /// "steam.familyShared", "me.verified", the roles of a token. What is there depends on the provider.
    /// </summary>
    public IReadOnlyDictionary<string, string> Claims { get; }

    /// <summary>A claim, or null when the provider did not give it.</summary>
    /// <param name="name">The claim's name.</param>
    public string? Claim(string name) => Claims.TryGetValue(name, out var value) ? value : null;

    /// <summary>The id without the provider prefix ("7656..." for "steam:7656...").</summary>
    public string LocalId => AccountId.IndexOf(':') is var i and >= 0 ? AccountId[(i + 1)..] : AccountId;

    /// <summary>"Name (steam:7656...)".</summary>
    public override string ToString() => DisplayName.Length > 0 ? $"{DisplayName} ({AccountId})" : AccountId;

    /// <summary>The JSON the engine passes between C++ and C#: accountId, displayName, provider, claims.</summary>
    internal string ToJson() => new JsonObject
    {
        ["accountId"] = AccountId,
        ["displayName"] = DisplayName,
        ["provider"] = Provider,
        ["claims"] = ClaimsJson(Claims),
    }.ToJsonString();

    /// <summary>The claims as a JSON object of strings.</summary>
    internal static JsonObject ClaimsJson(IReadOnlyDictionary<string, string> claims)
    {
        var o = new JsonObject();
        foreach (var (k, v) in claims) o[k] = v;
        return o;
    }

    /// <summary>Reads <see cref="ToJson"/> (claims may also be a JSON string holding the object); null on bad input or no id.</summary>
    internal static Account? FromJson(string? json)
    {
        if (string.IsNullOrEmpty(json)) return null;
        try
        {
            if (JsonNode.Parse(json) is not JsonObject o) return null;
            string id = (string?)o["accountId"] ?? "";
            if (id.Length == 0) return null;
            JsonNode? claimsNode = o["claims"];
            if (claimsNode is JsonValue v && v.TryGetValue(out string? text)) claimsNode = string.IsNullOrEmpty(text) ? null : JsonNode.Parse(text);
            return new Account(id, (string?)o["displayName"] ?? "", (string?)o["provider"] ?? "", ReadClaims(claimsNode as JsonObject));
        }
        catch (JsonException)
        {
            return null;
        }
    }

    /// <summary>A JSON object as claims: strings as they are, other values as their JSON text.</summary>
    internal static IReadOnlyDictionary<string, string> ReadClaims(JsonObject? o)
    {
        var claims = new Dictionary<string, string>(StringComparer.Ordinal);
        if (o is null) return claims;
        foreach (var (k, node) in o)
        {
            if (node is null) continue;
            claims[k] = node is JsonValue value && value.TryGetValue(out string? s) ? s : node.ToJsonString();
        }
        return claims;
    }
}
