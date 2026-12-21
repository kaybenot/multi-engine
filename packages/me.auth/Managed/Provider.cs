using System.Text;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// A way to sign in: Steam, an OpenID Connect service, the engine's account service, a webhook, a
/// guest... One class for both sides: the client gets a credential (<see cref="AcquireAsync"/>), the
/// server checks it (<see cref="VerifyAsync"/>). The engine finds every non-abstract class that
/// implements it (engine packages, the game's own packages and scripts) and creates it once with a
/// parameterless constructor.
/// </summary>
/// <remarks>
/// <para>Which providers a game uses and how they are set up is in Project Settings → Auth
/// (<c>ProjectSettings/Auth.json</c>, section <c>providers.&lt;Id&gt;</c>: see <see cref="ProviderSettings"/>).</para>
/// <para>Both methods run off the game's threads (they may wait on the network): do not touch the
/// World from them. The server never waits for them in a tick.</para>
/// </remarks>
/// <example>
/// <code>
/// // A provider of the game's own (Scripts/Shared/StudioAuth.cs): its backend checks the token.
/// public sealed class StudioAuth : IAuthProvider
/// {
///     public string Id =&gt; "studio";
///
///     public async Task&lt;Credential?&gt; AcquireAsync(AcquireContext context, CancellationToken cancel)
///     {
///         string? token = context.Parameter("token");          // Auth.LoginWithTokenAsync("studio", token)
///         return token is null ? null : Credential.FromText(token);
///     }
///
///     public async Task&lt;Verdict&gt; VerifyAsync(VerifyContext context, CancellationToken cancel)
///     {
///         var answer = await context.Http.GetFromJsonAsync&lt;StudioUser&gt;(
///             context.Settings.Require("url") + "/me?token=" + Uri.EscapeDataString(context.CredentialText), cancel);
///         return answer is null ? Verdict.Reject(RejectCodes.AuthFailed, "unknown token")
///                               : Verdict.Accept("studio:" + answer.Id, answer.Name);
///     }
/// }
/// </code>
/// </example>
public interface IAuthProvider
{
    /// <summary>The provider's id: lower case, used in settings, in the handshake and as the account id prefix ("steam").</summary>
    string Id { get; }

    /// <summary>Settings of this provider that only the server may know (API keys, secrets): they are left out of client builds.</summary>
    IReadOnlyCollection<string> ServerOnlySettings => Array.Empty<string>();

    /// <summary>
    /// True for providers anyone can claim any account with (dev, guest): game servers of builds
    /// refuse them unless the build profile allows them explicitly.
    /// </summary>
    bool Insecure => false;

    /// <summary>
    /// Client: the credential to send to the server, or null when the player has to sign in first
    /// (<see cref="AcquireContext.Interactive"/> is false while the client starts; true when the
    /// game's login screen calls <see cref="MultiEngine.Auth.LoginAsync"/>). Throw
    /// <see cref="AuthException"/> to show the player why it failed.
    /// </summary>
    /// <param name="context">Settings, what the login screen passed, storage, HTTP.</param>
    /// <param name="cancel">Cancelled when the client stops.</param>
    Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel) => Task.FromResult<Credential?>(null);

    /// <summary>Server: who sent this credential, or why it is refused. Never trust anything the client says that is not proven by the credential.</summary>
    /// <param name="context">The credential, settings, HTTP, the replay cache.</param>
    /// <param name="cancel">Cancelled when the client leaves or the verification takes too long.</param>
    Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel) =>
        Task.FromResult(Verdict.Reject(RejectCodes.ProviderNotAccepted, $"{Id} accounts cannot be verified by the server"));

    /// <summary>Client: forget what the provider keeps for this player (tokens in <see cref="AcquireContext.Store"/>): <see cref="MultiEngine.Auth.LogoutAsync"/>.</summary>
    /// <param name="context">Settings and storage.</param>
    Task SignOutAsync(AcquireContext context) => Task.CompletedTask;

    /// <summary>
    /// Files a game build needs next to the game's executable for this provider (e.g. the Steam library
    /// on the client). Called by the editor's game build for each side.
    /// </summary>
    /// <param name="settings">This provider's settings.</param>
    /// <param name="side">"client" or "server".</param>
    /// <param name="platform">"Windows", "Linux" or "MacOS".</param>
    IEnumerable<BuildFile> BuildFiles(ProviderSettings settings, string side, string platform) => [];
}

