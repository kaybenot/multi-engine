using System.Collections.Concurrent;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using Konscious.Security.Cryptography;

namespace AccountService;

/// <summary>Argon2id password hashes in the PHC format ($argon2id$v=19$m=...,t=...,p=...$salt$hash).</summary>
public static class Passwords
{
    // OWASP's minimum for Argon2id: 19 MiB, 2 iterations, 1 lane.
    private const int MemoryKiB = 19456, Iterations = 2, Lanes = 1, SaltBytes = 16, HashBytes = 32;

    public static string Hash(string password)
    {
        byte[] salt = RandomNumberGenerator.GetBytes(SaltBytes);
        byte[] hash = Compute(password, salt, MemoryKiB, Iterations, Lanes, HashBytes);
        return $"$argon2id$v=19$m={MemoryKiB},t={Iterations},p={Lanes}${B64(salt)}${B64(hash)}";
    }

    public static bool Verify(string password, string phc)
    {
        try
        {
            string[] parts = phc.Split('$');  // "", "argon2id", "v=19", "m=..,t=..,p=..", salt, hash
            if (parts.Length != 6 || parts[1] != "argon2id") return false;
            var settings = parts[3].Split(',').Select(p => p.Split('=')).ToDictionary(p => p[0], p => int.Parse(p[1]));
            byte[] salt = FromB64(parts[4]), expected = FromB64(parts[5]);
            byte[] actual = Compute(password, salt, settings["m"], settings["t"], settings["p"], expected.Length);
            return CryptographicOperations.FixedTimeEquals(actual, expected);
        }
        catch (Exception ex) when (ex is FormatException or KeyNotFoundException)
        {
            return false;
        }
    }

    /// <summary>The same work as a check, for unknown emails: answers take as long whether the account exists or not.</summary>
    public static void Waste(string password) => Compute(password, new byte[SaltBytes], MemoryKiB, Iterations, Lanes, HashBytes);

    private static byte[] Compute(string password, byte[] salt, int memory, int iterations, int lanes, int length)
    {
        using var argon = new Argon2id(Encoding.UTF8.GetBytes(password)) { Salt = salt, MemorySize = memory, Iterations = iterations, DegreeOfParallelism = lanes };
        return argon.GetBytes(length);
    }

    private static string B64(byte[] b) => Convert.ToBase64String(b).TrimEnd('=');
    private static byte[] FromB64(string s) => Convert.FromBase64String(s.PadRight(s.Length + (4 - s.Length % 4) % 4, '='));
}

/// <summary>Random tokens (refresh tokens, email links) and their hashes: only hashes are stored.</summary>
public static class Secrets
{
    public static string NewToken() => Base64Url(RandomNumberGenerator.GetBytes(32));
    public static string NewId() => Guid.NewGuid().ToString("N");
    public static string HashOf(string token) => Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(token)));
    public static string Base64Url(ReadOnlySpan<byte> data) => Convert.ToBase64String(data).TrimEnd('=').Replace('+', '-').Replace('/', '_');
}

/// <summary>The service's ES256 signing key: game tickets and account access tokens are JWTs signed with it.</summary>
public sealed class SigningKey : IDisposable
{
    private readonly ECDsa _key;

    private SigningKey(ECDsa key)
    {
        _key = key;
        var p = key.ExportParameters(false);
        KeyId = Convert.ToHexString(SHA256.HashData([.. p.Q.X!, .. p.Q.Y!]))[..16].ToLowerInvariant();
        PublicPem = key.ExportSubjectPublicKeyInfoPem();
    }

    public string KeyId { get; }
    /// <summary>For Project Settings → Auth → ticket → publicKey.</summary>
    public string PublicPem { get; }

