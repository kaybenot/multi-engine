# Account service

Your game's own accounts, for games that do not sign in with Steam or a service like Supabase: players register and sign in with an email and a password, and the game gets short-lived **game tickets** that the game server checks with the provider `ticket` of the engine (package `me.auth.ticket`). This folder is a template: copy it out of the engine, change what you like, host it next to your website.

[Polski: README.pl.md](README.pl.md)

## Run it

You need the .NET 8 SDK (or newer). No IDE.

```bat
build.bat        :: dotnet publish into out\
run.bat          :: development: http://localhost:5080, mails into out\mail-outbox, a new signing key in out\keys
```

On Linux / macOS: `./build.sh`, then `cd out && ASPNETCORE_ENVIRONMENT=Development dotnet AccountService.dll`.

Open http://localhost:5080: the example pages register an account, confirm it (the link is in a file in `out\mail-outbox`), sign in, reset a password.

The log prints the **public key**; put it in your game's Project Settings → Auth → `providers.ticket.publicKey`, with `serviceUrl` = this service's address. Your game's id (Project Settings → Auth → Game id) must be in `Accounts:GameIds`.

## Configuration

`appsettings.json`, section `Accounts`. `${NAME}` in a value is the environment variable NAME, and every value can also come from the environment (`Accounts__Mail__ApiKey`) or the command line (`--Accounts:PublicUrl=...`). **Secrets never go into the files**: the signing key, database passwords, mail API keys come from the environment.

| Setting | |
|---|---|
| `PublicUrl` | the service's address from outside: the tickets' issuer and the links in emails |
| `WebsiteUrl` | where the pages for the links are (`confirm.html`, `reset.html`, `forgot.html`); default `PublicUrl` |
| `GameIds` | the games tickets may be issued for |
| `Database` | `Provider`: `sqlite`, `postgres`, `mysql`; `Connection`: an ADO.NET connection string (`Password=${DB_PASSWORD}`) |
| `SigningKey` / `SigningKeyFile` | the ES256 private key (PEM). Production: `ACCOUNTS_SIGNING_KEY`; development makes one in `keys/` |
| `TicketLifetimeSeconds` | game tickets (default 300) |
| `RefreshLifetimeDays` | how long a sign-in lasts without the password (default 60; every use rotates the token) |
| `RequireConfirmedEmail` | `false` (default): unconfirmed accounts can play, their tickets say `email_verified=false` and the game decides (`IPlayerAdmission`); `true`: they cannot sign in |
| `MinPasswordLength`, `LockAfterFailures`, `LockMinutes` | passwords and locking after wrong ones (default 10, 5, 15) |
| `RequestsPerMinutePerAddress` | the API's limit per IP address (default 30) |
| `CorsOrigins` | your website's origins, when its pages call the API from another domain |
| `BehindProxy` | `true` behind a reverse proxy that terminates TLS (it must send `X-Forwarded-Proto`) |
| `ServeExamplePages` | serve `wwwroot/` |
| `Mail` | see below |

A new key pair without running the service: `openssl ecparam -name prime256v1 -genkey -noout | openssl pkcs8 -topk8 -nocrypt` (private) and `openssl ec -pubout` (public), or `TicketProvider.GenerateKeys()` in C#.

## Mail

`Accounts:Mail:Sender`:

| Sender | Settings |
|---|---|
| `file` | development: every mail is a file in `Folder` (and a line in the log) |
| `smtp` | `Smtp:Host`, `Port`, `StartTls`, `User`, `Password` — any SMTP server, also **Amazon SES** (its SMTP endpoint) |
| `postmark` | `ApiKey` (server token) |
| `resend` | `ApiKey` |
| `mailgun` | `ApiKey`, `Domain` (`ApiUrl` = `https://api.eu.mailgun.net` for EU) |
| `brevo` | `ApiKey` |

