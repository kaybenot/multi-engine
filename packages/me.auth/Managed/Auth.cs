using System.Collections.Concurrent;
using System.Globalization;
using System.Text.Json.Nodes;
using MultiEngine.Authentication;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>Where a client's sign-in is.</summary>
public enum AuthState
{
    /// <summary>Not signed in: the game shows its login screen (or the client is starting).</summary>
    SignedOut,
    /// <summary>Getting a credential or waiting for the server's answer.</summary>
    SigningIn,
    /// <summary>The server took the client: <see cref="Auth.Account"/> is set.</summary>
    SignedIn,
    /// <summary>The last attempt failed: <see cref="Auth.LastError"/> says why.</summary>
    Failed,
}

/// <summary>Why a sign-in failed.</summary>
/// <param name="Code">A code from <see cref="RejectCodes"/> or a provider's own ("invalid_password", "steam_not_running").</param>
/// <param name="Message">The detail for people (in English, from the server or the provider).</param>
/// <param name="Details">More from the server as JSON (e.g. {"accepted":["steam"]}), or null.</param>
public sealed record AuthError(string Code, string Message, JsonObject? Details = null)
{
    /// <summary>A translated sentence for the player (<see cref="Auth.Describe"/>), followed by the detail when there is one.</summary>
    public string Text => Auth.Describe(Code) is var text && Message.Length > 0 && !text.Contains(Message, StringComparison.Ordinal) ? $"{text} ({Message})" : Auth.Describe(Code);
}

/// <summary>The end of <see cref="Auth.LoginAsync"/>: the account the server took, or why not.</summary>
public sealed record LoginResult(bool Succeeded, Account? Account, AuthError? Error)
{
    internal static LoginResult Success(Account account) => new(true, account, null);
    internal static LoginResult Failure(AuthError error) => new(false, null, error);
}

/// <summary>
/// The client's sign-in (package me.auth): the game's login screen uses it. A client starts offline and
/// signs in silently when it can (a session ticket from the last connection, Steam, a stored refresh
/// token); when it cannot, the game's code runs without a server and shows its login screen, which
/// calls <see cref="LoginAsync"/>. The client connects as soon as there is a credential.
/// </summary>
/// <remarks>
/// <para>Play mode signs every test client in at once with a dev account ("Player 1", ...): no login
/// screen. In play mode each test client has its own sign-in; use these members from that client's
/// systems.</para>
/// <para>Which providers the client tries, in order: Project Settings → Auth → Client.</para>
/// </remarks>
/// <example>
/// <code>
/// public sealed class LoginScreen : ClientSystem
/// {
///     public override void OnTick(float dt)
///     {
///         if (Net.Self.IsValid) return;                          // connected: no login screen
///         ShowLogin(Auth.State == AuthState.Failed ? Auth.LastError?.Text : null);
///     }
///
///     async void OnLoginClicked(string email, string password)
///     {
///         var result = await Auth.LoginWithPasswordAsync(email, password);
///         if (!result.Succeeded) ShowLogin(result.Error!.Text);   // connected otherwise
///     }
///
///     async void OnSteamClicked() =&gt; await Auth.LoginAsync("steam");
/// }
/// </code>
/// </example>
public static class Auth
{
    private static readonly ConcurrentDictionary<int, ClientAuth> s_clients = new();

    internal static ClientAuth Client(int index) =>
        s_clients.GetOrAdd(index, i => new ClientAuth(i, AuthConfig.ForThisProcess, SecureStore.ForClient(i)));

    internal static void ResetClients() => s_clients.Clear();

    private static ClientAuth Current => Client(WorldContext.Current is ClientContext c ? c.Index : 0);

    /// <summary>Where this client's sign-in is.</summary>
    public static AuthState State => Current.State;

    /// <summary>Grows with every change of <see cref="State"/>: redraw the login screen when it changes.</summary>
    public static int Version => Current.Version;

    /// <summary>The account the server took this client as (null until then).</summary>
    public static Account? Account => Current.Account;

    /// <summary>Why the last attempt failed (null after a success).</summary>
    public static AuthError? LastError => Current.LastError;

    /// <summary>What the player has to do outside the game while signing in (a device code to type on a website), or null.</summary>
    public static AuthPrompt? Prompt => Current.Prompt;

    /// <summary>The name the client knows while it connects (from the credential), or null.</summary>
    public static string? PendingName => Current.PendingName;

    /// <summary>The providers this client tries, in order (Project Settings → Auth → Client), without "session".</summary>
    public static IReadOnlyList<string> Providers => AuthConfig.ForThisProcess().ClientProviders.Where(p => p != "session").ToList();

    /// <summary>A provider's settings as this process sees them (Project Settings → Auth → providers.&lt;id&gt;; client builds: without server-only ones).</summary>
    /// <param name="provider">The provider id.</param>
    public static ProviderSettings Settings(string provider) => AuthConfig.ForThisProcess().SettingsOf(provider);