/// <summary>A file a game build copies (see <see cref="IAuthProvider.BuildFiles"/>).</summary>
/// <param name="From">Where it is (absolute).</param>
/// <param name="To">Where it goes, relative to the side's folder (next to the executable: just the file name).</param>
/// <param name="Why">For the build's log.</param>
public sealed record BuildFile(string From, string To, string Why);

/// <summary>What the client sends to the server to prove who it is (a ticket, a token). At most 16 KiB.</summary>
public sealed class Credential
{
    /// <summary>A credential of raw bytes.</summary>
    /// <param name="bytes">The bytes the provider's <see cref="IAuthProvider.VerifyAsync"/> reads.</param>
    /// <param name="displayName">How the client calls the player until the server says (may be null).</param>
    public Credential(byte[] bytes, string? displayName = null)
    {
        Bytes = bytes ?? throw new ArgumentNullException(nameof(bytes));
        DisplayName = displayName;
    }

    /// <summary>The bytes sent in the handshake.</summary>
    public byte[] Bytes { get; }

    /// <summary>The player's name as the client knows it (shown while connecting), or null.</summary>
    public string? DisplayName { get; }

    /// <summary>A credential holding text (a JWT, a hex ticket), as UTF-8.</summary>
    /// <param name="text">The text.</param>
    /// <param name="displayName">How the client calls the player until the server says (may be null).</param>
    public static Credential FromText(string text, string? displayName = null) => new(Encoding.UTF8.GetBytes(text), displayName);
}

/// <summary>The server's answer to a credential: an account, or a refusal with a code from <see cref="RejectCodes"/>.</summary>
public sealed class Verdict
{
    private Verdict(Account? account, string code, string reason, JsonObject? details)
    {
        Account = account;
        Code = code;
        Reason = reason;
        Details = details;
    }

    /// <summary>The verified account, or null when refused.</summary>
    public Account? Account { get; }
    /// <summary>True when the credential proved an account.</summary>
    public bool Accepted => Account is not null;
    /// <summary>Why it was refused (<see cref="RejectCodes"/>); "" when accepted.</summary>
    public string Code { get; }
    /// <summary>The reason for people (logs, the client's error text); "" when accepted.</summary>
    public string Reason { get; }
    /// <summary>More for the client, as JSON (e.g. {"accepted":["steam"]}); may be null.</summary>
    public JsonObject? Details { get; }

    /// <summary>The credential is good: this is the account.</summary>
    /// <param name="accountId">The stable id with the provider prefix ("steam:7656...").</param>
    /// <param name="displayName">The name to show.</param>
    /// <param name="claims">More facts (may be null).</param>
    /// <param name="provider">The provider id (null: the prefix of <paramref name="accountId"/>).</param>
    public static Verdict Accept(string accountId, string displayName, IReadOnlyDictionary<string, string>? claims = null, string? provider = null)
    {
        if (string.IsNullOrWhiteSpace(accountId)) throw new ArgumentException("an account needs an id", nameof(accountId));
        provider ??= accountId.IndexOf(':') is var i and > 0 ? accountId[..i] : "";
        return new Verdict(new Account(accountId, displayName, provider, claims), "", "", null);
    }

    /// <summary>A JSON object as claims: strings as they are, other values as their JSON text (null: none).</summary>
    /// <param name="claims">The object, e.g. a backend's "claims".</param>
    public static IReadOnlyDictionary<string, string> ClaimsFrom(JsonObject? claims) => Account.ReadClaims(claims);

