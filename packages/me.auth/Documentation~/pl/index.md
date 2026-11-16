# Konta i logowanie

Kim są gracze. Serwer sprawdza każdego gracza **w handshake**, zanim wejdzie na jakąkolwiek mapę, a kod gry dostaje `player.Account`: stałe `AccountId`, nazwę do wyświetlenia, dostawcę, który je sprawdził, i jego claims. Serwer nigdy nie bierze nazwy przysłanej przez klienta.

Sposoby logowania to **dostawcy** i kilku może działać naraz. Silnik ma:

| Dostawca | Pakiet | Do czego |
|---|---|---|
| `dev` | me.auth | tryb gry: każdy klient testowy to od razu „Player 1”, „Player 2”, ..., bez logowania |
| `guest` | me.auth | nick i losowe id urządzenia (LAN, co-op, „graj bez konta”) |
| `session` | me.auth | ponowne połączenie z biletem, który serwer dał przy ostatnim logowaniu (zawsze włączony) |
| `ticket` | me.auth.ticket | własne konta silnika (usługa kont: e-mail, hasło, potwierdzanie maila) |
| `oidc` | me.auth.oidc | usługi OpenID Connect / JWT: Supabase, Firebase, Auth0, Keycloak, Cognito, EOS Connect, Google, Apple |
| `webhook` | me.auth.webhook | własny backend (albo PlayFab): serwer pyta podany URL |
| `steam` | me.auth.steam | konta Steam |
| własny | twój pakiet albo skrypty | klasa implementująca `IAuthProvider` |

Pakiet jest **domyślnie wyłączony**: projekt bez niego działa jak dotąd (serwer przyjmuje każdego, `player.Account` jest null). Włącz go w Okno → Menedżer pakietów; tryb gry loguje wtedy każdego klienta testowego kontem dev, więc w pracy nic się nie zmienia, a buildy gry wymagają skonfigurowanego dostawcy.

## Przykład użycia

```csharp
// Scripts/Server/Profiles.cs: dane gracza według konta
public sealed class Profiles : ServerSystem
{
    public override async void OnPlayerConnected(Player player)
    {
        var account = player.Account!;                                   // sprawdzone w handshake
        var profile = await Db.LoadOrCreateAsync<Profile>(account.AccountId);
        profile.Name = account.DisplayName;
        Log.Info($"{account.DisplayName} ({account.AccountId}, {account.Provider}) dołączył");
    }
}

// Scripts/Server/OnlyConfirmed.cs: reguła gry, kto może wejść
public sealed class OnlyConfirmed : IPlayerAdmission
{
    public Task<Admission> AdmitAsync(Account account, AdmissionContext context, CancellationToken cancel) =>
        Task.FromResult(account.Claim("email_verified") == "false"
            ? Admission.Deny("Najpierw potwierdź adres e-mail.")
            : Admission.Allow);
}

// Scripts/Client/LoginScreen.cs: ekran logowania klienta (działa, zanim klient się połączy)
public sealed class LoginScreen : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Net.Self.IsValid) return;                                    // połączony: bez ekranu logowania
        if (Auth.State == AuthState.Failed) ShowError(Auth.LastError!.Text);
    }

    async void OnLogin(string email, string password)
    {
        var result = await Auth.LoginWithPasswordAsync(email, password);  // łączy się, gdy się uda
        if (!result.Succeeded) ShowError(result.Error!.Text);
    }
}
```

Sample **Login Screen** (Menedżer pakietów → me.auth → Samples) to kompletny ekran logowania zrobiony w me.ui.

## Jak to działa

