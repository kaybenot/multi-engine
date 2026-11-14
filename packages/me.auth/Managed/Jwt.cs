using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>A JSON Web Token as it came (RFC 7519): header, payload and signature, not verified yet (see <see cref="JwtValidator"/>).</summary>
public sealed class Jwt
{
    private Jwt(string text, JsonObject header, JsonObject payload, byte[] signingInput, byte[] signature)
    {
        Text = text;
        Header = header;
        Payload = payload;
        SigningInput = signingInput;
        Signature = signature;
    }

    /// <summary>The token as text.</summary>
    public string Text { get; }
    /// <summary>The header (alg, kid, typ).</summary>
    public JsonObject Header { get; }
    /// <summary>The claims.</summary>
    public JsonObject Payload { get; }
    /// <summary>"header.payload" as ASCII: what the signature covers.</summary>
    public byte[] SigningInput { get; }
    /// <summary>The signature's bytes.</summary>
    public byte[] Signature { get; }
    /// <summary>The algorithm the token says it is signed with ("ES256", "RS256", ...).</summary>
    public string Algorithm => (string?)Header["alg"] ?? "";
    /// <summary>The key id, or null.</summary>
    public string? KeyId => (string?)Header["kid"];

    /// <summary>A claim as text (strings as they are, other values as JSON), or null.</summary>
    /// <param name="name">The claim.</param>
    public string? Claim(string name) => Payload[name] switch
    {
        null => null,
        JsonValue v when v.TryGetValue(out string? s) => s,
        var node => node.ToJsonString(),
    };

    /// <summary>A numeric claim (exp, iat, nbf), or null.</summary>
    /// <param name="name">The claim.</param>
    public long? Seconds(string name) => Payload[name] is JsonValue v
        ? v.TryGetValue(out long l) ? l : v.TryGetValue(out double d) ? (long)d : null
        : null;

    /// <summary>The audience: one or more strings.</summary>
    /// <param name="claim">The claim that holds it ("aud"; Cognito access tokens: "client_id").</param>
    public IReadOnlyList<string> Audiences(string claim = "aud") => Payload[claim] switch
    {
        JsonArray a => a.Select(n => (string?)n ?? "").ToList(),
        JsonValue v when v.TryGetValue(out string? s) => [s],
        _ => [],
    };

    /// <summary>Splits a token. Throws <see cref="AuthException"/> (auth_failed) when it is not a JWT.</summary>
    /// <param name="token">The token.</param>
    public static Jwt Parse(string token)
    {
        token = token.Trim();
        string[] parts = token.Split('.');
        if (parts.Length != 3 || token.Length > 16 * 1024) throw new AuthException(RejectCodes.AuthFailed, "not a JWT");
        try
        {
            var header = JsonNode.Parse(Base64Url.TryDecode(parts[0]) ?? throw new FormatException()) as JsonObject ?? throw new FormatException();
            var payload = JsonNode.Parse(Base64Url.TryDecode(parts[1]) ?? throw new FormatException()) as JsonObject ?? throw new FormatException();
            byte[] signature = Base64Url.TryDecode(parts[2]) ?? throw new FormatException();
            return new Jwt(token, header, payload, Encoding.ASCII.GetBytes(parts[0] + "." + parts[1]), signature);
        }
        catch (Exception ex) when (ex is FormatException or System.Text.Json.JsonException)
        {
            throw new AuthException(RejectCodes.AuthFailed, "malformed JWT");
        }
    }

    /// <summary>Signs claims into a token (ES256 / ES384 / ES512 by the key's curve, or RS256): tools, tests, a C# backend issuing tickets.</summary>
    /// <param name="payload">The claims.</param>
    /// <param name="key">An ECDsa or RSA private key.</param>
    /// <param name="keyId">The kid to put in the header, or null.</param>
    public static string Sign(JsonObject payload, AsymmetricAlgorithm key, string? keyId = null)
    {
        string alg = key switch
        {
            ECDsa ec => ec.KeySize switch { 256 => "ES256", 384 => "ES384", 521 => "ES512", _ => throw new ArgumentException("unsupported curve") },
            RSA => "RS256",
            _ => throw new ArgumentException("an ECDsa or RSA key", nameof(key)),
        };
        var header = new JsonObject { ["alg"] = alg, ["typ"] = "JWT" };
        if (keyId is not null) header["kid"] = keyId;
        string input = Base64Url.Encode(Encoding.UTF8.GetBytes(header.ToJsonString())) + "." + Base64Url.Encode(Encoding.UTF8.GetBytes(payload.ToJsonString()));
        byte[] data = Encoding.ASCII.GetBytes(input);
        byte[] signature = key switch
        {
            ECDsa ec => ec.SignData(data, HashOf(alg), DSASignatureFormat.IeeeP1363FixedFieldConcatenation),
            RSA rsa => rsa.SignData(data, HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1),
            _ => throw new InvalidOperationException(),
        };
        return input + "." + Base64Url.Encode(signature);
    }

