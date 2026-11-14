using System.Text.Json.Nodes;

namespace MultiEngine.Authentication.Providers;

/// <summary>
/// Play mode accounts: every test client is signed in at once as "Player 1", "Player 2", ...
/// (Project Settings → Auth → Dev accounts), accounts <c>dev:1</c>, <c>dev:2</c>, ... No login, nothing to set up.
/// </summary>
/// <remarks>Anyone can claim any dev account, so servers of game builds refuse it unless the build profile allows it (<c>--allow-dev</c>).</remarks>
public sealed class DevProvider : IAuthProvider
{
    /// <summary>"dev".</summary>
    public const string ProviderId = "dev";

    /// <inheritdoc/>
    public string Id => ProviderId;

    /// <inheritdoc/>
    public bool Insecure => true;

    /// <inheritdoc/>
    public Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel)
    {
        // A login screen may pick the account: Auth.LoginAsync("dev", new() { ["account"] = "3" }).
        int number = int.TryParse(context.Parameter("account"), out int n) && n > 0 ? n : context.ClientIndex + 1;
        var json = new JsonObject { ["account"] = number };
        return Task.FromResult<Credential?>(Credential.FromText(json.ToJsonString(), NameOf(number, DevAccounts.Names)));
    }

    /// <inheritdoc/>
    public Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        int number;
        try { number = (int?)JsonNode.Parse(context.CredentialText)?["account"] ?? 0; }
        catch (Exception ex) when (ex is System.Text.Json.JsonException or FormatException or InvalidOperationException) { number = 0; }
        if (number is < 1 or > 10_000) return Task.FromResult(Verdict.Reject(RejectCodes.AuthFailed, "malformed dev credential"));
        return Task.FromResult(Verdict.Accept($"dev:{number}", NameOf(number, DevAccounts.Names), null, ProviderId));
    }

    private static string NameOf(int number, IReadOnlyList<string> names) =>
        number <= names.Count && names[number - 1].Trim().Length > 0 ? names[number - 1].Trim() : $"Player {number}";
}

/// <summary>The names of the dev accounts (Project Settings → Auth → Dev), set by the engine from the settings.</summary>
internal static class DevAccounts
{
    public static IReadOnlyList<string> Names { get; set; } = Array.Empty<string>();
}
