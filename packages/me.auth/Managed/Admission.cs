namespace MultiEngine.Authentication;

/// <summary>
/// A rule of the game about who may join, checked after the account is verified and before the
/// player enters a map: bans of the game's own, whitelists, reserved slots, a minimum client version,
/// accounts that must confirm their email first. Every non-abstract class that implements it (the
/// game's server scripts, packages) is created once and asked for every player, in the order of
/// <see cref="Order"/>; the first refusal wins.
/// </summary>
/// <remarks>Runs off the server's thread (it may wait for the database): do not touch the World. <c>Db</c> works.</remarks>
/// <example>
/// <code>
/// // Scripts/Server/OnlyConfirmed.cs: the engine's own accounts must confirm their email first
/// public sealed class OnlyConfirmed : IPlayerAdmission
/// {
///     public Task&lt;Admission&gt; AdmitAsync(Account account, AdmissionContext context, CancellationToken cancel) =&gt;
///         Task.FromResult(account.Claim("email_verified") == "false"
///             ? Admission.Deny("Confirm your email address first (we sent you a link).")
///             : Admission.Allow);
/// }
/// </code>
/// </example>
public interface IPlayerAdmission
{
    /// <summary>Lower runs first (default 0).</summary>
    int Order => 0;

    /// <summary>Whether this account may join now.</summary>
    /// <param name="account">The verified account.</param>
    /// <param name="context">The connection and the server.</param>
    /// <param name="cancel">Cancelled when the player leaves or the handshake times out.</param>
    Task<Admission> AdmitAsync(Account account, AdmissionContext context, CancellationToken cancel);
}

/// <summary>The answer of an <see cref="IPlayerAdmission"/>.</summary>
public readonly record struct Admission
{
    /// <summary>True: the next rule decides (or the player joins).</summary>
    public bool Allowed { get; private init; }
    /// <summary>The Reject code when refused (<see cref="RejectCodes.Rejected"/> unless given).</summary>
    public string Code { get; private init; }
    /// <summary>Why, for the player.</summary>
    public string Reason { get; private init; }

    /// <summary>This rule lets the player in.</summary>
    public static Admission Allow => new() { Allowed = true, Code = "", Reason = "" };

    /// <summary>This rule refuses the player.</summary>
    /// <param name="reason">Shown to the player.</param>
    /// <param name="code">A code from <see cref="RejectCodes"/> (default "rejected": the game's rule).</param>
    public static Admission Deny(string reason, string code = RejectCodes.Rejected) => new() { Allowed = false, Code = code, Reason = reason };
}

/// <summary>What an <see cref="IPlayerAdmission"/> knows about the connection.</summary>
public sealed class AdmissionContext
{
    internal AdmissionContext(Player player, string provider, int playersOnline, AuthGame game)
    {
        Player = player;
        Provider = provider;
        PlayersOnline = playersOnline;
        Game = game;
    }

    /// <summary>The connection (it has no entity and is in no map yet).</summary>
    public Player Player { get; }
    /// <summary>The provider the client signed in with this time ("session" when it reconnected with a session ticket).</summary>
    public string Provider { get; }
    /// <summary>Players already playing on this server.</summary>
    public int PlayersOnline { get; }
    /// <summary>The game (its id, build or play mode).</summary>
    public AuthGame Game { get; }
}

/// <summary>
/// Turns the account a provider verified into the game's account: one game account with several
/// ways to sign in (Steam on PC, the engine's accounts on the web). Runs after the provider, before
/// bans and admission rules. At most one in a game (the first found is used).
/// </summary>
/// <example>
/// <code>
/// // Scripts/Server/LinkedAccounts.cs: "account_links" maps provider accounts to game accounts.
/// [Persistent("account_links")]
/// public sealed class AccountLink { [Key] public string ProviderAccount = ""; [Indexed] public string GameAccount = ""; }
///
/// public sealed class LinkedAccounts : IAccountMapper
/// {
///     public async Task&lt;Account&gt; MapAsync(Account verified, CancellationToken cancel)
///     {
///         var link = await Db.LoadAsync&lt;AccountLink&gt;(verified.AccountId);
///         return link is null ? verified : new Account(link.GameAccount, verified.DisplayName, verified.Provider, verified.Claims);
///     }
/// }
/// </code>
/// </example>
public interface IAccountMapper
{
    /// <summary>The game's account for a verified one (return it unchanged when it is not linked).</summary>
    /// <param name="verified">What the provider verified.</param>
    /// <param name="cancel">Cancelled when the player leaves or the handshake times out.</param>
    Task<Account> MapAsync(Account verified, CancellationToken cancel);
}
