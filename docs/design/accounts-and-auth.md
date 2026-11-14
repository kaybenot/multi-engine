# Konta, logowanie i uwierzytelnianie graczy

Dokument projektowy. Opisuje stan wyjściowy, architekturę, format handshake, przepływy dla
każdego rodzaju logowania, model zagrożeń, etapy (każdy = osobny commit, kompiluje się
`build.bat` i przechodzi `build.bat test`) oraz decyzje podjęte w trakcie.

Status etapów jest aktualizowany w sekcji [Postęp](#postęp).

---

## 1. Stan wyjściowy (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Handshake | Klient po połączeniu transportu wysyła `Hello(version u32, schemaHash u64)`, serwer odpowiada `Welcome(clientId, tickRate)` albo `Reject(reason)` i rozłącza. Przed `Welcome` serwer nie przyjmuje innych wiadomości (`Connection::welcomed`). Wersja protokołu: `proto::kVersion = 3`. | `packages/me.netcode/include/me/replication/Protocol.h`, `ServerHost.cpp`, `ClientHost.cpp` |
| Gracz | `Player(uint Id)` — tylko numer połączenia. Brak konta, nazwy, dostawcy. | `managed/Engine.Managed/Core/Types.cs` |
| Konto w grze | Przykład `me.database` bierze nazwę konta z RPC `Login(FixedString64)` wysłanego przez klienta — serwer wierzy klientowi. | `packages/me.database/Documentation~/*/index.md` |
| Transport | ENet (UDP) bez szyfrowania; w trybie gry sieć w pamięci (`LoopbackNetwork`). | `me.net.enet`, `me.netcode/LoopbackTransport` |
| HTTP | `HttpServer` (bez TLS) i prosty klient `httpRequest` — tylko dla kanału admina i MCP. | `me/net/HttpServer.h` |
| Klient gry | `runtime/client/main.cpp` łączy się od razu po starcie i co 3 s ponawia. Kod gry C# (`ClientSystem`) dostaje `OnStart` przy tworzeniu świata klienta, ale `OnTick` dopiero po `Welcome`. | `runtime/client/main.cpp`, `ClientHost::update` |
| Kod gry procesu | `GlobalSystem` (C#) dostaje gracza po handshake, przed wejściem na mapę (`IProcessListener::onClientConnected`). | `ServerHost.h` |
| Most C++ ↔ C# | `NativeApi` (C# woła C++, wersja 12, sprawdzana przy starcie) i `ManagedExports` (C++ woła C#). `packageRequest(package, json)` — ogólny kanał JSON do części C# pakietu, z dowolnego wątku. | `packages/me.scripting.dotnet/include/me/scripting/NativeApi.h`, `Bootstrap.cs` |
| Ustawienia | `ProjectSettings/<Sekcja>.json`, w C# `EngineEnvironment.Section(...)`; profile `editor` / `build`, `${ZMIENNA}`, nadpisywanie z linii poleceń (`--db`) — wzorzec z `me.database`. | `DatabaseConfig.cs` |
| Kanał admina | HTTP + konsola serwera: `status`, `transfer_player`, `kick`, …; narzędzia MCP edytora w tym samym formacie. | `ServerAdmin.cpp`, `editor/` |
| SDK firm trzecich | Steam Audio jest pobierany przez CMake (licencja Apache-2.0 na to pozwala). Steamworks SDK wymaga logowania na partner.steamgames.com — nie da się go pobrać automatycznie ani dołączyć. | `me.audio.steamaudio/CMakeLists.txt` |

### Rzeczy w kodzie, które zmieniają plan z zadania

1. **Wersja protokołu już jest** (`proto::kVersion`), więc ją podbijam (3 → 4), a nie dodaję.
2. **Kod gry klienta nie działa przed `Welcome`.** Ekran logowania musi działać, zanim klient połączy się z serwerem,
   więc `ClientHost` dostaje fazę *offline* (patrz 2.3) — decyzja potwierdzona przez użytkownika: logowanie
   **przed** połączeniem, serwer nie trzyma slotów dla ludzi na ekranie logowania.
3. **.NET 8 nie ma Ed25519.** Bilety silnika to JWT **ES256** (ECDSA P-256) — wbudowane w .NET na każdej
   platformie, obsługiwane przez biblioteki JWT we wszystkich językach. Decyzja potwierdzona przez użytkownika.
4. **Kryptografia, HTTPS i JSON są w .NET, a nie w C++** (C++ nie ma TLS ani biblioteki kryptograficznej).
   Cała weryfikacja dzieje się więc w C# (pakiet `me.auth`), a C++ (`me.netcode`) zna tylko stany połączenia,
   format wiadomości i interfejs weryfikatora. To też znaczy, że dostawców pisze się w C# — także w pakietach
   użytkowników — bez budowania kodu natywnego.
5. **Steam bez SDK w repo:** klient woła płaskie API `steam_api64.dll` / `libsteam_api.so` przez P/Invoke
   (to samo robią Steamworks.NET / Facepunch.Steamworks). Pakiet `me.auth.steam` buduje się bez SDK;
   biblioteka Steam jest szukana w runtime (obok gry albo w `steamworks.sdk` z ustawień) i jej brak daje
   czytelny błąd. Serwer weryfikuje przez Steam Web API (HTTPS, bez SDK).
6. **Sample logowania jest w `me.auth`, a nie w `me.ui`.** Używa typów `MultiEngine.Auth`; sample w `me.ui`
   nie kompilowałby się w projekcie bez `me.auth`. Sample `me.auth` korzysta z `me.ui` (zależność pakietu).
7. **`me.auth` nie jest włączony domyślnie** (`enabledByDefault: false`). Serwer bez weryfikatora działa jak dziś
   (przyjmuje każdego, `player.Account` = null), więc istniejące projekty, sample i buildy niczego nie zmieniają.
   Po włączeniu w Package Manager tryb gry używa dostawcy `dev`, a build wymaga skonfigurowanego dostawcy.

---

## 2. Architektura

```
 KLIENT (proces gry albo klient testowy w trybie gry)
 ┌───────────────────────────────────────────────────────────────────────────┐
 │ C#: MultiEngine.Auth (me.auth)                                            │
 │   Auth.LoginAsync(...)  ── IAuthProvider.Client (dev, guest, ticket,      │
 │   Auth.State/Account        oidc, steam, webhook, pakiety użytkownika)    │
 │   SecureStore (DPAPI / plik 0600)  ←  refresh token, bilet sesji          │
 │                   ▲ poll "client.poll" / zdarzenia welcome, rejected      │
 ├───────────────────┼───────────────────────────────────────────────────────┤
 │ C++: ClientHost   │ ICredentialSource                                     │
 │   Offline ─► Connecting ─► Authenticating ─► Connected ─► Closed          │
 │   (kod gry działa)        Hello(provider, credential)                     │
 └───────────────────────────────┬───────────────────────────────────────────┘
                                 │ ENet / pamięć
 SERWER                          ▼
 ┌───────────────────────────────────────────────────────────────────────────┐
 │ C++: ServerHost — połączenie: WaitingHello ─► Verifying ─► Welcomed       │
 │   limity czasu, nic poza Hello do czasu Welcome, konto przy połączeniu,   │
 │   IServerAuthenticator::begin(...)  ◄── completeAuth(...) (dowolny wątek, │
 │                                         kolejka, zdejmowana w tick())     │
 ├───────────────────┬───────────────────────────────────────────────────────┤
 │ C#: me.auth       ▼ "server.begin" (packageRequest, wraca od razu)        │
 │   AuthServer: dostawca.VerifyAsync ─► mapowanie konta ─► bany ─►          │
 │   IPlayerAdmission (gra) ─► NativeApi.processAuthComplete                 │
 │   bilet sesji (HMAC) dla ponownych połączeń                               │
 └───────────────────────────────────────────────────────────────────────────┘
```

### 2.1 Pakiety

| Pakiet | Konteksty | Co zawiera |
|---|---|---|
| `me.auth` | server, client, editor | Rdzeń C# (`MultiEngine.Auth`): abstrakcja dostawcy, konfiguracja, potok serwera (weryfikacja → bany → hooki gry), API klienta (`Auth`), bezpieczny magazyn, bilety sesji, dostawcy `dev`, `guest`, `session`. Edytor (C++): Project Settings → Auth, okno Players (konta). Sample logowania. |
| `me.auth.ticket` | server, client | Bilety silnika: JWT ES256 z kluczem publicznym w ustawieniach; klient bierze bilet z usługi kont (`/api/login`, `/api/refresh`). Narzędzie do generowania pary kluczy. |
| `me.auth.oidc` | server, client | Weryfikator JWT/OIDC (discovery, JWKS z cache i rotacją, RS/PS/ES), presety (Supabase, Firebase, Auth0, Keycloak, Cognito, EOS Connect, Google, Apple). Klient: Authorization Code + PKCE w systemowej przeglądarce z przekierowaniem na loopback, device code flow, pass-through. |
| `me.auth.webhook` | server, client | Serwer wysyła poświadczenie na URL (HTTPS) i dostaje decyzję + AccountId. Klient: pass-through (gra podaje bajty). |
| `me.auth.steam` | server, client | Klient: `GetAuthTicketForWebApi` przez P/Invoke płaskiego API Steam. Serwer: `ISteamUserAuth/AuthenticateUserTicket` (Web API), ownership / VAC / ban wydawcy w claims. |
| `templates/services/AccountService` | — | Usługa kont (ASP.NET Core minimal API) do skopiowania i hostowania: rejestracja, logowanie, odświeżanie, maile, reset hasła, wydawanie biletów ES256. Strona przykładowa. |

Pakiety dostawców zależą od `me.auth`. Dostawca to klasa C# implementująca `IAuthProvider` (patrz 2.4),
znajdowana w typach pakietów i gry (`ManagedPackage.OnTypesLoaded`), więc pakiet użytkownika dodaje
dostawcę bez zmian w rdzeniu.

### 2.2 Protokół (wersja 4)

Klient → serwer (reliable):
```
Hello      u32 version, u64 schemaHash, string provider, blob credential (≤ 16 KiB)
```
Serwer → klient (reliable):
```
Welcome    varuint clientId, varuint tickRate, string accountId, string displayName,
           blob sessionTicket (może być pusty)
Reject     string code, string reason, string details (JSON, np. {"accepted":["steam","ticket"]})
```

* `provider` pusty = klient bez dostawcy (projekt bez `me.auth`). Serwer bez weryfikatora przyjmuje każdego
  (jak dziś); serwer z weryfikatorem odrzuca pusty dostawca kodem `provider_not_accepted` i listą dostawców.
* Kody odmowy (stałe, do tłumaczenia w UI): `version`, `schema`, `server_full`, `no_map`, `provider_not_accepted`,
  `auth_failed`, `auth_expired`, `auth_unavailable`, `auth_timeout`, `auth_not_configured`, `banned`,
  `not_whitelisted`, `rejected` (hook gry), `duplicate_login`, `kicked`, `shutdown`. `reason` to tekst dla człowieka
  (po angielsku lub z `IPlayerAdmission`), klient pokazuje przetłumaczony tekst kodu, a `reason` jako szczegół.
* `Reject` jest też używany przy wyrzuceniu po `Welcome` (kod `kicked`), więc stare `kick(client, reason)` daje `kicked`.
* Stany połączenia na serwerze: `WaitingHello` (limit `ServerSettings::helloTimeout`, domyślnie 10 s — klient
  łączy się dopiero z gotowym poświadczeniem), `Verifying` (limit `authTimeout`, domyślnie 15 s), `Welcomed`.
  Do `Welcome` serwer odrzuca wszystko poza `Hello`; drugie `Hello` w trakcie weryfikacji rozłącza.
  Połączeń bez `Welcome` może być najwyżej `maxPendingConnections` (domyślnie 64) — reszta jest rozłączana od razu.
* Weryfikacja nigdy nie blokuje ticka: `IServerAuthenticator::begin` wraca od razu, wynik przychodzi przez
  `ServerHost::completeAuth` z dowolnego wątku (kolejka pod mutexem), zdejmowany na początku `tick()`.
  Rozłączenie w trakcie weryfikacji → `IServerAuthenticator::cancel`, spóźniony wynik jest ignorowany
  (połączenie ma numer `ClientId`, który nie wraca).

### 2.3 Klient: faza offline i źródło poświadczeń

`ClientHost` dostaje drugi konstruktor z **fabryką transportu** (`std::function<unique_ptr<ITransport>(string*)>`)
i opcjonalne **źródło poświadczeń** (`ICredentialSource`, z `IGameModule::createCredentialSource`):

```
Offline ──(źródło: Ready)──► Connecting ──(transport Connected)──► Authenticating ──Welcome──► Connected
   ▲ kod gry działa (OnTick, systemy pakietów, UI)                       │ Reject
   └── źródło: NeedsUser (ekran logowania)                               ▼
                                                                       Closed (code, reason)
```

* Bez źródła (projekt bez `me.auth`) klient łączy się od razu i wysyła pusty dostawca — zachowanie jak dziś.
* W fazie `Offline` działa kod gry (`OnTick`, systemy natywne pakietów: UI, dźwięk), ale nie sieć: `Net.Self` jest
  `None`, wysłane RPC czekają w kolejce i idą po `Welcome` (tak jak dziś RPC wysłane z `OnStart`). Kod gry nie działa
  w `Connecting`/`Authenticating` (jak dziś przed `Welcome`).
* Źródło poświadczeń jest pytane co klatkę w fazie `Offline` (`Pending` — np. zapytanie do usługi, `NeedsUser` — ekran
  logowania, `Ready`, `None` — bez uwierzytelniania). Klient zrobiony z gotowym transportem (testy, stary konstruktor)
  pyta dopiero po połączeniu transportu i wysyła `Hello`, gdy poświadczenie jest gotowe (limit `helloTimeout` serwera).
* `ClientHost::phase()`, `rejectCode()`, `rejectReason()` — dla pętli klienta i C#.
* Pętla klienta (`runtime/client/main.cpp`) po `Closed` tworzy klienta od nowa po 3 s (jak dziś). Po odmowie
  uwierzytelnienia `me.auth` unieważnia sesję, więc nowy klient zostaje w `Offline` z ekranem logowania i błędem,
  zamiast w pętli łączyć się ponownie.
* Tryb gry: fabryka transportu zapisuje, który klient testowy jest którym łączem (dziś zakłada kolejność).

### 2.4 C#: dostawca, konto, API

```csharp
public interface IAuthProvider
{
    string Id { get; }                       // "dev", "steam", "oidc", "ticket", "webhook", "guest", "session", własne
    // serwer: poświadczenie → konto albo odmowa (nigdy nie blokuje: async)
    Task<AuthResult> VerifyAsync(AuthRequest request, CancellationToken cancel);
    // klient: zdobycie poświadczenia (null = trzeba zalogować się interaktywnie)
    Task<Credential?> AcquireAsync(AuthClientContext context, CancellationToken cancel);
}
```
* Konfiguracja dostawcy to obiekt JSON z `ProjectSettings/Auth.json` (`providers.<id>`), z `${ZMIENNA}`.
* `Account` (w `Engine.Managed`, bo `Player` tam jest): `AccountId` (`<dostawca>:<id>`, np. `steam:76561198…`,
  `oidc:https://issuer|sub`, `me:<guid>`, `guest:<id>`, `dev:1`), `DisplayName`, `Provider`, `Claims`
  (`IReadOnlyDictionary<string,string>`), `AuthenticatedAt`. Źródłem prawdy jest C++ (`ServerHost` trzyma konto
  przy połączeniu: kanał admina i edytor je widzą); C# czyta przez `NativeApi.processAccount`.
* `player.Account` (`Account?`): na serwerze — konto gracza (null, gdy projekt nie ma `me.auth`).
* Serwer, gra: `IPlayerAdmission` — klasa gry z `Task<Admission> AdmitAsync(Account, AdmissionContext)`
  (bany własne, whitelista, limit miejsc, wersja klienta). Wbudowane: lista banów (`Auth.Bans`, plik
  `Saved/Auth/bans.json`, wymienny `IBanStore`), whitelista i limit kont z ustawień, `duplicateLogin`
  (`kick-old` / `reject-new` / `allow`).
* Zdarzenie: `GlobalSystem.OnPlayerConnected` dostaje gracza już z kontem (handshake = uwierzytelnienie);
  dodatkowo `AuthServer.Authenticated` (event .NET, wątek serwera) — przed wejściem na mapę.
* Łączenie kont (etap późniejszy, zaprojektowane): tabela `account_links (provider_account_id PK, account_id,
  linked_at)` w bazie gry, `IAccountLinker` w potoku po weryfikacji podmienia `AccountId` na konto gry.
  Rdzeń ma już punkt w potoku (`IAccountMapper`), domyślnie tożsamość.
* Klient: `Auth.LoginAsync(provider?, AuthLoginOptions?)`, `Auth.LoginWithPasswordAsync(email, password)`
  (dla `ticket`), `Auth.LogoutAsync()`, `Auth.State` (`SignedOut`, `SigningIn`, `SignedIn`, `Failed`),
  `Auth.Account`, `Auth.LastError` (kod + tekst), `Auth.StateChanged`. W trybie gry stan jest per klient testowy.
  Odświeżanie tokenu: dostawcy z refresh tokenem odświeżają przy `AcquireAsync`.
* Bezpieczny magazyn (`SecureStore`): Windows — DPAPI (`CryptProtectData`, zakres użytkownika, P/Invoke
  `crypt32`); Linux/macOS — plik w folderze danych użytkownika z prawami `0600`, zaszyfrowany kluczem z pliku
  `0600` obok (ochrona przed przypadkowym wyciekiem, nie przed procesem tego samego użytkownika) — opisane
  w dokumentacji jako fallback. Nigdy w `Prefs`.

### 2.5 Ustawienia (`ProjectSettings/Auth.json`)

```json
{
  "editor": { "providers": ["dev"] },
  "build":  { "providers": ["steam", "ticket"], "allowDev": false, "allowGuest": false },
  "dev": { "accounts": ["Gracz 1", "Gracz 2", "Gracz 3", "Gracz 4"] },
  "session": { "lifetime": 600, "key": "${GAME_SESSION_KEY}" },
  "admission": { "whitelist": [], "maxAccounts": 0, "duplicateLogin": "kick-old" },
  "client": { "providers": ["session", "steam", "ticket"], "autoLogin": true },
  "providers": {
    "steam":  { "appId": 480, "webApiKey": "${STEAM_WEB_API_KEY}", "identity": "multi-engine" },
    "ticket": { "issuer": "https://konta.example.com", "audience": "moja-gra", "publicKey": "-----BEGIN PUBLIC KEY-----…",
                "serviceUrl": "https://konta.example.com" },
    "oidc":   { "preset": "supabase", "issuer": "https://xyz.supabase.co/auth/v1", "audience": "authenticated" }
  }
}
```
* `editor` = tryb gry, `build` = serwer dedykowany i klient buildu (klient czyta tylko to, co nie jest sekretem).
* Serwer: `--auth-providers steam,ticket`, `--allow-dev`, `ME_AUTH_PROVIDERS` nadpisują profil build;
  `${ZMIENNA}` w dowolnym tekście dostawcy.
* `dev` w buildzie: odrzucany kodem `provider_not_accepted`, chyba że `allowDev` / `--allow-dev`.
* Sekrety (klucz Web API Steam, sekret webhooka, klucz biletów sesji) są tylko po stronie serwera: build klienta
  dostaje sekcję `Auth` z usuniętymi polami serwerowymi (lista pól w dostawcy: `ServerOnlyFields`).

### 2.6 Bilet sesji (ponowne połączenie)

Po udanym uwierzytelnieniu serwer wydaje bilet `session` (HMAC-SHA256, klucz losowy na proces albo
`session.key` dla wielu serwerów, ważność `session.lifetime`, domyślnie 10 min) z kontem i czasem. Klient
trzyma go w pamięci (i w magazynie, jeśli `persist`), a przy ponownym połączeniu próbuje najpierw `session`;
odmowa `auth_expired` → zwykły dostawca. Przejścia między mapami i instancjami nie wymagają nic (połączenie
zostaje, konto jest przy połączeniu).

### 2.7 Przepływy

**Steam.** Klient: `SteamAPI_Init` → `GetAuthTicketForWebApi(identity)` → callback `GetTicketForWebApiResponse_t`
(manual dispatch) → bilet hex → `Hello("steam", bilet)`. Serwer: `GET https://partner.steam-api.com/ISteamUserAuth/AuthenticateUserTicket/v1/?key&appid&ticket&identity`
→ `steamid`, `ownersteamid`, `vacbanned`, `publisherbanned` → `steam:<steamid>`; nazwa: `ISteamUser/GetPlayerSummaries`
(opcjonalnie, `personaName`), claims `steam.owner`, `steam.vac`, `steam.publisherBanned`, `steam.familyShared`.
*Dlaczego Web API, a nie `BeginAuthSession`:* nie wymaga SteamGameServer (logowania serwera do Steam, biblioteki
natywnej na serwerze, portów Steam) — działa z każdego serwera z dostępem do HTTPS; `BeginAuthSession` daje
dodatkowo powiadomienia o zmianie licencji w trakcie gry, co jest opisane jako rozszerzenie.

**BaaS / OIDC (Supabase, Firebase, Auth0, Keycloak, Cognito, EOS Connect).** Klient zdobywa id/access token
(PKCE w przeglądarce, device code, albo SDK usługi przez pass-through: `Auth.LoginWithTokenAsync("oidc", token)`)
→ `Hello("oidc", jwt)`. Serwer: discovery (`/.well-known/openid-configuration`) albo `jwksUri` → klucze z cache
(odświeżane przy nieznanym `kid`, nie częściej niż co 30 s), sprawdza `iss`, `aud`, `exp`, `nbf`, `iat` z tolerancją
zegara, algorytm z listy dozwolonych (nigdy `none`/HS z kluczem publicznym) → `oidc:<iss>|<sub>` (albo `idPrefix`
presetu, np. `firebase:<uid>`).

**Własne konta (usługa kont).** Strona www / gra: `POST /api/login` (email, hasło) → refresh token (do magazynu)
+ bilet gry (JWT ES256, 5 min, `aud` = id gry, `jti`) → `Hello("ticket", jwt)`. Serwer gry: tylko klucz publiczny,
sprawdza podpis, `aud`, `exp`, `jti` (cache powtórzeń do końca ważności) → `me:<guid>`. Odświeżenie: `POST
/api/refresh` (rotacja refresh tokenu).

**Webhook (PlayFab, własny backend bez JWT).** `Hello("webhook", bajty)` → serwer: `POST <url>` `{token, provider,
gameId}` z nagłówkiem `Authorization: Bearer ${SECRET}` → `{ok, accountId, displayName, claims}`. Limit czasu,
ponowienia, cache odpowiedzi (TTL).

**Gość / LAN.** `guest`: losowe id urządzenia w magazynie + nick → `guest:<id>`. Domyślnie wyłączony w buildzie.

**Kilka naraz.** Klient próbuje dostawców w kolejności `client.providers` (np. `session`, `steam` jeśli Steam działa,
potem `ticket` z zapisanym refresh tokenem); jeśli żaden nie da poświadczenia bez interakcji → ekran logowania.

### 2.8 Model zagrożeń

| Zagrożenie | Obrona |
|---|---|
| Podsłuch poświadczenia (ENet bez szyfrowania) i powtórzenie | Bilety krótkie (ticket 5 min, Steam ~ jednorazowy, sesja 10 min), `aud` = gra, `jti`/bilet sesji jednorazowe w cache powtórzeń. Refresh tokeny i hasła nigdy nie idą przez ENet. Szyfrowanie transportu (DTLS / klucz sesji z handshake) — późniejszy etap, opisany w dokumentacji. |
| Fałszywe konto | Serwer nigdy nie bierze tożsamości od klienta: tylko z poświadczenia zweryfikowanego kryptograficznie albo przez usługę. |
| Algorytm `none` / pomylenie kluczy | Lista dozwolonych algorytmów per dostawca, klucze wybierane po `kid` i typie. |
| DoS handshake | `maxPendingConnections`, limity czasu, limit rozmiaru poświadczenia (16 KiB), weryfikacja asynchroniczna. |
| Wyciek sekretów | `${ZMIENNA}`, pola serwerowe usuwane z buildu klienta, sekrety maskowane w logach. |
| `dev` w produkcji | Odrzucany w buildzie bez jawnej flagi; ostrzeżenie w logu przy starcie z flagą. |
| Usługa kont: zgadywanie haseł, enumeracja | Argon2id, limity prób na konto i IP, blokady czasowe, jednakowe odpowiedzi. |

---

## 3. Etapy

| # | Etap | Zakres |
|---|---|---|
| 1 | Handshake | protokół 4, stany połączenia, limity czasu, `IServerAuthenticator`, konto przy połączeniu, kody `Reject`, `ClientHost` offline + źródło poświadczeń, `IGameModule`, PlaySession, runtime, testy C++ |
| 2 | Rdzeń `me.auth` | most C# (NativeApi 13), `Account`/`player.Account`, konfiguracja, potok serwera, bany, `IPlayerAdmission`, `dev`/`guest`/`session`, API klienta `Auth`, `SecureStore`, testy C#, docs `me.database` |
| 3 | Dostawcy JWT i webhook | `me.auth.ticket`, `me.auth.oidc` (+ presety, PKCE, device code), `me.auth.webhook`, testy (lokalny JWKS, powtórzenia, wygaśnięcie) |
| 4 | Steam | `me.auth.steam` (P/Invoke klienta, Web API serwera), testy bez Steama (atrapa API) |
| 5 | Usługa kont | `templates/services/AccountService`, maile (SMTP, Postmark, Resend, plik), strona przykładowa, test end-to-end |
| 6 | Edytor, admin, UI, dokumentacja | Project Settings → Auth, okno graczy, admin `sessions`/`ban`/`unban`/`bans`, MCP, sample logowania, locales, przewodnik, README |

---

## 4. Decyzje i zmiany planu w trakcie

* **ES256 zamiast Ed25519** — patrz 1.3; weryfikator OIDC przyjmuje RS256/384/512, PS256/384/512, ES256/384/512.
* **Logowanie przed połączeniem** — patrz 2.3.
* **Weryfikacja w C#**, C++ zna tylko stany i interfejs — patrz 1.4.
* **`me.auth` wyłączony domyślnie** — patrz 1.7.
* **Sample logowania w `me.auth`** — patrz 1.6.
* **Etap 1 — handshake**: interfejsy w `me/replication/Auth.h` (`PlayerAccount`, `AuthRequest`, `AuthDecision`,
  `IServerAuthenticator`, `ICredentialSource`, kody `reject::k*`). `IInstanceHost::accountOf` (domyślnie null), więc
  instancje i C# czytają konto bez znajomości `ServerHost`. Serwer bez weryfikatora przyjmuje każdego bez konta;
  z weryfikatorem pusty dostawca też idzie do weryfikatora (to on odmawia kodem `provider_not_accepted`).
  `kick()` = `reject(..., "kicked", ...)`. Po `Reject` serwer nie czyta już nic od tego połączenia. Rozłączenie
  w trakcie weryfikacji → `cancel`, po `Welcome` → `ended`. `~ServerHost` niszczy weryfikator jako pierwszy (wynik
  z innego wątku nie trafi do znikającego serwera). Klient po odmowie wywołuje `onDisconnected` także bez `Welcome`
  (jak wcześniej), ale nie po samym zerwaniu połączenia przed `Welcome`.
* **Odcisk replikacji** (`testReplicationFingerprint`) zmienił się celowo: `Welcome` niesie konto, a klienci trybu gry
  łączą się przy pierwszym `update` (gdy mają poświadczenie), klatkę później — 150 snapshotów zamiast 151.

* **Etap 2 — most C# ↔ C++**: bez nowych `ManagedExports`. Weryfikator (`ManagedAuth.cpp` w me.scripting.dotnet)
  rozmawia z C# przez istniejący `packageRequest("me.auth", json)` (operacje `server.start/begin/cancel/ended/admin/stop`,
  `client.start/poll/welcomed/rejected/stop`; poświadczenia i bilety w base64), a werdykt wraca przez nowe
  `NativeApi.processAuthComplete` (v13). Serwery, do których C# może wysłać werdykt, są w rejestrze pod mutexem —
  werdykt dla zatrzymanego serwera (koniec trybu gry) jest odrzucany. Pozostałe funkcje v13: `processAccount`,
  `clientAccount`, `processReject` (ban, podwójne logowanie), `clientDisconnect` (wylogowanie, `ClientNet.Disconnect`).
* **`player.Account` w `OnPlayerDisconnected`**: `ServerHost` trzyma konto wychodzącego gracza (`leaving_`) na czas
  powiadomień, bo to tam gra zapisuje dane gracza.
* **Dostawca `session` nie jest klasą** — klucz biletów należy do procesu serwera, więc obsługuje go potok
  (`ServerAuth`), a po stronie klienta `ClientAuth` (bilet w pamięci procesu: przeżywa ponowne tworzenie klienta przez
  pętlę klienta gry, nie przeżywa restartu gry). Format: `v1.<payload base64url>.<HMAC-SHA256>`.
* **Zdarzenie „gracz uwierzytelniony”**: `AuthServer.PlayerAuthenticated` (wątek roboczy, przed `Welcome`); dla kodu gry
  właściwym miejscem jest `GlobalSystem.OnPlayerConnected`, gdzie `player.Account` już jest. Na kliencie zamiast zdarzenia
  `Auth.Version` (licznik zmian) — zdarzenie z wątku roboczego kusiłoby do dotykania World.
* **Reguły gry (`IPlayerAdmission`) i mapowanie kont (`IAccountMapper`) działają poza wątkiem serwera** (mogą czekać
  na bazę); dokumentacja mówi, że World nie, `Db` tak.
* **Ustawienia handshake** (`helloTimeout`, `authTimeout`, `maxPendingConnections`) są w Project Settings → Network.
* **Opcje serwera bez wartości** (`--allow-dev`, `--allow-guest`) — `GameRuntime::managedArgs` zna teraz przełączniki.

* **Etap 3 — wspólny weryfikator JWT w rdzeniu** (`Jwt`, `JwtKey`, `JwtRules`, `JwtValidator`, `JwksCache`): używają go
  `ticket`, `oidc` i dostawcy gier. Odrzuca `none` i HS* z kluczem publicznym (pomylenie kluczy); HS256 tylko z
  sekretem ustawionym po stronie serwera (`jwtSecret`, starsze projekty Supabase).
* **OIDC po stronie klienta**: oprócz PKCE w przeglądarce (przekierowanie na 127.0.0.1 przez surowy `TcpListener` —
  `HttpListener` na Windows wymaga rezerwacji URL) i device code doszło logowanie e-mailem i hasłem dla presetów
  `supabase` i `firebase` (ich REST API), bo tak loguje się większość gier na tych usługach.
* **Device code** pokazuje kod przez `AcquireContext.ShowPrompt` → `Auth.Prompt`.
* **`me.auth.webhook` ma tryb `playfab`** (Server API `AuthenticateSessionTicket`), więc PlayFab nie wymaga własnego
  backendu.
* **Ciała JSON z długością** (`AuthHttp.Json`), nie chunked — część backendów serverless nie przyjmuje chunked.
* **Preset EOS nie sprawdza wystawcy** (klucze są Epic, `aud` = client id); dokumentacja mówi, jak go dodać.

* **Etap 4 — Steam w C#**: płaskie API (`SteamAPI_InitFlat` z SDK 1.58+, fallback `SteamAPI_Init`; akcesory
  `SteamUser_v023/v022/v021`; callbacki przez manual dispatch) przez `NativeLibrary` i wskaźniki funkcji. Bibliotekę
  wskazuje `sdkPath` / `library` / `ME_STEAMWORKS_SDK` albo leży obok gry. `SteamAppId` ustawiany procesowi, gdy gra
  nie jest uruchomiona ze Steama (bez `steam_appid.txt`). Gra z własnym Steamworks.NET: `initSteam: false` i
  przekazanie biletu. Serwer: Web API (`partner.steam-api.com` domyślnie), nazwa z `GetPlayerSummaries`, bany wydawcy
  odrzucane domyślnie, VAC i family sharing na życzenie. `BeginAuthSession` — opisane jako możliwe rozszerzenie.
  Test z App ID 480 działa, gdy ustawione jest `ME_TEST_STEAM_SDK` (i opcjonalnie `STEAM_WEB_API_KEY`).
