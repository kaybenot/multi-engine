# Usługa kont

Własne konta gry, dla gier, które nie logują przez Steam ani usługę w rodzaju Supabase: gracze rejestrują się i logują e-mailem i hasłem, a gra dostaje krótkotrwałe **bilety gry**, które serwer gry sprawdza dostawcą `ticket` silnika (pakiet `me.auth.ticket`). Ten folder to szablon: skopiuj go poza silnik, zmień, co chcesz, i hostuj obok strony gry.

[English: README.md](README.md)

## Uruchomienie

Potrzebne jest .NET 8 SDK (albo nowsze). Bez IDE.

```bat
build.bat        :: dotnet publish do out\
run.bat          :: tryb deweloperski: http://localhost:5080, maile do out\mail-outbox, nowy klucz podpisu w out\keys
```

Na Linuksie / macOS: `./build.sh`, potem `cd out && ASPNETCORE_ENVIRONMENT=Development dotnet AccountService.dll`.

Otwórz http://localhost:5080: przykładowe strony rejestrują konto, potwierdzają je (link jest w pliku w `out\mail-outbox`), logują, resetują hasło.

Log wypisuje **klucz publiczny**; wpisz go w Project Settings → Auth → `providers.ticket.publicKey` swojej gry, a `serviceUrl` ustaw na adres tej usługi. Id gry (Project Settings → Auth → Game id) musi być w `Accounts:GameIds`.

## Konfiguracja

`appsettings.json`, sekcja `Accounts`. `${NAZWA}` w wartości to zmienna środowiskowa NAZWA, a każda wartość może też przyjść ze środowiska (`Accounts__Mail__ApiKey`) albo linii poleceń (`--Accounts:PublicUrl=...`). **Sekrety nigdy nie trafiają do plików**: klucz podpisu, hasła do bazy, klucze API maili przychodzą ze środowiska.

| Ustawienie | |
|---|---|
| `PublicUrl` | adres usługi z zewnątrz: wystawca biletów i linki w mailach |
| `WebsiteUrl` | gdzie są strony dla linków (`confirm.html`, `reset.html`, `forgot.html`); domyślnie `PublicUrl` |
| `GameIds` | gry, dla których wolno wydawać bilety |
| `Database` | `Provider`: `sqlite`, `postgres`, `mysql`; `Connection`: connection string ADO.NET (`Password=${DB_PASSWORD}`) |
| `SigningKey` / `SigningKeyFile` | prywatny klucz ES256 (PEM). Produkcja: `ACCOUNTS_SIGNING_KEY`; tryb deweloperski robi go w `keys/` |
| `TicketLifetimeSeconds` | bilety gry (domyślnie 300) |
| `RefreshLifetimeDays` | jak długo logowanie trwa bez hasła (domyślnie 60; każde użycie wymienia token) |
| `RequireConfirmedEmail` | `false` (domyślnie): niepotwierdzone konta mogą grać, ich bilety mówią `email_verified=false` i decyduje gra (`IPlayerAdmission`); `true`: nie mogą się zalogować |
| `MinPasswordLength`, `LockAfterFailures`, `LockMinutes` | hasła i blokada po błędnych próbach (domyślnie 10, 5, 15) |
| `RequestsPerMinutePerAddress` | limit API na adres IP (domyślnie 30) |
| `CorsOrigins` | adresy (origin) twojej strony, gdy jej strony wołają API z innej domeny |
| `BehindProxy` | `true` za reverse proxy, które kończy TLS (musi wysyłać `X-Forwarded-Proto`) |
| `ServeExamplePages` | serwuj `wwwroot/` |
| `Mail` | niżej |

Nowa para kluczy bez uruchamiania usługi: `openssl ecparam -name prime256v1 -genkey -noout | openssl pkcs8 -topk8 -nocrypt` (prywatny) i `openssl ec -pubout` (publiczny), albo `TicketProvider.GenerateKeys()` w C#.

## Maile

`Accounts:Mail:Sender`:

| Nadawca | Ustawienia |
|---|---|
| `file` | tryb deweloperski: każdy mail to plik w `Folder` (i linia w logu) |
| `smtp` | `Smtp:Host`, `Port`, `StartTls`, `User`, `Password` — dowolny serwer SMTP, także **Amazon SES** (jego endpoint SMTP) |
| `postmark` | `ApiKey` (server token) |
| `resend` | `ApiKey` |
| `mailgun` | `ApiKey`, `Domain` (`ApiUrl` = `https://api.eu.mailgun.net` dla UE) |
| `brevo` | `ApiKey` |