    internal static HashAlgorithmName HashOf(string alg) => alg[^3..] switch
    {
        "256" => HashAlgorithmName.SHA256,
        "384" => HashAlgorithmName.SHA384,
        "512" => HashAlgorithmName.SHA512,
        _ => throw new AuthException(RejectCodes.AuthFailed, $"unsupported algorithm {alg}"),
    };
}

/// <summary>A key that verifies JWT signatures: from a JWK (JWKS of a service), a PEM public key, or an HMAC secret.</summary>
public sealed class JwtKey
{
    private readonly AsymmetricAlgorithm? _public;
    private readonly byte[]? _secret;

    private JwtKey(string? keyId, AsymmetricAlgorithm? publicKey, byte[]? secret, string? algorithm)
    {
        KeyId = keyId;
        _public = publicKey;
        _secret = secret;
        Algorithm = algorithm;
    }

    /// <summary>The kid, or null.</summary>
    public string? KeyId { get; }
    /// <summary>The algorithm the key is meant for ("alg" of the JWK), or null.</summary>
    public string? Algorithm { get; }
    /// <summary>"EC", "RSA" or "oct".</summary>
    public string Type => _public switch { ECDsa => "EC", RSA => "RSA", _ => "oct" };

    /// <summary>A public key in PEM ("-----BEGIN PUBLIC KEY-----", EC or RSA).</summary>
    /// <param name="pem">The PEM text.</param>
    /// <param name="keyId">Its kid (tokens naming another kid do not use it), or null.</param>
    public static JwtKey FromPem(string pem, string? keyId = null)
    {
        pem = pem.Replace("\\n", "\n").Trim();
        try
        {
            var ec = ECDsa.Create();
            ec.ImportFromPem(pem);
            return new JwtKey(keyId, ec, null, null);
        }
        catch (Exception ex) when (ex is CryptographicException or ArgumentException)
        {
            try
            {
                var rsa = RSA.Create();
                rsa.ImportFromPem(pem);
                return new JwtKey(keyId, rsa, null, null);
            }
            catch (Exception inner) when (inner is CryptographicException or ArgumentException)
            {
                throw new AuthException(RejectCodes.AuthNotConfigured, "the public key is not a PEM EC or RSA public key");
            }
        }
    }

    /// <summary>A shared secret (HS256: only for services that sign with one, e.g. older Supabase projects). Server-only.</summary>
    /// <param name="secret">The secret.</param>
    public static JwtKey FromSecret(string secret) => new(null, null, Encoding.UTF8.GetBytes(secret), "HS256");

    /// <summary>A key of a JWKS (RFC 7517): kty EC (P-256/384/521) or RSA; null for other kinds or keys not for signatures.</summary>
    /// <param name="jwk">The key's object.</param>
    public static JwtKey? FromJwk(JsonObject jwk)
    {
        string kty = (string?)jwk["kty"] ?? "";
        if ((string?)jwk["use"] is { } use && use != "sig") return null;
        string? kid = (string?)jwk["kid"], alg = (string?)jwk["alg"];
        try
        {
            switch (kty)
            {
                case "RSA":
                {
                    var rsa = RSA.Create();
                    rsa.ImportParameters(new RSAParameters { Modulus = Bytes(jwk, "n"), Exponent = Bytes(jwk, "e") });
                    return new JwtKey(kid, rsa, null, alg);
                }
                case "EC":
                {
                    ECCurve curve = (string?)jwk["crv"] switch
                    {
                        "P-256" => ECCurve.NamedCurves.nistP256,
                        "P-384" => ECCurve.NamedCurves.nistP384,
                        "P-521" => ECCurve.NamedCurves.nistP521,
                        _ => throw new CryptographicException("unknown curve"),
                    };
                    var ec = ECDsa.Create(new ECParameters { Curve = curve, Q = new ECPoint { X = Bytes(jwk, "x"), Y = Bytes(jwk, "y") } });
                    return new JwtKey(kid, ec, null, alg);
                }
                default:
                    return null;  // "oct" keys never come from a public JWKS; "OKP" (EdDSA) is not supported by .NET
            }
        }
        catch (Exception ex) when (ex is CryptographicException or FormatException)
        {
            Log.Warn($"auth: a JWKS key ({kid}) cannot be read: {ex.Message}");
            return null;
        }
    }