* **Linki między stronami pakietów**: `package:me.auth` (konwencja generatora dokumentacji).

* **Etap 5 — usługa kont**: ASP.NET Core minimal API, ADO.NET z tymi samymi sterownikami co `Engine.DatabaseDrivers`
  (wersje przypięte tak samo), Argon2id z NuGet `Konscious.Security.Cryptography.Argon2` (MIT; .NET nie ma Argon2).
  Oprócz biletu i refresh tokenu logowanie daje `accessToken` (JWT, 15 min, audience `<PublicUrl>#account`) dla stron
  witryny (`/api/me`, zmiana hasła i maila, usunięcie konta). Rotacja refresh tokenów z wykrywaniem ponownego użycia
  (wylogowanie wszędzie). Blokada po błędnych hasłach liczona w pamięci per e-mail także dla nieistniejących adresów
  (brak enumeracji) + limit per IP z wbudowanego rate limitera. Linki z maili prowadzą do stron (`confirm.html`,
  `reset.html`), które robią POST — GET nie zużywa tokenu (skanery poczty otwierają linki). Amazon SES przez SMTP
  zamiast własnego podpisu SigV4. Test end-to-end w `tests/AccountService.Tests` (poza szablonem, bo szablon się
  kopiuje), uruchamiany przez `build.bat test` / `build.sh test`.