1. Klient startuje **offline**. Loguje się po cichu, jeśli może: bilet sesji z ostatniego połączenia, Steam, zapisany refresh token. Jeśli nie, kod gry działa bez serwera i pokazuje ekran logowania, który woła `Auth.LoginAsync` (albo `LoginWithPasswordAsync`, `LoginWithTokenAsync`, `LoginAsGuestAsync`).
2. Z poświadczeniem klient łączy się i wysyła je w handshake (`Hello`).
3. Serwer sprawdza je **bez zatrzymywania się**: dostawca weryfikuje je na wątku roboczym (podpis, zapytanie do Steam albo usługi), potem twój `IAccountMapper`, bany, whitelista i limity, twoje reguły `IPlayerAdmission` i reguła podwójnego logowania. Do tego czasu serwer nie przyjmuje od tego połączenia nic innego; po `authTimeout` (Project Settings → Network, 15 s) rezygnuje.
4. Klient jest wpuszczany (`Welcome` z kontem i biletem sesji) albo odrzucany (`Reject` z kodem). `GlobalSystem.OnPlayerConnected`, a potem `ServerSystem.OnPlayerConnected` mapy startowej widzą już `player.Account`.

Odrzucony klient pokazuje powód (`Auth.LastError.Text`, po polsku albo angielsku: „To konto jest zablokowane.”, „Logowanie wygasło. Zaloguj się ponownie.”) i zostaje na ekranie logowania zamiast łączyć się w pętli. Tak samo klient, któremu serwer nigdy nie odpowiada (nic nie działa pod adresem, zapora): `server_unreachable`, „Serwer nie odpowiada. Sprawdź jego adres i czy działa.”

## Ustawienia

Project Settings → Auth (`ProjectSettings/Auth.json`):

```json
{
  "gameId": "moja-gra",
  "editor": { "providers": ["dev"] },
  "build":  { "providers": ["steam", "ticket"], "allowDev": false, "allowGuest": false },
  "client": { "providers": ["session", "steam", "ticket"] },
  "dev": { "accounts": ["Ala", "Ola", "Ewa"] },
  "session": { "lifetime": 600, "key": "${GAME_SESSION_KEY}" },
  "admission": { "whitelist": [], "maxAccounts": 0, "duplicateLogin": "kick-old" },
  "verifyTimeout": 12,
  "providers": {
    "steam":  { "appId": 480, "webApiKey": "${STEAM_WEB_API_KEY}" },
    "ticket": { "serviceUrl": "https://konta.example.com", "publicKey": "..." }
  }
}
```

| Ustawienie | |
|---|---|
| `gameId` | id gry: audience, dla którego muszą być wydane tokeny (domyślnie nazwa produktu jako slug) |
| `editor` / `build` | dostawcy, których przyjmuje serwer: w trybie gry / na serwerach gry. Bez ustawień tryb gry używa `dev` |
| `build.allowDev`, `build.allowGuest` | `dev` i `guest` pozwalają każdemu podać się za dowolne konto: serwery gry ich nie przyjmują, chyba że jawnie pozwolono |
| `client.providers` | co klient próbuje po cichu, po kolei (domyślnie `session`, potem dostawcy serwera) |
| `dev.accounts` | nazwy kont dev (`dev:1` to pierwsze); domyślnie „Player 1”, „Player 2”, ... |
| `session.lifetime`, `session.key` | jak długo bilet sesji pozwala wrócić (s) i klucz wspólny dla serwerów dzielących graczy (bez niego każdy proces serwera ma własny) |
| `admission.whitelist` | tylko te id kont mogą wejść (pusta: wszyscy) |
| `admission.maxAccounts` | najwyżej tylu graczy (0: tylko Network → max clients) |
| `admission.duplicateLogin` | to samo konto drugi raz: `kick-old` (domyślnie), `reject-new`, `allow` |
| `verifyTimeout` | ile sekund może trwać weryfikacja dostawcy (mniej niż Network → auth timeout) |
| `providers.<id>` | ustawienia dostawcy (patrz jego pakiet) |

`${NAZWA}` w każdym tekście `providers` i w `session.key` to zmienna środowiskowa NAZWA: klucze i sekrety zostają poza projektem (i gitem). Ustawienia, które dostawca oznacza jako tylko dla serwera (klucze API, sekrety), nie trafiają do buildu klienta.

