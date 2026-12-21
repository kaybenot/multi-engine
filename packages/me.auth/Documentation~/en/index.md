# Accounts and Sign-in

Who players are. The server verifies every player **in the handshake**, before they join any map, and game code gets `player.Account`: a stable `AccountId`, a display name, the provider that verified it and its claims. The server never takes a name the client sends.

Ways to sign in are **providers**, and several can work at once. The engine has:

| Provider | Package | For |
|---|---|---|
| `dev` | me.auth | play mode: every test client is "Player 1", "Player 2", ... at once, no login |
| `guest` | me.auth | a nickname and a random id of the device (LAN, co-op, "play without an account") |
| `session` | me.auth | reconnecting with the ticket the server gave at the last sign-in (always on) |
| `ticket` | me.auth.ticket | the engine's own accounts (the account service: email, password, confirming the email) |
| `oidc` | me.auth.oidc | OpenID Connect / JWT services: Supabase, Firebase, Auth0, Keycloak, Cognito, EOS Connect, Google, Apple |
| `webhook` | me.auth.webhook | your own backend (or PlayFab): the server asks a URL |
| `steam` | me.auth.steam | Steam accounts |
| your own | your package or scripts | a class that implements `IAuthProvider` |

The package is **off by default**: a project without it works as before (the server takes everyone, `player.Account` is null). Turn it on in Window → Package Manager; play mode then signs every test client in with a dev account, so nothing changes while you work, and game builds need a provider set up.

## Usage example

```csharp
// Scripts/Server/Profiles.cs: the player's data by account
public sealed class Profiles : ServerSystem
{
    public override async void OnPlayerConnected(Player player)
    {
        var account = player.Account!;                                   // verified in the handshake
        var profile = await Db.LoadOrCreateAsync<Profile>(account.AccountId);
        profile.Name = account.DisplayName;
        Log.Info($"{account.DisplayName} ({account.AccountId}, {account.Provider}) joined");
    }
}

// Scripts/Server/OnlyConfirmed.cs: a rule of the game about who may join
public sealed class OnlyConfirmed : IPlayerAdmission
{
    public Task<Admission> AdmitAsync(Account account, AdmissionContext context, CancellationToken cancel) =>
        Task.FromResult(account.Claim("email_verified") == "false"
            ? Admission.Deny("Confirm your email address first.")
            : Admission.Allow);
}

// Scripts/Client/LoginScreen.cs: the client's login screen (runs before it connects)
public sealed class LoginScreen : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Net.Self.IsValid) return;                                    // connected: no login screen
        if (Auth.State == AuthState.Failed) ShowError(Auth.LastError!.Text);
    }

    async void OnLogin(string email, string password)
    {
        var result = await Auth.LoginWithPasswordAsync(email, password);  // connects when it works
        if (!result.Succeeded) ShowError(result.Error!.Text);
    }
}
```

The sample **Login Screen** (Package Manager → me.auth → Samples) is a complete login screen made with me.ui.

## How it works

1. The client starts **offline**. It signs in silently when it can: a session ticket from its last connection, Steam, a stored refresh token. When it cannot, the game's code runs without a server and shows its login screen, which calls `Auth.LoginAsync` (or `LoginWithPasswordAsync`, `LoginWithTokenAsync`, `LoginAsGuestAsync`).
2. With a credential the client connects and sends it in the handshake (`Hello`).
3. The server checks it **without stopping**: the provider verifies it on a worker thread (a signature, a request to Steam or to a service), then come your `IAccountMapper`, the bans, the whitelist and limits, your `IPlayerAdmission` rules and the duplicate sign-in rule. Until then the server takes nothing else from that connection; after `authTimeout` (Project Settings → Network, 15 s) it gives up.
4. The client is let in (`Welcome` with the account and a session ticket) or refused (`Reject` with a code). `GlobalSystem.OnPlayerConnected` and then `ServerSystem.OnPlayerConnected` of the start map already see `player.Account`.

A refused client shows why (`Auth.LastError.Text`, in Polish or English: "This account is banned.", "Your sign-in has expired. Sign in again.") and stays on its login screen instead of reconnecting in a loop. So does a client whose server never answers (nothing at the address, a firewall): `server_unreachable`, "The server is not answering. Check its address and that it is running."

## Settings

Project Settings → Auth (`ProjectSettings/Auth.json`):

