using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication.Providers;

/// <summary>
/// Playing without an account: the player picks a nickname, the device keeps a random id (in the
/// secure store) and the account is <c>guest:&lt;hash of the id&gt;</c> — the same on this device next
/// time. For LAN games, co-op, and "play without an account" next to real accounts.
/// </summary>
/// <remarks>
/// Nothing proves a guest id belongs to this device, so anyone could claim any guest account:
/// servers of game builds refuse guests unless the build profile allows them (<c>--allow-guest</c>).
/// Settings: <c>"guest": { "maxNameLength": 24 }</c>.
/// </remarks>
public sealed class GuestProvider : IAuthProvider
{
    /// <summary>"guest".</summary>
    public const string ProviderId = "guest";

    /// <inheritdoc/>
    public string Id => ProviderId;

    /// <inheritdoc/>
    public bool Insecure => true;

    /// <inheritdoc/>
    public Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel)
    {
        string? name = context.Parameter("name") ?? context.Store.LoadText("name");
        if (string.IsNullOrWhiteSpace(name)) return Task.FromResult<Credential?>(null);  // the login screen asks for a nickname
        string? device = context.Store.LoadText("device");
        if (device is null)
        {
            device = Convert.ToHexString(RandomNumberGenerator.GetBytes(24));
            context.Store.SaveText("device", device);
        }
        context.Store.SaveText("name", name.Trim());
        var json = new JsonObject { ["device"] = device, ["name"] = name.Trim() };
        return Task.FromResult<Credential?>(Credential.FromText(json.ToJsonString(), name.Trim()));
    }

    /// <inheritdoc/>
    public Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        string device, name;
        try
        {
            var json = JsonNode.Parse(context.CredentialText) as JsonObject;
            device = (string?)json?["device"] ?? "";
            name = ((string?)json?["name"] ?? "").Trim();
        }
        catch (Exception ex) when (ex is System.Text.Json.JsonException or InvalidOperationException)
        {
            return Task.FromResult(Verdict.Reject(RejectCodes.AuthFailed, "malformed guest credential"));
        }
        int max = (int)Math.Clamp(context.Settings.Number("maxNameLength") ?? 24, 3, 64);
        if (device.Length is < 16 or > 128) return Task.FromResult(Verdict.Reject(RejectCodes.AuthFailed, "malformed guest credential"));
        if (name.Length == 0 || name.Length > max || name.Any(char.IsControl))
            return Task.FromResult(Verdict.Reject(RejectCodes.AuthFailed, $"a guest name has 1 to {max} characters"));
        string id = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(device)))[..20].ToLowerInvariant();
        return Task.FromResult(Verdict.Accept($"guest:{id}", name, null, ProviderId));
    }

    /// <inheritdoc/>
    public Task SignOutAsync(AcquireContext context)
    {
        context.Store.Delete("name");  // the device id stays: the same guest account next time
        return Task.CompletedTask;
    }
}