    /// <summary>
    /// The key from Accounts:SigningKey (PEM text, e.g. ${ACCOUNTS_SIGNING_KEY}) or the file Accounts:SigningKeyFile.
    /// Without either, development makes a new key in the file; production refuses to start.
    /// </summary>
    public static SigningKey Load(AccountOptions options, bool development, ILogger log)
    {
        var key = ECDsa.Create();
        if (!string.IsNullOrWhiteSpace(options.SigningKey))
        {
            key.ImportFromPem(options.SigningKey.Replace("\\n", "\n"));
            return new SigningKey(key);
        }
        if (File.Exists(options.SigningKeyFile))
        {
            key.ImportFromPem(File.ReadAllText(options.SigningKeyFile));
            return new SigningKey(key);
        }
        if (!development)
            throw new InvalidOperationException($"no signing key: set Accounts:SigningKey (e.g. \"${{ACCOUNTS_SIGNING_KEY}}\") or put the PEM in {options.SigningKeyFile}");
        key.Dispose();
        key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(options.SigningKeyFile))!);
        File.WriteAllText(options.SigningKeyFile, key.ExportPkcs8PrivateKeyPem());
        if (!OperatingSystem.IsWindows()) File.SetUnixFileMode(options.SigningKeyFile, UnixFileMode.UserRead | UnixFileMode.UserWrite);
        log.LogWarning("development: made a new signing key in {File} (keep it out of git; production reads it from Accounts:SigningKey)", options.SigningKeyFile);
        return new SigningKey(key);
    }

    public string Sign(JsonObject claims)
    {
        var header = new JsonObject { ["alg"] = "ES256", ["typ"] = "JWT", ["kid"] = KeyId };
        string input = Secrets.Base64Url(Encoding.UTF8.GetBytes(header.ToJsonString())) + "." + Secrets.Base64Url(Encoding.UTF8.GetBytes(claims.ToJsonString()));
        byte[] signature = _key.SignData(Encoding.ASCII.GetBytes(input), HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
        return input + "." + Secrets.Base64Url(signature);
    }

    /// <summary>The claims of a token this service signed, if the signature and the expiry are right; else null.</summary>
    public JsonObject? Read(string token, string audience)
    {
        string[] parts = token.Split('.');
        if (parts.Length != 3) return null;
        try
        {
            byte[] signature = FromBase64Url(parts[2]);
            if (!_key.VerifyData(Encoding.ASCII.GetBytes(parts[0] + "." + parts[1]), signature, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation))
                return null;
            var header = JsonNode.Parse(FromBase64Url(parts[0])) as JsonObject;
            var claims = JsonNode.Parse(FromBase64Url(parts[1])) as JsonObject;
            if ((string?)header?["alg"] != "ES256" || claims is null) return null;
            if ((long?)claims["exp"] is not { } exp || DateTimeOffset.FromUnixTimeSeconds(exp) < DateTimeOffset.UtcNow) return null;
            return (string?)claims["aud"] == audience ? claims : null;
        }
        catch (Exception ex) when (ex is FormatException or System.Text.Json.JsonException)
        {
            return null;
        }
    }

    public JsonObject Jwks()
    {
        var p = _key.ExportParameters(false);
        return new JsonObject
        {
            ["keys"] = new JsonArray(new JsonObject
            {
                ["kty"] = "EC", ["crv"] = "P-256", ["alg"] = "ES256", ["use"] = "sig", ["kid"] = KeyId,
                ["x"] = Secrets.Base64Url(p.Q.X), ["y"] = Secrets.Base64Url(p.Q.Y),
            }),
        };
    }

    private static byte[] FromBase64Url(string s)
    {
        s = s.Replace('-', '+').Replace('_', '/');
        return Convert.FromBase64String(s.PadRight(s.Length + (4 - s.Length % 4) % 4, '='));
    }

    public void Dispose() => _key.Dispose();
}

/// <summary>
/// Failed sign-ins per email, for every email (known or not), so a locked "account" says nothing about
/// whether the account exists. In memory: several instances of the service each count their own.
/// </summary>
public sealed class Lockout
{
    private readonly ConcurrentDictionary<string, (int Failures, DateTimeOffset Until)> _state = new(StringComparer.Ordinal);
    private readonly int _after;
    private readonly TimeSpan _for;

    public Lockout(int after, int minutes)
    {
        _after = Math.Max(1, after);
        _for = TimeSpan.FromMinutes(Math.Max(1, minutes));
    }

    public bool Locked(string email) => _state.TryGetValue(email, out var s) && s.Until > DateTimeOffset.UtcNow;

    public void Failed(string email) => _state.AddOrUpdate(email, _ => (1, DateTimeOffset.MinValue), (_, s) =>
    {
        int failures = s.Until > DateTimeOffset.MinValue && s.Until <= DateTimeOffset.UtcNow ? 1 : s.Failures + 1;  // a lock that ran out starts over
        return failures >= _after ? (failures, DateTimeOffset.UtcNow + _for) : (failures, DateTimeOffset.MinValue);
    });

    public void Succeeded(string email) => _state.TryRemove(email, out _);
}