* **Etap 6 — admin**: `sessions`, `ban`, `unban`, `bans` w kanale admina i konsoli trafiają do
  `IServerAuthenticator::adminCommand` (bany są w C#, w `me.auth`); `status` pokazuje konto każdego gracza. Okno
  Instances pokazuje konto i dostawcę przy graczu i ma menu „Ban...”. Narzędzia MCP: `list_sessions`, `ban_account`,
  `unban_account`, `list_bans` (nazwy z prefiksem obszaru, bo `ban` samo w sobie jest niejednoznaczne).
* **Etap 6 — build gry**: `GameBuildInput::packageRequest`; dla każdej strony me.auth zwraca sekcję Auth (klient bez
  `ServerOnlySettings` dostawców i bez `session.key`) i pliki dostawców (`IAuthProvider.BuildFiles`: biblioteka Steam
  obok klienta). Brak SDK Steam przy włączonym Steam przerywa build z komunikatem.
* **`EditorContext::packageRequest`** — ogólny kanał do C# pakietu (`databaseRequest` stał się jego szczególnym
  przypadkiem).
* **Sample logowania** wymaga `me.ui` i `me.auth.ticket` (rejestracja i reset hasła przez `TicketAccounts`); przyciski
  Steam / przeglądarka / gość pokazują się tylko, gdy projekt ma tych dostawców. `ui_tests` sprawdza teraz, że
  wszystkie dokumenty UI w samplach pakietów wczytują się bez ostrzeżeń.
* **Test integracyjny z .NET** (`tests/managed_auth_tests.cpp`): prawdziwy `ManagedModule` z `MultiEngine.Auth`,
  sesja trybu gry z dwoma klientami (konta dev z ustawień), ban przez ścieżkę admina → klient dostaje `banned`.
* **Nie zrobione / do rozważenia później**: szyfrowanie transportu (opisane w bezpieczeństwie), `BeginAuthSession`
  dla Steam (powiadomienia o licencji w trakcie gry), systemowy keyring na Linuksie/macOS, gotowa implementacja
  łączenia kont (jest punkt `IAccountMapper` i przykład tabeli w dokumentacji).

---

## Postęp

- [x] 1. Handshake
- [x] 2. Rdzeń `me.auth`
- [x] 3. Dostawcy JWT i webhook
- [x] 4. Steam
- [x] 5. Usługa kont
- [x] 6. Edytor, admin, UI, dokumentacja
