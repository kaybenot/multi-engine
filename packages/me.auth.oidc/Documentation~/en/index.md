# Sign-in: OpenID Connect / JWT

Accounts of a service you already use: **Supabase, Firebase, Auth0, Keycloak, Amazon Cognito, Epic Online Services (Connect), Google, Apple**, or any other that signs its tokens (JWT) with published keys. Provider `oidc` of [me.auth](../../../me.auth/Documentation~/en/index.md).

The client gets a token from the service; the game server checks it with the service's keys: the signature, the issuer, the audience, the expiry. The keys come from the service (OpenID Connect discovery, the JWKS) and are cached; when the service rotates them, a token with an unknown key makes the server fetch them again.

## Usage example

```csharp
// Supabase or Firebase: email and password, no browser
await Auth.LoginAsync("oidc", new() { ["email"] = email, ["password"] = password });

// Auth0, Keycloak, Google, ...: the system browser (authorization code + PKCE)
await Auth.LoginAsync("oidc");

// A token the game got from the service's own SDK (Firebase, EOS, a Unity-style SDK...)
await Auth.LoginWithTokenAsync("oidc", idToken);

// The server: player.Account.AccountId is e.g. "supabase:<user id>", "firebase:<uid>", "oidc:https://issuer|sub"
```

A refresh token from the service is kept encrypted, so the next start signs in silently.

## Settings

Project Settings → Auth → `providers.oidc`, with a **preset**:

| Preset | Settings it needs | Account id |
|---|---|---|
| `supabase` | `project` (the ref of https://&lt;ref&gt;.supabase.co), `apiKey` (the anon key) | `supabase:<user id>` |
| `firebase` | `project`, `apiKey` (the web API key) | `firebase:<uid>` |
| `auth0` | `domain`, `clientId`, `audience` | `auth0:<sub>` |
| `keycloak` | `host`, `realm`, `clientId`, `audience` | `keycloak:<sub>` |
| `cognito` | `region`, `userPool`, `clientId` | `cognito:<sub>` |
| `eos` | `clientId` | `eos:<product user id>` |
| `google` | `clientId` | `google:<sub>` |
| `apple` | `clientId` | `apple:<sub>` |

```json
"oidc": { "preset": "supabase", "project": "abcdefgh", "apiKey": "eyJ..." }
```

The project's settings override anything of the preset. Presets are starting points: check them against the service's documentation when you set it up.

Without a preset:

| Setting | |
|---|---|
| `issuer` (or `issuers`) | the service; its discovery document is at issuer/.well-known/openid-configuration |
| `jwksUri` | the keys, when the service has no discovery |
| `audience` (or `audiences`) | what the tokens must be for (a client id, an API) — required |
| `audienceClaim` | `aud` (Cognito access tokens: `client_id`) |
| `algorithms` | allowed signatures (default RS/PS/ES 256–512; never `none`) |
| `jwtSecret` | **server only**: services that sign with a shared secret (HS256, e.g. older Supabase projects) |
| `idClaim`, `idPrefix` | the user's id (default `sub`) and its prefix (default `oidc:<issuer>|`) |
| `nameClaims` | where the display name is, in order (paths: `user_metadata.name`) |
| `copyClaims` | claims kept in `Account.Claims` (default `email`, `email_verified`) |
| `requireVerifiedEmail` | refuse accounts whose email is not confirmed |
| `clockSkew` | seconds of clock difference tolerated (default 60) |
| `clientId`, `scopes`, `redirectPort` | the browser sign-in (redirect to http://127.0.0.1:&lt;port&gt;/callback; register it at the service) |
| `flow` | `device`: the player types a code on a website (consoles, TV); `Auth.Prompt` has the code and the address |
| `tokenType` | `id_token` (default) or `access_token` |

## Notes per service

- **Supabase**: projects with asymmetric JWT keys work with the preset as it is. Older projects sign with the JWT secret: put it in `jwtSecret` as `${SUPABASE_JWT_SECRET}` (it never goes to clients).
- **Firebase**: the client signs in with an email and a password, or passes the ID token of the Firebase SDK (`LoginWithTokenAsync`).
- **EOS**: pass the Connect interface's ID token (`EOS_Connect_CopyIdToken`). The preset does not check the issuer; set `issuer` to what your tokens carry to check it too.
- **Discord, PlayFab, services with opaque tokens**: use [me.auth.webhook](../../../me.auth.webhook/Documentation~/en/index.md).