Linia poleceń serwera dedykowanego nadpisuje profil build: `--auth-providers steam,ticket` (albo zmienna `ME_AUTH_PROVIDERS`), `--allow-dev`, `--allow-guest`.

## Serwer

- `player.Account` (`Account?`): `AccountId` („steam:7656...”, „oidc:https://issuer|sub”, „me:&lt;guid&gt;”, „guest:...”, „dev:1”), `DisplayName` (może się zmieniać między sesjami: nigdy klucz), `Provider`, `Claims`, `Claim(nazwa)`, `LocalId` (id bez prefiksu). Na serwerze jest dla każdego gracza, także w `OnPlayerDisconnected`; na kliencie tylko dla niego samego (`Net.Self.Account`).
- `IPlayerAdmission`: klasa gry (dowolnie wiele, kolejność wg `Order`), która może odrzucić gracza: `Admission.Deny(powód, kod)`. Działa poza wątkiem serwera; `Db` działa, World nie.
- `IAccountMapper`: jedno konto gry, kilka sposobów logowania (Steam na PC, konta silnika na www). Zamienia konto dostawcy na konto gry; zwykle przez tabelę `account_links (konto dostawcy → konto gry)` w bazie gry.
- `AuthServer.Bans`: `Add(accountId, powód, czas)`, `Remove`, `Find`, `All`. Ban wyrzuca konto tam, gdzie gra. Trzymane w `Saved/Auth/bans.json` (w buildach obok serwera); klasa gry implementująca `IBanStore` trzyma je gdzie indziej (w bazie, wspólne dla wszystkich serwerów).
- `AuthServer.PlayerAuthenticated`: zdarzenie po sprawdzeniu gracza, przed wejściem (na wątku roboczym).
- Kanał admina i konsola serwera: `sessions` (kto gra jakim kontem), `ban <konto | gracz> [czas] [powód]`, `unban <konto>`, `bans`.

## Klient

- `Auth.State` (`SignedOut`, `SigningIn`, `SignedIn`, `Failed`), `Auth.Version` (rośnie przy każdej zmianie: przerysuj ekran logowania), `Auth.Account`, `Auth.LastError` (`Code`, `Message`, `Text` dla gracza), `Auth.PendingName`.
- `Auth.LoginAsync(dostawca, parametry)`: kończy się, gdy serwer przyjął albo odrzucił klienta. `LoginWithPasswordAsync`, `LoginWithTokenAsync` (token z SDK usługi), `LoginAsGuestAsync`.
- `Auth.LogoutAsync()`: zapomina zapisane tokeny i rozłącza; klient startuje znowu offline.
- `Auth.Providers`, `Auth.HasProvider(id)`: które przyciski pokazać.
- Gdy klient jest offline, jego kod gry działa (`OnTick`, UI), ale `Net.Self` jest nieważny; wiadomości wysłane wtedy idą po połączeniu.

Refresh tokeny i id urządzenia gościa są trzymane **zaszyfrowane**, nigdy w Prefs: na Windows DPAPI (odczyta je tylko to konto Windows na tym komputerze); na Linuksie i macOS AES-GCM z kluczem w pliku, który może czytać tylko użytkownik (chroni przed wyciekiem plików, nie przed programami tego samego użytkownika; silniejszą opcją do dodania jest systemowy keyring). Buildy trzymają je w folderze użytkownika gry (`%APPDATA%\Firma\Gra\Auth`, `--user-data` go przenosi), tryb gry w `Saved/Auth/Client<n>`.

## Który dostawca dla mnie

| Twoja gra | Dostawcy | Co zrobić |
|---|---|---|
| Na Steamie | `steam` | [me.auth.steam](package:me.auth.steam): ścieżka do Steamworks SDK, app id, na serwerze klucz Web API wydawcy. Bez ekranu logowania: gracza loguje Steam. |
| Używa usługi backendowej (Supabase, Firebase, Auth0, Keycloak, Cognito, EOS, PlayFab) | `oidc` (albo `webhook` dla PlayFab) | [me.auth.oidc](package:me.auth.oidc) z presetem; klient loguje się e-mailem i hasłem, w przeglądarce albo podaje token z SDK usługi. |
| Własne konta na własnej stronie | `ticket` | Uruchom `templates/services/AccountService` (rejestracja, potwierdzanie maili, reset hasła) i [me.auth.ticket](package:me.auth.ticket) z jej kluczem publicznym. Sample **Login Screen** to gotowy ekran do tego. |
| Backend studia, który już zna graczy | `webhook` | [me.auth.webhook](package:me.auth.webhook): serwer pyta twój URL. |
| LAN, co-op, game jam | `guest` | Zezwól na gości w profilu build (`allowGuest` albo `--allow-guest`). Każdy może podać się za dowolne konto gościa. |
| Kilka sklepów i platform | kilku naraz | Np. `steam` + `ticket`: klient po cichu próbuje Steama, ekran logowania daje resztę. Jedno konto gry dla kilku sposobów logowania: `IAccountMapper` z tabelą połączonych kont. |

Bez względu na dostawcę kod gry jest ten sam: `player.Account.AccountId` to klucz danych gracza.

## Buildy gry

Klient buildu gry dostaje Project Settings → Auth **bez** sekretów serwera: ustawienia każdego dostawcy oznaczone jako tylko dla serwera (klucze API, sekrety webhooków, `jwtSecret`) i klucz sesji są pomijane, a log buildu mówi, jakie pliki dodali dostawcy (bibliotekę Steam obok klienta). Serwer dostaje ustawienia bez zmian (sekrety i tak powinny być jako `${NAZWA}`).

Strona edytora **Project Settings → Auth** ustawia wszystko powyżej: dostawców w profilach (pola wyboru dostawców, których mają włączone pakiety), kolejność klienta, konta dev, bilety sesji, reguły wejścia i ustawienia każdego dostawcy jako JSON (z listą zmiennych `${NAZWA}`, których nie ma na tym komputerze). Dla kont silnika robi parę kluczy: publiczny trafia do ustawień, prywatny jest pokazany raz, dla usługi kont.

W trakcie działania serwera **Window → Server → Instances** pokazuje konto każdego gracza i pozwala go zbanować.

## Własny dostawca

Klasa implementująca `IAuthProvider`, w pakiecie albo w skryptach gry (Shared: używają jej obie strony):

```csharp
public sealed class StudioAuth : IAuthProvider
{
    public string Id => "studio";
    public IReadOnlyCollection<string> ServerOnlySettings => ["apiKey"];

    // Klient: poświadczenie (null: gracz musi się najpierw zalogować; context.Interactive mówi, czy o to prosił).
    public Task<Credential?> AcquireAsync(AcquireContext context, CancellationToken cancel) =>
        Task.FromResult(context.Parameter("token") is { } token ? Credential.FromText(token) : null);

    // Serwer: kto je przysłał.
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

Dodaj go do `editor.providers` / `build.providers`, a ustawienia do `providers.studio`. Silnik nigdy nie ufa klientowi: konto musi wynikać z poświadczenia. `context.Replay.TryUse(id, wygasa)` pilnuje jednorazowych id, a `AuthHttp.RequireHttps` każdego URL-a, przez który idą sekrety.

## Bezpieczeństwo

- Poświadczenia idą połączeniem gry (ENet), które **nie jest szyfrowane**. Są krótkotrwałe i sprawdzane raz (bilety usługi kont: 5 minut i jednorazowe id; bilety sesji: jedno użycie; bilety Steam: jedna sesja), związane z grą (`gameId`), a refresh tokeny i hasła nigdy nie trafiają do serwera gry. Szyfrowanie połączenia gry jest w planach.
- Serwer ogranicza połączenia, które jeszcze się nie zalogowały (Network → max pending connections), i czas, jaki mają (hello / auth timeout); poświadczenie ma najwyżej 16 KiB.
- `dev` i `guest` są odrzucane przez serwery gry, chyba że jawnie pozwolono; log serwera mówi wtedy o tym.
