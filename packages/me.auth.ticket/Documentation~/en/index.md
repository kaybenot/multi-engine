# Sign-in: Engine Accounts

Your game's own accounts: players register and sign in with an email and a password at **your account service**, which gives the game client short-lived **game tickets**. The game server checks a ticket with the service's public key alone: it never sees passwords and never asks the service. Provider `ticket` of [me.auth](../../../me.auth/Documentation~/en/index.md).

```
 game client ──email, password──► account service ──► refresh token (kept encrypted) + ticket (JWT ES256, 5 min)
 game client ──ticket in the handshake──► game server: signature (public key), game id, expiry, one use
```

The account service is a template in the engine: `templates/services/AccountService` (ASP.NET Core; registration, confirming the email, password reset, sign-in, refresh, sign-out). Copy it, host it next to your website, and point the game at it. Any backend of yours can issue the same tickets instead.

## Usage example

```csharp
// The login screen (Scripts/Client)
var result = await Auth.LoginWithPasswordAsync(emailField.Text, passwordField.Text);
if (!result.Succeeded) error.Text = result.Error!.Text;   // "Wrong email or password.", "Confirm your email address first: ..."

// The server (Scripts/Server): player.Account.AccountId is "me:<the account's id>"
var profile = await Db.LoadOrCreateAsync<Profile>(player.Account!.AccountId);
```

The next time the game starts it signs in **silently**: the refresh token kept on the player's machine (encrypted) gets a fresh ticket from the service. `Auth.LogoutAsync()` revokes it at the service and forgets it.

## Settings

Project Settings → Auth → `providers.ticket`:

```json
"ticket": {
  "serviceUrl": "https://accounts.example.com",
  "publicKey": "-----BEGIN PUBLIC KEY-----\nMFkw...\n-----END PUBLIC KEY-----",
  "issuer": "https://accounts.example.com",
  "unverifiedEmail": "allow"
}
```

| Setting | |
|---|---|
| `serviceUrl` | the account service (https; http only to localhost while you develop). The client signs in there |
| `publicKey` | the service's public key (PEM). `publicKeys` (a list) while you rotate keys; or `jwksUrl` (the service's `/.well-known/jwks.json`) |
| `issuer` | the `iss` tickets must have (recommended) |
| `audience` | the `aud` tickets must have (default: the game id of Project Settings → Auth) |
| `maxAge` | seconds: older tickets are refused whatever their expiry says (default 600) |
| `unverifiedEmail` | `allow` (default: the claim `email_verified` tells the game; see `IPlayerAdmission`) or `deny` |
| `idPrefix` | default `me:` |

A new key pair: `TicketProvider.GenerateKeys()` (the account service makes one itself the first time, see its README). The **private** key stays on the service only.

## Tickets of your own backend

A ticket is a JWT signed with ES256 (P-256):

| Claim | |
|---|---|
| `sub` | the account's id (stable, never reused) |
| `aud` | the game id |
| `iss` | your service |
| `iat`, `exp` | issued now, valid a few minutes |
| `jti` | a random one-time id |
| `name` | the display name |
| `email`, `email_verified` | optional |

In C#: `Jwt.Sign(claims, ecdsaPrivateKey, "key-1")`; elsewhere any JWT library (Node `jose`, Python `PyJWT`, Go `golang-jwt`). The game can pass such a ticket itself: `Auth.LoginAsync("ticket", new() { ["ticket"] = t })`.

## Security

Tickets are short-lived, for one game, and used once (the server remembers their `jti` until they expire): one caught on the network is of little use. The refresh token never goes to the game server. Signing in at the service always uses HTTPS.