    /// <summary>True when a provider is set up for this client and its package is there.</summary>
    /// <param name="provider">"steam", "ticket", "oidc", "guest", ...</param>
    public static bool HasProvider(string provider) => AuthRegistry.Provider(provider) is not null &&
                                                        AuthConfig.ForThisProcess().ClientProviders.Contains(provider);

    /// <summary>
    /// Signs in (the login screen): gets a credential from the provider (it may ask for parameters, open a
    /// browser, talk to Steam) and connects with it. Ends when the server took the client or refused it.
    /// </summary>
    /// <param name="provider">The provider; null: the first of <see cref="Providers"/>.</param>
    /// <param name="parameters">What the provider needs: "email" + "password" (ticket), "token" (oidc / webhook pass-through), "name" (guest).</param>
    /// <param name="cancel">Stops waiting (the browser login of oidc, for example).</param>
    public static Task<LoginResult> LoginAsync(string? provider = null, IReadOnlyDictionary<string, string>? parameters = null, CancellationToken cancel = default) =>
        Current.LoginAsync(provider, parameters ?? new Dictionary<string, string>(), cancel);

    /// <summary>Signs in with an email and a password (the engine's account service: provider "ticket").</summary>
    /// <param name="email">The email.</param>
    /// <param name="password">The password (sent only to the account service over HTTPS, never to the game server).</param>
    /// <param name="cancel">Stops waiting.</param>
    public static Task<LoginResult> LoginWithPasswordAsync(string email, string password, CancellationToken cancel = default) =>
        LoginAsync("ticket", new Dictionary<string, string> { ["email"] = email, ["password"] = password }, cancel);

    /// <summary>Signs in with a token the game got itself (an SDK of a service: Firebase, PlayFab, EOS...).</summary>
    /// <param name="provider">"oidc", "webhook" or a provider of the game's.</param>
    /// <param name="token">The token as the service gave it.</param>
    /// <param name="cancel">Stops waiting.</param>
    public static Task<LoginResult> LoginWithTokenAsync(string provider, string token, CancellationToken cancel = default) =>
        LoginAsync(provider, new Dictionary<string, string> { ["token"] = token }, cancel);

    /// <summary>Plays as a guest with a nickname (provider "guest").</summary>
    /// <param name="name">The nickname.</param>
    /// <param name="cancel">Stops waiting.</param>
    public static Task<LoginResult> LoginAsGuestAsync(string name, CancellationToken cancel = default) =>
        LoginAsync("guest", new Dictionary<string, string> { ["name"] = name }, cancel);

    /// <summary>
    /// Signs out: forgets stored tokens (refresh tokens, the session ticket) so the next start asks again.
    /// When the client is connected it is disconnected (it comes back offline, to the login screen).
    /// </summary>
    public static async Task LogoutAsync()
    {
        var context = WorldContext.Current as ClientContext;
        await Current.LogoutAsync();
        context?.Net.Disconnect();
    }

    /// <summary>A sentence for the player about a code (<see cref="RejectCodes"/>), in Polish or English by the system's language.</summary>
    /// <param name="code">The code.</param>
    public static string Describe(string code) => AuthMessages.Describe(code, CultureInfo.CurrentUICulture);
}

/// <summary>
/// The server's side of sign-in (package me.auth): who is playing as which account, bans. Players'
/// accounts themselves are <see cref="Player.Account"/>.
/// </summary>
public static class AuthServer
{
    private static BanList? s_bans;

    /// <summary>
    /// A player was verified and is about to join (before any map, before
    /// <see cref="GlobalSystem.OnPlayerConnected"/>). Raised on a worker thread: do not touch the World;
    /// the place for game code is <see cref="GlobalSystem.OnPlayerConnected"/>, where <see cref="Player.Account"/> is set.
    /// </summary>
    public static event Action<Player, Account>? PlayerAuthenticated;

    /// <summary>The bans (Saved/Auth/bans.json, or the game's <see cref="IBanStore"/>). Banning kicks the account where it plays.</summary>
    public static BanList Bans => s_bans ??= new BanList(AuthRegistry.Current.BanStore ?? new FileBanStore(FileBanStore.DefaultFile));

    /// <summary>The providers this server takes (empty before the server started).</summary>
    public static IReadOnlyList<string> AcceptedProviders => AuthPackage.Servers.Values.LastOrDefault()?.Accepted ?? Array.Empty<string>();

    internal static void ResetBans() => s_bans = null;

    internal static void RaiseAuthenticated(Player player, Account account)
    {
        try { PlayerAuthenticated?.Invoke(player, account); }
        catch (Exception ex) { Log.Error($"auth: AuthServer.PlayerAuthenticated: {ex}"); }
    }
}