    /// <summary>The keys of a JWKS document ({"keys":[...]}).</summary>
    /// <param name="jwks">The document.</param>
    public static IReadOnlyList<JwtKey> FromJwks(JsonObject jwks) =>
        (jwks["keys"] as JsonArray ?? []).OfType<JsonObject>().Select(FromJwk).OfType<JwtKey>().ToList();

    /// <summary>The public key as a JWK (for an account service's /.well-known/jwks.json).</summary>
    public JsonObject ToJwk()
    {
        var o = new JsonObject();
        if (KeyId is not null) o["kid"] = KeyId;
        o["use"] = "sig";
        switch (_public)
        {
            case ECDsa ec:
            {
                var p = ec.ExportParameters(false);
                o["kty"] = "EC";
                o["crv"] = ec.KeySize switch { 256 => "P-256", 384 => "P-384", _ => "P-521" };
                o["alg"] = ec.KeySize switch { 256 => "ES256", 384 => "ES384", _ => "ES512" };
                o["x"] = Base64Url.Encode(p.Q.X);
                o["y"] = Base64Url.Encode(p.Q.Y);
                break;
            }
            case RSA rsa:
            {
                var p = rsa.ExportParameters(false);
                o["kty"] = "RSA";
                o["alg"] = "RS256";
                o["n"] = Base64Url.Encode(p.Modulus);
                o["e"] = Base64Url.Encode(p.Exponent);
                break;
            }
            default: throw new InvalidOperationException("secrets are never published");
        }
        return o;
    }

