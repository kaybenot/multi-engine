# Player accounts, login and authentication

Design note. It describes the starting state, the architecture, the handshake format, the flows for
each kind of login, the threat model, the stages (each one = a separate commit that builds with
`build.bat` and passes `build.bat test`) and the decisions made along the way.

The status of the stages is kept up to date in the [Progress](#progress) section.

---

## 1. Starting state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| Handshake | Once the transport connects, the client sends `Hello(version u32, schemaHash u64)`, the server answers `Welcome(clientId, tickRate)` or `Reject(reason)` and disconnects. Before `Welcome` the server accepts no other messages (`Connection::welcomed`). Protocol version: `proto::kVersion = 3`. | `packages/me.netcode/include/me/replication/Protocol.h`, `ServerHost.cpp`, `ClientHost.cpp` |
| Player | `Player(uint Id)`: only a connection number. No account, name or provider. | `managed/Engine.Managed/Core/Types.cs` |
| In-game account | The `me.database` example takes the account name from a `Login(FixedString64)` RPC sent by the client: the server trusts the client. | `packages/me.database/Documentation~/*/index.md` |
| Transport | ENet (UDP) without encryption; in play mode an in-memory network (`LoopbackNetwork`). | `me.net.enet`, `me.netcode/LoopbackTransport` |
| HTTP | `HttpServer` (no TLS) and a simple `httpRequest` client: only for the admin channel and MCP. | `me/net/HttpServer.h` |
| Game client | `runtime/client/main.cpp` connects right after startup and retries every 3 s. C# game code (`ClientSystem`) gets `OnStart` when the client world is created, but `OnTick` only after `Welcome`. | `runtime/client/main.cpp`, `ClientHost::update` |
| Process game code | `GlobalSystem` (C#) gets the player after the handshake, before entering a map (`IProcessListener::onClientConnected`). | `ServerHost.h` |
| C++ ↔ C# bridge | `NativeApi` (C# calls C++, version 12, checked at startup) and `ManagedExports` (C++ calls C#). `packageRequest(package, json)`: a general JSON channel to a package's C# part, from any thread. | `packages/me.scripting.dotnet/include/me/scripting/NativeApi.h`, `Bootstrap.cs` |
| Settings | `ProjectSettings/<Section>.json`, in C# `EngineEnvironment.Section(...)`; `editor` / `build` profiles, `${VARIABLE}`, command-line overrides (`--db`): the pattern from `me.database`. | `DatabaseConfig.cs` |
| Admin channel | HTTP + the server console: `status`, `transfer_player`, `kick`, …; the editor's MCP tools in the same format. | `ServerAdmin.cpp`, `editor/` |
| Third-party SDKs | Steam Audio is downloaded by CMake (its Apache-2.0 license allows it). The Steamworks SDK requires logging in at partner.steamgames.com: it cannot be downloaded automatically or bundled. | `me.audio.steamaudio/CMakeLists.txt` |

### Things in the code that change the plan from the task

1. **A protocol version already exists** (`proto::kVersion`), so I bump it (3 → 4) rather than add one.
2. **Client game code does not run before `Welcome`.** The login screen has to work before the client connects to the server,
   so `ClientHost` gets an *offline* phase (see 2.3). Decision confirmed by the user: login happens
   **before** connecting, and the server does not hold slots for people sitting on the login screen.
3. **.NET 8 has no Ed25519.** The engine's tickets are **ES256** JWTs (ECDSA P-256): built into .NET on every
   platform and supported by JWT libraries in every language. Decision confirmed by the user.
4. **Cryptography, HTTPS and JSON are in .NET, not in C++** (C++ has no TLS or cryptography library).
   So all verification happens in C# (the `me.auth` package), and C++ (`me.netcode`) only knows connection states,
   the message format and the verifier interface. It also means providers are written in C#, including in users'
   packages, without building native code.
5. **Steam without the SDK in the repository:** the client calls the flat API of `steam_api64.dll` / `libsteam_api.so` through P/Invoke
   (the same as Steamworks.NET / Facepunch.Steamworks do). The `me.auth.steam` package builds without the SDK;
   the Steam library is looked up at runtime (next to the game or in `steamworks.sdk` from the settings), and its absence gives
   a clear error. The server verifies through the Steam Web API (HTTPS, no SDK).
6. **The login sample is in `me.auth`, not in `me.ui`.** It uses `MultiEngine.Auth` types; a sample in `me.ui`
   would not compile in a project without `me.auth`. The `me.auth` sample uses `me.ui` (a package dependency).
7. **`me.auth` is not enabled by default** (`enabledByDefault: false`). A server without a verifier works as today
   (accepts everyone, `player.Account` = null), so existing projects, samples and builds change nothing.
   Once enabled in the Package Manager, play mode uses the `dev` provider, and a build requires a configured provider.

---

## 2. Architecture

```
 CLIENT (game process or a test client in play mode)
 ┌───────────────────────────────────────────────────────────────────────────┐
 │ C#: MultiEngine.Auth (me.auth)                                            │
 │   Auth.LoginAsync(...)  ── IAuthProvider.Client (dev, guest, ticket,      │
 │   Auth.State/Account        oidc, steam, webhook, user packages)          │
 │   SecureStore (DPAPI / 0600 file)  ←  refresh token, session ticket       │
 │                   ▲ poll "client.poll" / welcome, rejected events         │
 ├───────────────────┼───────────────────────────────────────────────────────┤
 │ C++: ClientHost   │ ICredentialSource                                     │
 │   Offline ─► Connecting ─► Authenticating ─► Connected ─► Closed          │
 │   (game code runs)        Hello(provider, credential)                     │
 └───────────────────────────────┬───────────────────────────────────────────┘
                                 │ ENet / memory
 SERVER                          ▼
 ┌───────────────────────────────────────────────────────────────────────────┐
 │ C++: ServerHost — connection: WaitingHello ─► Verifying ─► Welcomed       │
 │   timeouts, nothing but Hello until Welcome, account on the connection,   │
 │   IServerAuthenticator::begin(...)  ◄── completeAuth(...) (any thread,    │
 │                                         queue, drained in tick())         │
 ├───────────────────┬───────────────────────────────────────────────────────┤
 │ C#: me.auth       ▼ "server.begin" (packageRequest, returns at once)      │
 │   AuthServer: provider.VerifyAsync ─► account mapping ─► bans ─►          │
 │   IPlayerAdmission (game) ─► NativeApi.processAuthComplete                │
 │   session ticket (HMAC) for reconnects                                    │
 └───────────────────────────────────────────────────────────────────────────┘
```

### 2.1 Packages

| Package | Contexts | Contents |
|---|---|---|
| `me.auth` | server, client, editor | The C# core (`MultiEngine.Auth`): the provider abstraction, configuration, the server pipeline (verification → bans → game hooks), the client API (`Auth`), a secure store, session tickets, the `dev`, `guest`, `session` providers. Editor (C++): Project Settings → Auth, the Players window (accounts). A login sample. |
| `me.auth.ticket` | server, client | Engine tickets: ES256 JWTs with a public key in the settings; the client gets a ticket from the account service (`/api/login`, `/api/refresh`). A tool for generating a key pair. |
| `me.auth.oidc` | server, client | A JWT/OIDC verifier (discovery, JWKS with caching and rotation, RS/PS/ES), presets (Supabase, Firebase, Auth0, Keycloak, Cognito, EOS Connect, Google, Apple). Client: Authorization Code + PKCE in the system browser with a redirect to loopback, device code flow, pass-through. |
| `me.auth.webhook` | server, client | The server sends the credential to a URL (HTTPS) and gets a decision + AccountId. Client: pass-through (the game supplies the bytes). |
| `me.auth.steam` | server, client | Client: `GetAuthTicketForWebApi` through P/Invoke of the flat Steam API. Server: `ISteamUserAuth/AuthenticateUserTicket` (Web API), ownership / VAC / publisher ban in claims. |
| `templates/services/AccountService` | — | An account service (ASP.NET Core minimal API) to copy and host: registration, login, refresh, emails, password reset, issuing ES256 tickets. A sample website. |

Provider packages depend on `me.auth`. A provider is a C# class implementing `IAuthProvider` (see 2.4),
found among the types of packages and of the game (`ManagedPackage.OnTypesLoaded`), so a user package adds
a provider without changes to the core.

### 2.2 Protocol (version 4)

Client → server (reliable):
```
Hello      u32 version, u64 schemaHash, string provider, blob credential (≤ 16 KiB)
```
Server → client (reliable):
```
Welcome    varuint clientId, varuint tickRate, string accountId, string displayName,
           blob sessionTicket (may be empty)
Reject     string code, string reason, string details (JSON, e.g. {"accepted":["steam","ticket"]})
```

* An empty `provider` = a client without a provider (a project without `me.auth`). A server without a verifier accepts everyone
  (as today); a server with a verifier rejects an empty provider with the code `provider_not_accepted` and a list of providers.
* Reject codes (constant, for translation in the UI): `version`, `schema`, `server_full`, `no_map`, `provider_not_accepted`,
  `auth_failed`, `auth_expired`, `auth_unavailable`, `auth_timeout`, `auth_not_configured`, `banned`,
  `not_whitelisted`, `rejected` (game hook), `duplicate_login`, `kicked`, `shutdown`. `reason` is text for a human
  (in English or from `IPlayerAdmission`); the client shows the translated text of the code, with `reason` as detail.
* `Reject` is also used for a kick after `Welcome` (code `kicked`), so the old `kick(client, reason)` gives `kicked`.
* Connection states on the server: `WaitingHello` (limit `ServerSettings::helloTimeout`, default 10 s: the client
  connects only once it has a credential ready), `Verifying` (limit `authTimeout`, default 15 s), `Welcomed`.
  Until `Welcome` the server rejects everything except `Hello`; a second `Hello` during verification disconnects.
  There can be at most `maxPendingConnections` (default 64) connections without `Welcome`; the rest are disconnected at once.
* Verification never blocks the tick: `IServerAuthenticator::begin` returns at once, and the result arrives through
  `ServerHost::completeAuth` from any thread (a queue under a mutex), drained at the start of `tick()`.
  A disconnect during verification → `IServerAuthenticator::cancel`, and a late result is ignored
  (the connection has a `ClientId` that is never reused).

### 2.3 Client: offline phase and credential source

`ClientHost` gets a second constructor with a **transport factory** (`std::function<unique_ptr<ITransport>(string*)>`)
and an optional **credential source** (`ICredentialSource`, from `IGameModule::createCredentialSource`):

```
Offline ──(source: Ready)──► Connecting ──(transport Connected)──► Authenticating ──Welcome──► Connected
   ▲ game code runs (OnTick, package systems, UI)                        │ Reject
   └── source: NeedsUser (login screen)                                  ▼
                                                                       Closed (code, reason)
```

* Without a source (a project without `me.auth`) the client connects at once and sends an empty provider: behaviour as today.
* In the `Offline` phase game code runs (`OnTick`, the packages' native systems: UI, audio), but not the network: `Net.Self` is
  `None`, and sent RPCs wait in a queue and go out after `Welcome` (as RPCs sent from `OnStart` do today). Game code does not run
  in `Connecting`/`Authenticating` (as today before `Welcome`).
* The credential source is asked every frame in the `Offline` phase (`Pending`: e.g. a request to a service, `NeedsUser`: the login
  screen, `Ready`, `None`: no authentication). A client made with a ready transport (tests, the old constructor)
  asks only after the transport connects and sends `Hello` once the credential is ready (the server's `helloTimeout` limit).
* `ClientHost::phase()`, `rejectCode()`, `rejectReason()`: for the client loop and for C#.
* After `Closed`, the client loop (`runtime/client/main.cpp`) recreates the client after 3 s (as today). After an authentication
  refusal `me.auth` invalidates the session, so the new client stays `Offline` with the login screen and the error,
  instead of reconnecting in a loop.
* Play mode: the transport factory records which test client is which link (today it assumes an order).

### 2.4 C#: provider, account, API

```csharp
public interface IAuthProvider
{
    string Id { get; }                       // "dev", "steam", "oidc", "ticket", "webhook", "guest", "session", custom
    // server: credential → account or refusal (never blocks: async)
    Task<AuthResult> VerifyAsync(AuthRequest request, CancellationToken cancel);
    // client: obtain a credential (null = interactive login needed)
    Task<Credential?> AcquireAsync(AuthClientContext context, CancellationToken cancel);
}
```
* A provider's configuration is a JSON object from `ProjectSettings/Auth.json` (`providers.<id>`), with `${VARIABLE}`.
* `Account` (in `Engine.Managed`, because `Player` is there): `AccountId` (`<provider>:<id>`, e.g. `steam:76561198…`,
  `oidc:https://issuer|sub`, `me:<guid>`, `guest:<id>`, `dev:1`), `DisplayName`, `Provider`, `Claims`
  (`IReadOnlyDictionary<string,string>`), `AuthenticatedAt`. The source of truth is C++ (`ServerHost` keeps the account
  on the connection: the admin channel and the editor see it); C# reads it through `NativeApi.processAccount`.
* `player.Account` (`Account?`): on the server, the player's account (null when the project does not have `me.auth`).
* Server, game: `IPlayerAdmission`, a game class with `Task<Admission> AdmitAsync(Account, AdmissionContext)`
  (custom bans, whitelist, slot limit, client version). Built in: a ban list (`Auth.Bans`, the file
  `Saved/Auth/bans.json`, a replaceable `IBanStore`), a whitelist and an account limit from the settings, `duplicateLogin`
  (`kick-old` / `reject-new` / `allow`).
* Event: `GlobalSystem.OnPlayerConnected` gets the player already with an account (handshake = authentication);
  additionally `AuthServer.Authenticated` (a .NET event, server thread), before entering a map.
* Account linking (a later stage, designed): a table `account_links (provider_account_id PK, account_id,
  linked_at)` in the game database; an `IAccountLinker` in the pipeline after verification replaces the `AccountId` with the game account.
  The core already has a point in the pipeline for it (`IAccountMapper`), identity by default.
* Client: `Auth.LoginAsync(provider?, AuthLoginOptions?)`, `Auth.LoginWithPasswordAsync(email, password)`
  (for `ticket`), `Auth.LogoutAsync()`, `Auth.State` (`SignedOut`, `SigningIn`, `SignedIn`, `Failed`),
  `Auth.Account`, `Auth.LastError` (code + text), `Auth.StateChanged`. In play mode the state is per test client.
  Token refresh: providers with a refresh token refresh in `AcquireAsync`.
* Secure store (`SecureStore`): Windows: DPAPI (`CryptProtectData`, user scope, P/Invoke
  `crypt32`); Linux/macOS: a file in the user data folder with `0600` permissions, encrypted with a key from a `0600`
  file next to it (protection against accidental leaks, not against a process of the same user), described
  in the documentation as a fallback. Never in `Prefs`.

### 2.5 Settings (`ProjectSettings/Auth.json`)

```json
{
  "editor": { "providers": ["dev"] },
  "build":  { "providers": ["steam", "ticket"], "allowDev": false, "allowGuest": false },
  "dev": { "accounts": ["Player 1", "Player 2", "Player 3", "Player 4"] },
  "session": { "lifetime": 600, "key": "${GAME_SESSION_KEY}" },
  "admission": { "whitelist": [], "maxAccounts": 0, "duplicateLogin": "kick-old" },
  "client": { "providers": ["session", "steam", "ticket"], "autoLogin": true },
  "providers": {
    "steam":  { "appId": 480, "webApiKey": "${STEAM_WEB_API_KEY}", "identity": "multi-engine" },
    "ticket": { "issuer": "https://accounts.example.com", "audience": "my-game", "publicKey": "-----BEGIN PUBLIC KEY-----…",
                "serviceUrl": "https://accounts.example.com" },
    "oidc":   { "preset": "supabase", "issuer": "https://xyz.supabase.co/auth/v1", "audience": "authenticated" }
  }
}
```
* `editor` = play mode, `build` = the dedicated server and the build's client (the client reads only what is not secret).
* Server: `--auth-providers steam,ticket`, `--allow-dev`, `ME_AUTH_PROVIDERS` override the build profile;
  `${VARIABLE}` in any provider text.
* `dev` in a build: rejected with the code `provider_not_accepted`, unless `allowDev` / `--allow-dev`.
* Secrets (the Steam Web API key, the webhook secret, the session ticket key) are only on the server side: the client build
  gets the `Auth` section with the server fields removed (the list of fields is in the provider: `ServerOnlyFields`).

### 2.6 Session ticket (reconnecting)

After a successful authentication the server issues a `session` ticket (HMAC-SHA256, a random key per process or
`session.key` for several servers, valid for `session.lifetime`, default 10 min) with the account and a time. The client
keeps it in memory (and in the store, if `persist`), and on reconnecting tries `session` first;
a refusal `auth_expired` → the usual provider. Moving between maps and instances needs nothing (the connection
stays, the account is on the connection).

### 2.7 Flows

**Steam.** Client: `SteamAPI_Init` → `GetAuthTicketForWebApi(identity)` → callback `GetTicketForWebApiResponse_t`
(manual dispatch) → hex ticket → `Hello("steam", ticket)`. Server: `GET https://partner.steam-api.com/ISteamUserAuth/AuthenticateUserTicket/v1/?key&appid&ticket&identity`
→ `steamid`, `ownersteamid`, `vacbanned`, `publisherbanned` → `steam:<steamid>`; name: `ISteamUser/GetPlayerSummaries`
(optional, `personaName`), claims `steam.owner`, `steam.vac`, `steam.publisherBanned`, `steam.familyShared`.
*Why the Web API and not `BeginAuthSession`:* it does not need SteamGameServer (logging the server in to Steam, a native
library on the server, Steam ports), so it works from any server with HTTPS access; `BeginAuthSession` additionally gives
notifications of license changes during play, which is described as an extension.

**BaaS / OIDC (Supabase, Firebase, Auth0, Keycloak, Cognito, EOS Connect).** The client obtains an id/access token
(PKCE in the browser, device code, or the service's SDK through pass-through: `Auth.LoginWithTokenAsync("oidc", token)`)
→ `Hello("oidc", jwt)`. Server: discovery (`/.well-known/openid-configuration`) or `jwksUri` → keys from the cache
(refreshed on an unknown `kid`, at most every 30 s), checks `iss`, `aud`, `exp`, `nbf`, `iat` with clock
tolerance, the algorithm from an allowed list (never `none`/HS with a public key) → `oidc:<iss>|<sub>` (or the preset's
`idPrefix`, e.g. `firebase:<uid>`).

**Own accounts (account service).** Website / game: `POST /api/login` (email, password) → a refresh token (into the store)
+ a game ticket (ES256 JWT, 5 min, `aud` = game id, `jti`) → `Hello("ticket", jwt)`. Game server: only the public key;
checks the signature, `aud`, `exp`, `jti` (a replay cache until expiry) → `me:<guid>`. Refresh: `POST
/api/refresh` (refresh token rotation).

**Webhook (PlayFab, a custom backend without JWT).** `Hello("webhook", bytes)` → server: `POST <url>` `{token, provider,
gameId}` with the header `Authorization: Bearer ${SECRET}` → `{ok, accountId, displayName, claims}`. Timeout,
retries, a response cache (TTL).

**Guest / LAN.** `guest`: a random device id in the store + a nickname → `guest:<id>`. Disabled in builds by default.

**Several at once.** The client tries providers in the order of `client.providers` (e.g. `session`, `steam` if Steam is running,
then `ticket` with a saved refresh token); if none gives a credential without interaction → the login screen.

### 2.8 Threat model

| Threat | Defence |
|---|---|
| Sniffing a credential (ENet without encryption) and replaying it | Short-lived tickets (ticket 5 min, Steam ~ single-use, session 10 min), `aud` = game, `jti`/session tickets single-use in a replay cache. Refresh tokens and passwords never go over ENet. Transport encryption (DTLS / a session key from the handshake) is a later stage, described in the documentation. |
| A forged account | The server never takes an identity from the client: only from a cryptographically verified credential or through a service. |
| Algorithm `none` / key confusion | An allowed algorithm list per provider, keys chosen by `kid` and type. |
| Handshake DoS | `maxPendingConnections`, timeouts, a credential size limit (16 KiB), asynchronous verification. |
| Leaking secrets | `${VARIABLE}`, server fields removed from the client build, secrets masked in logs. |
| `dev` in production | Rejected in a build without an explicit flag; a warning in the log when started with the flag. |
| Account service: password guessing, enumeration | Argon2id, attempt limits per account and IP, timed lockouts, uniform responses. |

---

## 3. Stages

| # | Stage | Scope |
|---|---|---|
| 1 | Handshake | protocol 4, connection states, timeouts, `IServerAuthenticator`, account on the connection, `Reject` codes, offline `ClientHost` + credential source, `IGameModule`, PlaySession, runtime, C++ tests |
| 2 | `me.auth` core | C# bridge (NativeApi 13), `Account`/`player.Account`, configuration, server pipeline, bans, `IPlayerAdmission`, `dev`/`guest`/`session`, the `Auth` client API, `SecureStore`, C# tests, `me.database` docs |
| 3 | JWT and webhook providers | `me.auth.ticket`, `me.auth.oidc` (+ presets, PKCE, device code), `me.auth.webhook`, tests (local JWKS, replays, expiry) |
| 4 | Steam | `me.auth.steam` (client P/Invoke, server Web API), tests without Steam (a fake API) |
| 5 | Account service | `templates/services/AccountService`, emails (SMTP, Postmark, Resend, file), a sample website, an end-to-end test |
| 6 | Editor, admin, UI, documentation | Project Settings → Auth, the players window, admin `sessions`/`ban`/`unban`/`bans`, MCP, login sample, locales, guide, README |

---

## 4. Decisions and plan changes along the way

* **ES256 instead of Ed25519**: see 1.3; the OIDC verifier accepts RS256/384/512, PS256/384/512, ES256/384/512.
* **Login before connecting**: see 2.3.
* **Verification in C#**, C++ only knows the states and the interface: see 1.4.
* **`me.auth` disabled by default**: see 1.7.
* **The login sample in `me.auth`**: see 1.6.
* **Stage 1, handshake**: interfaces in `me/replication/Auth.h` (`PlayerAccount`, `AuthRequest`, `AuthDecision`,
  `IServerAuthenticator`, `ICredentialSource`, codes `reject::k*`). `IInstanceHost::accountOf` (null by default), so
  instances and C# read the account without knowing `ServerHost`. A server without a verifier accepts everyone without an account;
  with a verifier, an empty provider also goes to the verifier (which refuses it with the code `provider_not_accepted`).
  `kick()` = `reject(..., "kicked", ...)`. After `Reject` the server reads nothing more from that connection. A disconnect
  during verification → `cancel`, after `Welcome` → `ended`. `~ServerHost` destroys the verifier first (a result
  from another thread cannot reach a disappearing server). After a refusal the client calls `onDisconnected` also without `Welcome`
  (as before), but not after a bare connection drop before `Welcome`.
* **The replication fingerprint** (`testReplicationFingerprint`) changed on purpose: `Welcome` carries the account, and play-mode clients
  connect on the first `update` (when they have a credential), one frame later: 150 snapshots instead of 151.

* **Stage 2, the C# ↔ C++ bridge**: no new `ManagedExports`. The verifier (`ManagedAuth.cpp` in me.scripting.dotnet)
  talks to C# through the existing `packageRequest("me.auth", json)` (operations `server.start/begin/cancel/ended/admin/stop`,
  `client.start/poll/welcomed/rejected/stop`; credentials and tickets in base64), and the verdict comes back through the new
  `NativeApi.processAuthComplete` (v13). The servers C# can send a verdict to are in a registry under a mutex;
  a verdict for a stopped server (end of play mode) is dropped. The other v13 functions: `processAccount`,
  `clientAccount`, `processReject` (ban, duplicate login), `clientDisconnect` (logout, `ClientNet.Disconnect`).
* **`player.Account` in `OnPlayerDisconnected`**: `ServerHost` keeps the leaving player's account (`leaving_`) for the duration of
  the notifications, because that is where the game saves the player's data.
* **The `session` provider is not a class**: the ticket key belongs to the server process, so the pipeline handles it
  (`ServerAuth`), and on the client side `ClientAuth` (the ticket in process memory: it survives the game client loop recreating the client,
  it does not survive a game restart). Format: `v1.<payload base64url>.<HMAC-SHA256>`.
* **The "player authenticated" event**: `AuthServer.PlayerAuthenticated` (a worker thread, before `Welcome`); for game code
  the right place is `GlobalSystem.OnPlayerConnected`, where `player.Account` is already set. On the client, instead of an event,
  `Auth.Version` (a change counter): an event from a worker thread would tempt people to touch the World.
* **Game rules (`IPlayerAdmission`) and account mapping (`IAccountMapper`) run outside the server thread** (they may wait
  for the database); the documentation says the World may not be used there, `Db` may.
* **Handshake settings** (`helloTimeout`, `authTimeout`, `maxPendingConnections`) are in Project Settings → Network.
* **Server options without a value** (`--allow-dev`, `--allow-guest`): `GameRuntime::managedArgs` now knows switches.

* **Stage 3, a shared JWT verifier in the core** (`Jwt`, `JwtKey`, `JwtRules`, `JwtValidator`, `JwksCache`): used by
  `ticket`, `oidc` and game providers. It rejects `none` and HS* with a public key (key confusion); HS256 only with
  a secret set on the server side (`jwtSecret`, older Supabase projects).
* **OIDC on the client side**: besides PKCE in the browser (redirect to 127.0.0.1 through a raw `TcpListener`, since
  `HttpListener` on Windows needs a URL reservation) and device code, email-and-password login was added for the
  `supabase` and `firebase` presets (their REST APIs), because that is how most games on those services log in.
* **Device code** shows the code through `AcquireContext.ShowPrompt` → `Auth.Prompt`.
* **`me.auth.webhook` has a `playfab` mode** (Server API `AuthenticateSessionTicket`), so PlayFab needs no custom
  backend.
* **JSON bodies with a length** (`AuthHttp.Json`), not chunked: some serverless backends do not accept chunked.
* **The EOS preset does not check the issuer** (the keys are Epic's, `aud` = client id); the documentation says how to add it.

* **Stage 4, Steam in C#**: the flat API (`SteamAPI_InitFlat` from SDK 1.58+, falling back to `SteamAPI_Init`; accessors
  `SteamUser_v023/v022/v021`; callbacks through manual dispatch) through `NativeLibrary` and function pointers. The library
  is pointed to by `sdkPath` / `library` / `ME_STEAMWORKS_SDK`, or it lies next to the game. `SteamAppId` is set for the process when the game
  is not started from Steam (without `steam_appid.txt`). A game with its own Steamworks.NET: `initSteam: false` and
  passing the ticket in. Server: Web API (`partner.steam-api.com` by default), the name from `GetPlayerSummaries`, publisher bans
  rejected by default, VAC and family sharing on request. `BeginAuthSession` is described as a possible extension.
  The test with App ID 480 runs when `ME_TEST_STEAM_SDK` is set (and optionally `STEAM_WEB_API_KEY`).
* **Links between package pages**: `package:me.auth` (a documentation generator convention).

* **Stage 5, the account service**: ASP.NET Core minimal API, ADO.NET with the same drivers as `Engine.DatabaseDrivers`
  (versions pinned the same way), Argon2id from the NuGet package `Konscious.Security.Cryptography.Argon2` (MIT; .NET has no Argon2).
  Besides the ticket and the refresh token, login gives an `accessToken` (JWT, 15 min, audience `<PublicUrl>#account`) for the website's
  pages (`/api/me`, changing the password and email, deleting the account). Refresh token rotation with reuse detection
  (log out everywhere). The lockout after wrong passwords is counted in memory per email also for non-existent addresses
  (no enumeration) + a per-IP limit from the built-in rate limiter. Links in emails lead to pages (`confirm.html`,
  `reset.html`) that do a POST; a GET does not consume the token (mail scanners open links). Amazon SES through SMTP
  instead of a custom SigV4 signature. An end-to-end test in `tests/AccountService.Tests` (outside the template, because the template gets
  copied), run by `build.bat test` / `build.sh test`.

* **Stage 6, admin**: `sessions`, `ban`, `unban`, `bans` in the admin channel and the console go to
  `IServerAuthenticator::adminCommand` (bans live in C#, in `me.auth`); `status` shows every player's account. The
  Instances window shows the account and provider next to the player and has a "Ban..." menu. MCP tools: `list_sessions`, `ban_account`,
  `unban_account`, `list_bans` (names with an area prefix, because `ban` on its own is ambiguous).
* **Stage 6, the game build**: `GameBuildInput::packageRequest`; for each side me.auth returns the Auth section (the client without
  the providers' `ServerOnlySettings` and without `session.key`) and the providers' files (`IAuthProvider.BuildFiles`: the Steam library
  next to the client). A missing Steam SDK with Steam enabled stops the build with a message.
* **`EditorContext::packageRequest`**: a general channel to a package's C# (`databaseRequest` became a special
  case of it).
* **The login sample** needs `me.ui` and `me.auth.ticket` (registration and password reset through `TicketAccounts`); the
  Steam / browser / guest buttons show only when the project has those providers. `ui_tests` now checks that
  all UI documents in package samples load without warnings.
* **An integration test with .NET** (`tests/managed_auth_tests.cpp`): a real `ManagedModule` with `MultiEngine.Auth`,
  a play-mode session with two clients (dev accounts from the settings), a ban through the admin path → the client gets `banned`.
* **Not done / to consider later**: transport encryption (described under security), `BeginAuthSession`
  for Steam (license notifications during play), the system keyring on Linux/macOS, a ready implementation of
  account linking (there is the `IAccountMapper` point and an example table in the documentation).

---

## Progress

- [x] 1. Handshake
- [x] 2. `me.auth` core
- [x] 3. JWT and webhook providers
- [x] 4. Steam
- [x] 5. Account service
- [x] 6. Editor, admin, UI, documentation