`From` to nadawca („Moja Gra &lt;no-reply@mojagra.pl&gt;”), `GameName` nazwa gry w tekstach. Teksty są w `Templates/<język>/*.txt` (angielski i polski; dodaj folder i wpisz go w `Languages`, żeby dodać język): pierwsza linia to `Subject: ...`, dalej tekst z `{{name}}`, `{{game}}`, `{{link}}`, `{{email}}`, `{{hours}}`, `{{minutes}}`. Inny nadawca: zaimplementuj `IMailSender` (Mail/Mail.cs) i dodaj go w `MailSenders.Create`.

## API

Błędy to `{"error": "<kod>", "message": "..."}`. Ciała to JSON. `lang` (`en`, `pl`) wybiera język maila (domyślnie nagłówek Accept-Language).

| | |
|---|---|
| `POST /api/register` `{email, password, name}` | zawsze 202 (taka sama odpowiedź dla zajętego adresu; jego właściciel dostaje informację). Wysyła link potwierdzający |
| `POST /api/confirm` `{token}` | potwierdza e-mail (także nowy po `email/change`); link działa raz |
| `POST /api/confirm/resend` `{email}` | zawsze 202 |
| `POST /api/login` `{email, password, gameId?}` | `{refreshToken, accessToken, ticket?, account}`; 401 `invalid_credentials`, 403 `email_not_confirmed`, 429 `account_locked` |
| `POST /api/refresh` `{refreshToken, gameId?}` | nowy refresh token (stary przestaje działać) i bilet; refresh token użyty dwa razy wylogowuje konto wszędzie |
| `POST /api/logout` `{refreshToken}` | kończy to logowanie |
| `POST /api/logout-all` (Bearer access token) | kończy wszystkie logowania konta |
| `POST /api/password/forgot` `{email}` | zawsze 202; wysyła link do resetu |
| `POST /api/password/reset` `{token, password}` | nowe hasło; wylogowuje wszędzie |
| `POST /api/password/change` (Bearer) `{currentPassword, newPassword}` | wylogowuje wszędzie |
| `POST /api/email/change` (Bearer) `{newEmail, password}` | nowy adres dostaje link potwierdzający; do tego czasu zostaje stary |
| `GET /api/me`, `PATCH /api/me` `{name}`, `DELETE /api/me` `{password}` (Bearer) | konto; zmiana nazwy; usunięcie go ze wszystkim, co ma tutaj |
| `GET /.well-known/jwks.json` | klucz publiczny (albo `publicKey` w ustawieniach gry) |

`accessToken` (15 minut) jest dla stron twojej witryny (`Authorization: Bearer`); gra używa tylko `ticket` i `refreshToken`.

## Bezpieczeństwo

- Hasła: Argon2id (19 MiB, 2 iteracje: minimum OWASP; podnieś, jeśli serwer ma zapas). Refresh tokeny i linki z maili: losowe 256 bitów, w bazie tylko hash SHA-256, linki wygasają i działają raz.
- Nie da się sprawdzić, kto ma konto: rejestracja, ponowne wysłanie i „nie pamiętam hasła” odpowiadają tak samo dla każdego adresu; błędne i nieznane adresy odpowiadają tak samo, trwają tyle samo i blokują się tak samo.
- Tylko HTTPS: zwykłe HTTP jest obsługiwane tylko z tego komputera w trybie deweloperskim. Za proxy ustaw `BehindProxy`.
- Limity na adres IP i blokada na e-mail (w pamięci: przy kilku instancjach każda liczy sama; wspólny limit ustaw w proxy).
- Klucz podpisu biletów to jedyna rzecz, która wpuszcza do każdego konta gry: trzymaj go w magazynie sekretów; wymieniaj, publikując najpierw nowy klucz publiczny w `publicKeys`.

## Tabele

`accounts`, `sessions`, `email_tokens` powstają przy starcie. Należą do tej usługi. **Jedna tabela, jeden właściciel**: serwer gry nigdy ich nie zapisuje (`Db` silnika zapisuje w tle całe rekordy i nadpisałby zmiany zrobione tutaj); może czytać `accounts`, jeśli potrzebuje. Własne dane gry trzymaj w tabelach serwera gry, z kluczem `player.Account.AccountId` (`me:<id z accounts>`).

## Produkcja

1. Baza: PostgreSQL albo MySQL (`Database:Provider`, `Connection` z `${...}`).
2. `ACCOUNTS_SIGNING_KEY` (PEM klucza prywatnego), `Accounts__PublicUrl`, nadawca maili z kluczem.
3. TLS: reverse proxy (Caddy, nginx, load balancer chmury) z przodu, `BehindProxy=true`. `Dockerfile` buduje kontener nasłuchujący na 8080.
4. `run.bat prod` (albo `ASPNETCORE_ENVIRONMENT=Production`) nie wystartuje bez klucza podpisu.