    /// <summary>True when the token's signature is right for this key and the token's algorithm fits the key's kind.</summary>
    /// <param name="jwt">The token.</param>
    public bool Verifies(Jwt jwt)
    {
        string alg = jwt.Algorithm;
        if (Algorithm is not null && Algorithm != alg) return false;
        try
        {
            switch (alg)
            {
                case "ES256" or "ES384" or "ES512" when _public is ECDsa ec:
                    return ec.VerifyData(jwt.SigningInput, jwt.Signature, Jwt.HashOf(alg), DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
                case "RS256" or "RS384" or "RS512" when _public is RSA rsa:
                    return rsa.VerifyData(jwt.SigningInput, jwt.Signature, Jwt.HashOf(alg), RSASignaturePadding.Pkcs1);
                case "PS256" or "PS384" or "PS512" when _public is RSA rsa:
                    return rsa.VerifyData(jwt.SigningInput, jwt.Signature, Jwt.HashOf(alg), RSASignaturePadding.Pss);
                case "HS256" when _secret is not null:
                    return CryptographicOperations.FixedTimeEquals(HMACSHA256.HashData(_secret, jwt.SigningInput), jwt.Signature);
                default:
                    return false;  // "none", HS* with a public key (key confusion), a mismatch of kind
            }
        }
        catch (CryptographicException)
        {
            return false;
        }
    }

    private static byte[] Bytes(JsonObject o, string name) =>
        Base64Url.TryDecode((string?)o[name] ?? throw new FormatException($"no {name}")) ?? throw new FormatException($"bad {name}");
}

/// <summary>What a token must be to be taken.</summary>
public sealed class JwtRules
{
    /// <summary>Issuers taken ("iss"); empty: any (only when keys are the issuer's own, e.g. the engine's tickets).</summary>
    public IReadOnlyList<string> Issuers { get; init; } = [];
    /// <summary>Audiences taken (any one of them must be in the token); empty: not checked.</summary>
    public IReadOnlyList<string> Audiences { get; init; } = [];
    /// <summary>The claim holding the audience ("aud"; Cognito access tokens: "client_id").</summary>
    public string AudienceClaim { get; init; } = "aud";
    /// <summary>Algorithms taken. Never "none"; "HS256" only with a secret key.</summary>
    public IReadOnlyList<string> Algorithms { get; init; } = ["ES256", "ES384", "ES512", "RS256", "RS384", "RS512", "PS256", "PS384", "PS512"];
    /// <summary>Clock differences tolerated for exp / nbf / iat.</summary>
    public TimeSpan ClockSkew { get; init; } = TimeSpan.FromSeconds(60);
    /// <summary>When set, a token issued (iat) longer ago than this is refused, whatever its exp says.</summary>
    public TimeSpan? MaxAge { get; init; }
    /// <summary>When set, the token's "typ" header must be this (e.g. "JWT").</summary>
    public string? Type { get; init; }
}

/// <summary>Checks a JWT: signature, algorithm, issuer, audience, expiry.</summary>
public static class JwtValidator
{
    /// <summary>Null when the token is good; otherwise the refusal (code and reason).</summary>
    /// <param name="jwt">The token.</param>
    /// <param name="keys">The keys that may have signed it (a token naming a kid uses only that key).</param>
    /// <param name="rules">What it must be.</param>
    public static Verdict? Check(Jwt jwt, IEnumerable<JwtKey> keys, JwtRules rules)
    {
        string alg = jwt.Algorithm;
        if (alg.Length == 0 || alg.Equals("none", StringComparison.OrdinalIgnoreCase) || !rules.Algorithms.Contains(alg))
            return Verdict.Reject(RejectCodes.AuthFailed, $"token algorithm {alg} is not taken");
        if (rules.Type is { } typ && !string.Equals((string?)jwt.Header["typ"], typ, StringComparison.OrdinalIgnoreCase))
            return Verdict.Reject(RejectCodes.AuthFailed, "wrong token type");
        var candidates = keys.Where(k => jwt.KeyId is null || k.KeyId is null || k.KeyId == jwt.KeyId).ToList();
        if (candidates.Count == 0) return Verdict.Reject(RejectCodes.AuthFailed, $"no key {jwt.KeyId} to check the token with");
        if (!candidates.Any(k => k.Verifies(jwt))) return Verdict.Reject(RejectCodes.AuthFailed, "bad token signature");

        DateTimeOffset now = AuthClock.Now;
        if (jwt.Seconds("exp") is not { } exp) return Verdict.Reject(RejectCodes.AuthFailed, "the token never expires");
        if (DateTimeOffset.FromUnixTimeSeconds(exp) + rules.ClockSkew < now) return Verdict.Reject(RejectCodes.AuthExpired, "the token has expired");
        if (jwt.Seconds("nbf") is { } nbf && DateTimeOffset.FromUnixTimeSeconds(nbf) - rules.ClockSkew > now)
            return Verdict.Reject(RejectCodes.AuthFailed, "the token is not valid yet (check the clocks)");
        if (jwt.Seconds("iat") is { } iat)
        {
            var issued = DateTimeOffset.FromUnixTimeSeconds(iat);
            if (issued - rules.ClockSkew > now) return Verdict.Reject(RejectCodes.AuthFailed, "the token was issued in the future (check the clocks)");
            if (rules.MaxAge is { } maxAge && issued + maxAge + rules.ClockSkew < now) return Verdict.Reject(RejectCodes.AuthExpired, "the token is too old");
        }
        else if (rules.MaxAge is not null)
        {
            return Verdict.Reject(RejectCodes.AuthFailed, "the token has no iat");
        }
        if (rules.Issuers.Count > 0 && !rules.Issuers.Contains(jwt.Claim("iss") ?? ""))
            return Verdict.Reject(RejectCodes.AuthFailed, $"the token is from another issuer ({jwt.Claim("iss")})");
        if (rules.Audiences.Count > 0 && !jwt.Audiences(rules.AudienceClaim).Any(rules.Audiences.Contains))
            return Verdict.Reject(RejectCodes.AuthFailed, "the token is for another audience");
        return null;
    }
}
