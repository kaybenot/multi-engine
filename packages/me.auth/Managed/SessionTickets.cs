using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// Session tickets: after a player is verified the server gives the client a short-lived ticket, so
/// reconnecting (a dropped connection, a crash) does not need the provider again. A ticket is
/// <c>v1.&lt;payload&gt;.&lt;HMAC-SHA256&gt;</c> (base64url): the account, the game, when it expires and a
/// one-time id. Servers that share Project Settings → Auth → Session key take each other's tickets;
/// without a key every server process makes a random one (tickets then work on that process only).
/// </summary>
internal sealed class SessionTickets
{
    private readonly byte[] _key;
    private readonly string _audience;
    private readonly TimeSpan _lifetime;

    public SessionTickets(string? key, string audience, TimeSpan lifetime)
    {
        _key = string.IsNullOrEmpty(key) ? RandomNumberGenerator.GetBytes(32) : SHA256.HashData(Encoding.UTF8.GetBytes(key));
        _audience = audience;
        _lifetime = lifetime;
    }

    public TimeSpan Lifetime => _lifetime;

    public byte[] Issue(Account account)
    {
        DateTimeOffset now = AuthClock.Now;
        var payload = new JsonObject
        {
            ["acc"] = account.AccountId,
            ["name"] = account.DisplayName,
            ["prov"] = account.Provider,
            ["claims"] = Account.ClaimsJson(account.Claims),
            ["aud"] = _audience,
            ["iat"] = now.ToUnixTimeSeconds(),
            ["exp"] = (now + _lifetime).ToUnixTimeSeconds(),
            ["jti"] = Convert.ToHexString(RandomNumberGenerator.GetBytes(12)),
        };
        string body = "v1." + Base64Url.Encode(Encoding.UTF8.GetBytes(payload.ToJsonString()));
        return Encoding.ASCII.GetBytes(body + "." + Base64Url.Encode(HMACSHA256.HashData(_key, Encoding.ASCII.GetBytes(body))));
    }

    /// <summary>The account in a ticket, or a refusal (bad signature, another game, expired, used before).</summary>
    public Verdict Verify(byte[] ticket, ReplayCache replay)
    {
        string text;
        try { text = Encoding.ASCII.GetString(ticket); }
        catch (ArgumentException) { return Verdict.Reject(RejectCodes.AuthFailed, "malformed session ticket"); }
        int dot = text.LastIndexOf('.');
        if (!text.StartsWith("v1.", StringComparison.Ordinal) || dot <= 3)
            return Verdict.Reject(RejectCodes.AuthFailed, "malformed session ticket");
        string body = text[..dot];
        byte[]? signature = Base64Url.TryDecode(text[(dot + 1)..]);
        if (signature is null || !CryptographicOperations.FixedTimeEquals(signature, HMACSHA256.HashData(_key, Encoding.ASCII.GetBytes(body))))
            return Verdict.Reject(RejectCodes.AuthExpired, "the session ticket is not from this server");
        JsonObject? payload;
        try { payload = JsonNode.Parse(Base64Url.TryDecode(body[3..]) ?? []) as JsonObject; }
        catch (System.Text.Json.JsonException) { payload = null; }
        if (payload is null) return Verdict.Reject(RejectCodes.AuthFailed, "malformed session ticket");
        if ((string?)payload["aud"] != _audience) return Verdict.Reject(RejectCodes.AuthFailed, "the session ticket is for another game");
        var expires = DateTimeOffset.FromUnixTimeSeconds((long?)payload["exp"] ?? 0);
        if (expires < AuthClock.Now) return Verdict.Reject(RejectCodes.AuthExpired, "the session ticket has expired");
        if (!replay.TryUse("session:" + (string?)payload["jti"], expires)) return Verdict.Reject(RejectCodes.AuthExpired, "the session ticket was used already");
        string id = (string?)payload["acc"] ?? "";
        if (id.Length == 0) return Verdict.Reject(RejectCodes.AuthFailed, "malformed session ticket");
        return Verdict.Accept(new Account(id, (string?)payload["name"] ?? "", (string?)payload["prov"] ?? "", Account.ReadClaims(payload["claims"] as JsonObject)));
    }

    /// <summary>When a ticket expires (read without checking it: the client's side), or null.</summary>
    public static DateTimeOffset? ExpiryOf(byte[] ticket)
    {
        try
        {
            string[] parts = Encoding.ASCII.GetString(ticket).Split('.');
            if (parts.Length != 3 || Base64Url.TryDecode(parts[1]) is not { } json) return null;
            return JsonNode.Parse(json)?["exp"] is { } exp ? DateTimeOffset.FromUnixTimeSeconds((long)exp) : null;
        }
        catch (Exception ex) when (ex is FormatException or System.Text.Json.JsonException or InvalidOperationException)
        {
            return null;
        }
    }
}

/// <summary>base64url without padding (RFC 4648 §5), as JWTs use it.</summary>
public static class Base64Url
{
    /// <summary>Encodes bytes.</summary>
    /// <param name="data">The bytes.</param>
    public static string Encode(ReadOnlySpan<byte> data) => Convert.ToBase64String(data).TrimEnd('=').Replace('+', '-').Replace('/', '_');

    /// <summary>Decodes text (with or without padding), or null when it is not base64url.</summary>
    /// <param name="text">The text.</param>
    public static byte[]? TryDecode(string text)
    {
        string s = text.Replace('-', '+').Replace('_', '/');
        s = (s.Length % 4) switch { 2 => s + "==", 3 => s + "=", 1 => s + "!", _ => s };
        try { return Convert.FromBase64String(s); }
        catch (FormatException) { return null; }
    }
}