    /// <summary>The account as it is.</summary>
    /// <param name="account">The verified account.</param>
    public static Verdict Accept(Account account) => new(account ?? throw new ArgumentNullException(nameof(account)), "", "", null);

    /// <summary>The credential is refused.</summary>
    /// <param name="code">One of <see cref="RejectCodes"/> (the client shows a translated text for it).</param>
    /// <param name="reason">For people: logs, the detail under the client's text.</param>
    /// <param name="details">More for the client, as JSON (may be null).</param>
    public static Verdict Reject(string code, string reason, JsonObject? details = null) => new(null, code, reason, details);
}

/// <summary>The codes of a refused connection (the handshake's Reject). The client shows a translated text for each (<see cref="MultiEngine.Auth.Describe"/>).</summary>
public static class RejectCodes
{
    /// <summary>The client and the server speak different protocol versions.</summary>
    public const string Version = "version";
    /// <summary>The client and the server were built from different game code.</summary>
    public const string Schema = "schema";
    /// <summary>No free slot.</summary>
    public const string ServerFull = "server_full";
    /// <summary>The server runs no map to join.</summary>
    public const string NoMap = "no_map";
    /// <summary>This server does not take this provider (details: {"accepted":[...]}).</summary>
    public const string ProviderNotAccepted = "provider_not_accepted";
    /// <summary>The credential is not valid.</summary>
    public const string AuthFailed = "auth_failed";
    /// <summary>The credential was valid, but has expired (or was used already): get a new one.</summary>
    public const string AuthExpired = "auth_expired";
    /// <summary>The provider's service did not answer (try again later).</summary>
    public const string AuthUnavailable = "auth_unavailable";
    /// <summary>The verification took too long.</summary>
    public const string AuthTimeout = "auth_timeout";
    /// <summary>The server has no sign-in set up (Project Settings → Auth, build profile).</summary>
    public const string AuthNotConfigured = "auth_not_configured";
    /// <summary>The account is banned.</summary>
    public const string Banned = "banned";
    /// <summary>The server takes only listed accounts.</summary>
    public const string NotWhitelisted = "not_whitelisted";
    /// <summary>A rule of the game (<see cref="IPlayerAdmission"/>) refused the player.</summary>
    public const string Rejected = "rejected";
    /// <summary>The account signed in again somewhere else.</summary>
    public const string DuplicateLogin = "duplicate_login";
    /// <summary>Removed from the game by the server or an admin.</summary>
    public const string Kicked = "kicked";
    /// <summary>Removed for malformed messages or for sending too much (RPCs or bytes over the server's limits).</summary>
    public const string Protocol = "protocol";
    /// <summary>The server is stopping.</summary>
    public const string Shutdown = "shutdown";
    /// <summary>The client's own: the connection ended before the server answered (nothing listens at the address, or
    /// the network does not reach it).</summary>
    public const string ServerUnreachable = "server_unreachable";

    /// <summary>Refusals another attempt with the same credential cannot fix without the player (sign in again, update the game).</summary>
    public static bool NeedsPlayer(string code) => code is AuthFailed or AuthExpired or ProviderNotAccepted or Banned or NotWhitelisted
        or Rejected or Version or Schema or AuthNotConfigured or ServerUnreachable;
}

/// <summary>A sign-in that failed on the client, with a code from <see cref="RejectCodes"/> (or a provider's own).</summary>
public sealed class AuthException : Exception
{
    /// <summary>A failure with a code and a message for people.</summary>
    /// <param name="code">A code from <see cref="RejectCodes"/>, or the provider's own ("invalid_password", "steam_not_running").</param>
    /// <param name="message">For people.</param>
    /// <param name="inner">The cause, if any.</param>
    public AuthException(string code, string message, Exception? inner = null) : base(message, inner) => Code = code;

    /// <summary>What went wrong, for code: a <see cref="RejectCodes"/> value or the provider's own.</summary>
    public string Code { get; }
}