`From` is the sender ("My Game &lt;no-reply@mygame.com&gt;"), `GameName` the game's name in the texts. The texts are in `Templates/<language>/*.txt` (English and Polish; add a folder and list it in `Languages` for more): the first line is `Subject: ...`, then the text with `{{name}}`, `{{game}}`, `{{link}}`, `{{email}}`, `{{hours}}`, `{{minutes}}`. Another sender: implement `IMailSender` (Mail/Mail.cs) and add it to `MailSenders.Create`.

## API

Errors are `{"error": "<code>", "message": "..."}`. Bodies are JSON. `lang` (`en`, `pl`) picks the mail's language (default: the Accept-Language header).

| | |
|---|---|
| `POST /api/register` `{email, password, name}` | 202 always (the same answer for a taken email; its owner gets a note). Sends the confirmation link |
| `POST /api/confirm` `{token}` | confirms an email (also a new one after `email/change`); a link works once |
| `POST /api/confirm/resend` `{email}` | 202 always |
| `POST /api/login` `{email, password, gameId?}` | `{refreshToken, accessToken, ticket?, account}`; 401 `invalid_credentials`, 403 `email_not_confirmed`, 429 `account_locked` |
| `POST /api/refresh` `{refreshToken, gameId?}` | a new refresh token (the old one stops working) and ticket; a refresh token used twice signs the account out everywhere |
| `POST /api/logout` `{refreshToken}` | ends that sign-in |
| `POST /api/logout-all` (Bearer access token) | ends every sign-in of the account |
| `POST /api/password/forgot` `{email}` | 202 always; sends the reset link |
| `POST /api/password/reset` `{token, password}` | a new password; signs out everywhere |
| `POST /api/password/change` (Bearer) `{currentPassword, newPassword}` | signs out everywhere |
| `POST /api/email/change` (Bearer) `{newEmail, password}` | the new address gets a confirmation link; until then the old one stays |
| `GET /api/me`, `PATCH /api/me` `{name}`, `DELETE /api/me` `{password}` (Bearer) | the account; renaming; deleting it with everything it has here |
| `GET /.well-known/jwks.json` | the public key (or use `publicKey` in the game's settings) |

`accessToken` (15 minutes) is for your website's own pages (`Authorization: Bearer`); the game uses only `ticket` and `refreshToken`.

## Security

- Passwords: Argon2id (19 MiB, 2 iterations: OWASP's minimum; raise it if your server has room). Refresh tokens and email links: random 256 bits, stored only as SHA-256 hashes, links expire and work once.
- No telling who has an account: registration, resending and "forgot password" answer the same for every address; wrong and unknown emails answer the same, take as long, and lock the same way.
- HTTPS only: plain HTTP is answered only from this machine in development. Behind a proxy set `BehindProxy`.
- Limits per IP address and locking per email (in memory: with several instances each counts on its own; put a shared limit in your proxy).
- The ticket's signing key is the one thing that lets someone into every account of your game: keep it in a secret store, rotate it by publishing the new public key in `publicKeys` before switching.

## Its tables

`accounts`, `sessions`, `email_tokens` are created at start. They belong to this service. **One table, one owner**: the game server never writes them (the engine's `Db` writes whole records in the background and would overwrite changes made here); it may read `accounts` when it needs to. Keep the game's own data in tables the game server owns, keyed by `player.Account.AccountId` (`me:<id of accounts>`).

## Production

1. A database: PostgreSQL or MySQL (`Database:Provider`, `Connection` with `${...}`).
2. `ACCOUNTS_SIGNING_KEY` (the PEM of the private key), `Accounts__PublicUrl`, a mail sender with its key.
3. TLS: a reverse proxy (Caddy, nginx, the cloud's load balancer) in front, `BehindProxy=true`. The `Dockerfile` builds a container listening on 8080.
4. `run.bat prod` (or `ASPNETCORE_ENVIRONMENT=Production`) refuses to start without a signing key.