```json
{
  "gameId": "my-game",
  "editor": { "providers": ["dev"] },
  "build":  { "providers": ["steam", "ticket"], "allowDev": false, "allowGuest": false },
  "client": { "providers": ["session", "steam", "ticket"] },
  "dev": { "accounts": ["Ala", "Ola", "Ewa"] },
  "session": { "lifetime": 600, "key": "${GAME_SESSION_KEY}" },
  "admission": { "whitelist": [], "maxAccounts": 0, "duplicateLogin": "kick-old" },
  "verifyTimeout": 12,
  "providers": {
    "steam":  { "appId": 480, "webApiKey": "${STEAM_WEB_API_KEY}" },
    "ticket": { "serviceUrl": "https://accounts.example.com", "publicKey": "..." }
  }
}
```

| Setting | |
|---|---|
| `gameId` | the game's id: the audience tokens must be issued for (default: the product name, as a slug) |
| `editor` / `build` | the providers the server takes: in play mode / on game servers. Without settings play mode uses `dev` |
| `build.allowDev`, `build.allowGuest` | `dev` and `guest` let anyone claim any account: game servers refuse them unless allowed |
| `client.providers` | what the client tries silently, in order (default: `session`, then the server's) |
| `dev.accounts` | names of the dev accounts (`dev:1` is the first); default "Player 1", "Player 2", ... |
| `session.lifetime`, `session.key` | how long a session ticket lets a client reconnect (s), and the key that servers sharing players share (without one every server process has its own) |
| `admission.whitelist` | only these account ids may join (empty: everyone) |
| `admission.maxAccounts` | at most this many players (0: Network → max clients only) |
| `admission.duplicateLogin` | the same account again: `kick-old` (default), `reject-new`, `allow` |
| `verifyTimeout` | seconds a provider may take (less than Network → auth timeout) |
| `providers.<id>` | each provider's own settings (see its package) |

`${NAME}` in any text of `providers` and in `session.key` is the environment variable NAME: keys and secrets stay out of the project (and git). Settings a provider marks as server-only (API keys, secrets) are left out of client builds.

The dedicated server's command line overrides the build profile: `--auth-providers steam,ticket` (or the environment variable `ME_AUTH_PROVIDERS`), `--allow-dev`, `--allow-guest`.

## The server

- `player.Account` (`Account?`): `AccountId` ("steam:7656...", "oidc:https://issuer|sub", "me:&lt;guid&gt;", "guest:...", "dev:1"), `DisplayName` (may change between sessions: never a key), `Provider`, `Claims`, `Claim(name)`, `LocalId` (the id without its prefix). On the server it is there for every player, also in `OnPlayerDisconnected`; on a client only for itself (`Net.Self.Account`).
- `IPlayerAdmission`: a class of the game (any number, `Order` sorts them) that may refuse a player: `Admission.Deny(reason, code)`. Runs off the server's thread; `Db` works, the World does not.
- `IAccountMapper`: one game account with several ways to sign in (Steam on PC, the engine's accounts on the web). Maps the provider's account to the game's; a table `account_links (provider account → game account)` in the game's database is the usual way.
- `AuthServer.Bans`: `Add(accountId, reason, duration)`, `Remove`, `Find`, `All`. Banning kicks the account where it plays. Kept in `Saved/Auth/bans.json` (next to the server in builds); a class of the game that implements `IBanStore` keeps them elsewhere (the database, shared by every server).
- `AuthServer.PlayerAuthenticated`: an event when a player was verified, before they join (on a worker thread).
- The admin channel and the server's console: `sessions` (who plays as which account), `ban <account | player> [duration] [reason]`, `unban <account>`, `bans`.

## The client

- `Auth.State` (`SignedOut`, `SigningIn`, `SignedIn`, `Failed`), `Auth.Version` (grows with every change: redraw the login screen), `Auth.Account`, `Auth.LastError` (`Code`, `Message`, `Text` for the player), `Auth.PendingName`.
- `Auth.LoginAsync(provider, parameters)`: ends when the server took the client or refused it. `LoginWithPasswordAsync`, `LoginWithTokenAsync` (a token from a service's SDK), `LoginAsGuestAsync`.
- `Auth.LogoutAsync()`: forgets stored tokens and disconnects; the client starts again offline.
- `Auth.Providers`, `Auth.HasProvider(id)`: which buttons to show.
- While the client is offline its game code runs (`OnTick`, the UI) but `Net.Self` is invalid; messages sent then go out once it is connected.

Refresh tokens and a guest's device id are kept **encrypted**, never in Prefs: DPAPI on Windows (only this Windows account on this machine can read them); on Linux and macOS AES-GCM with a key in a file only the user can read (it protects against leaked files, not against programs of the same user; the system keyring is the stronger option to add). Builds keep them in the user's folder of the game (`%APPDATA%\Company\Game\Auth`, `--user-data` moves it), play mode in `Saved/Auth/Client<n>`.

## Which provider for me

| Your game | Providers | What to do |
|---|---|---|
| On Steam | `steam` | [me.auth.steam](package:me.auth.steam): the Steamworks SDK path, the app id, a publisher Web API key on the server. No login screen: players are signed in by Steam. |
| Uses a backend service (Supabase, Firebase, Auth0, Keycloak, Cognito, EOS, PlayFab) | `oidc` (or `webhook` for PlayFab) | [me.auth.oidc](package:me.auth.oidc) with a preset; the client signs in with an email and a password, in the browser, or passes the token of the service's SDK. |
| Its own accounts on its own website | `ticket` | Run `templates/services/AccountService` (registration, confirming emails, password resets) and [me.auth.ticket](package:me.auth.ticket) with its public key. The **Login Screen** sample is a ready screen for it. |
| A studio backend that already knows its players | `webhook` | [me.auth.webhook](package:me.auth.webhook): the server asks your URL. |
| LAN, co-op, a jam | `guest` | Allow guests in the build profile (`allowGuest` or `--allow-guest`). Anyone can claim any guest account. |
| Several stores and platforms | several at once | E.g. `steam` + `ticket`: the client tries Steam silently, the login screen offers the rest. One game account for several ways to sign in: an `IAccountMapper` with a table of linked accounts. |

Whatever the provider, game code is the same: `player.Account.AccountId` is the key of the player's data.

## Game builds

The client of a game build gets Project Settings → Auth **without** the server's secrets: each provider's server-only settings (API keys, webhook secrets, `jwtSecret`) and the session key are left out, and the build's log says which files providers added (the Steam library next to the client). The server gets the settings as they are (secrets there should be `${NAME}` anyway).

The editor's **Project Settings → Auth** page sets everything above: the providers per profile (checkboxes of the providers the enabled packages have), the client's order, dev accounts, session tickets, admission, and each provider's settings as JSON (with the `${NAME}` variables this machine does not have). For the engine's own accounts it makes a key pair: the public key goes into the settings, the private one is shown once for the account service.

While a server runs, **Window → Server → Instances** shows every player's account and bans them.

## Your own provider

A class that implements `IAuthProvider`, in a package or in the game's scripts (Shared: both sides use it):

```csharp
public sealed class StudioAuth : IAuthProvider
{
    public string Id => "studio";
    public IReadOnlyCollection<string> ServerOnlySettings => ["apiKey"];

    // The client: the credential (null: the player has to sign in first; context.Interactive says whether they asked).
    public Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel) =>
        Task.FromResult(context.Parameter("token") is { } token ? Credential.FromText(token) : null);

    // The server: who sent it.
    public async Task<Verdict> VerifyAsync(VerifyContext context, CancellationToken cancel)
    {
        var url = AuthHttp.RequireHttps(context.Settings.Require("url"), "url");
        using var answer = await context.Http.GetAsync($"{url}/me?token={Uri.EscapeDataString(context.CredentialText)}", cancel);
        if (!answer.IsSuccessStatusCode) return Verdict.Reject(RejectCodes.AuthFailed, "unknown token");
        var user = await answer.Content.ReadFromJsonAsync<StudioUser>(cancel);
        return Verdict.Accept("studio:" + user!.Id, user.Name);
    }
}
```

Put it in `editor.providers` / `build.providers` and its settings in `providers.studio`. The engine never trusts the client: whatever the account is must be proven by the credential. Use `context.Replay.TryUse(id, expires)` for one-time ids, and `AuthHttp.RequireHttps` for every URL that carries secrets.

## Security

- Credentials travel over the game's connection (ENet), which is **encrypted** (Project Settings → Network → Security; a client that has the server's key in `client.json` also checks it talks to the right server, see [UDP transport](package:me.net.enet)). They are also short-lived and checked once (tickets of the account service: 5 minutes and a one-time id; session tickets: one use; Steam tickets: one session), bound to the game (`gameId`), and refresh tokens and passwords never go to the game server.
- The server limits connections that have not signed in yet (Network → max pending connections) and how long they may take (hello / auth timeout); a credential has at most 16 KiB.
- `dev` and `guest` are refused by game servers unless allowed; the server's log says so when they are allowed.
