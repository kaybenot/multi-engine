# Logowanie: Steam

Konta Steam dla gier na Steamie. Dostawca `steam` pakietu [me.auth](package:me.auth): gracza loguje klient Steam, który już ma uruchomiony, bez żadnego ekranu logowania.

```
 klient gry ──GetAuthTicketForWebApi("multi-engine")──► klient Steam ──► bilet
 klient gry ──bilet w handshake──► serwer gry ──AuthenticateUserTicket──► Steam Web API ──► SteamID, właściciel, bany
```

## Konfiguracja

1. **Steamworks SDK** nie jest częścią silnika (licencja i pobranie są po stronie twórcy). Pobierz je z partner.steamgames.com i ustaw Project Settings → Auth → `providers.steam.sdkPath` na jego folder (pakiet bierze `redistributable_bin/<platforma>/steam_api64.dll`), albo `library` na samą bibliotekę, albo zmienną środowiskową `ME_STEAMWORKS_SDK`. Bez SDK wszystko się buduje; wybranie Steam mówi dokładnie, czego brakuje.
2. **Ustawienia:**

   ```json
   "steam": { "appId": 480, "webApiKey": "${STEAM_WEB_API_KEY}", "sdkPath": "D:/SDK/steamworks_sdk_160/sdk" }
   ```

   `appId` 480 to testowa aplikacja Valve (Spacewar): używaj jej, dopóki gra nie ma własnej. `webApiKey` to klucz Web API **wydawcy** (Steamworks → Users & Permissions → Manage Groups); jest tylko dla serwera i nigdy nie trafia do buildu klienta.
3. Dodaj `steam` do dostawców: `build.providers` dla serwera, a klient próbuje go po cichu (`client.providers`), więc gracz, który uruchomił grę ze Steama, jest od razu zalogowany.

Buildy gry kopiują bibliotekę Steam obok klienta. Steam musi znać app id: gdy gra nie jest uruchomiona ze Steama (tryb gry, build uruchomiony ręcznie), pakiet ustawia procesowi `SteamAppId`, więc `steam_appid.txt` nie jest potrzebny.

## Konto

`player.Account.AccountId` to `steam:<SteamID64>`, `DisplayName` to nazwa persony Steam (z `GetPlayerSummaries`; `"fetchName": false` to pomija). Claims:

| Claim | |
|---|---|
| `steam.owner` | SteamID właściciela licencji |
| `steam.familyShared` | `true`, gdy gracz gra na cudzej kopii (Steam Family Sharing) |
| `steam.vacBanned` | ban VAC na koncie |
| `steam.publisherBanned` | ban od ciebie (wydawcy) |

Ustawienia `denyPublisherBanned` (domyślnie `true`), `denyVacBanned`, `denyFamilySharing` (domyślnie `false`) odrzucają takich graczy w handshake.

## Pozostałe ustawienia

| Ustawienie | |
|---|---|
| `identity` | dla jakiej tożsamości są bilety (domyślnie `multi-engine`; ta sama po obu stronach) |
| `apiHost` | `https://partner.steam-api.com` (domyślnie, klucze wydawcy) albo `https://api.steampowered.com` |
| `initSteam` | `false`, gdy gra sama obsługuje Steam API (Steamworks.NET, Facepunch.Steamworks): wtedy bierze bilet u siebie (`GetAuthTicketForWebApi("multi-engine")`) i podaje go: `Auth.LoginAsync("steam", new() { ["ticket"] = hex })` |

## Dlaczego Web API, a nie BeginAuthSession

Serwer gry mógłby też sam sprawdzać bilety przez `ISteamGameServer::BeginAuthSession`. To wymaga biblioteki serwera gry Steamworks na serwerze, zalogowania serwera do Steama i portów otwartych dla Steama. Web API potrzebuje tylko HTTPS: dowolny serwer, dowolny hosting, kontenery Linux. To, co dodaje BeginAuthSession (powiadomienie o cofnięciu licencji w trakcie gry), można dodać później jako opcję; sprawdzenie przez Web API daje przy logowaniu to samo konto i własność.

## Testy

`build.bat test` sprawdza ścieżkę Web API na podstawionym serwerze. Żeby dostać też prawdziwy bilet: uruchomiony i zalogowany Steam, `ME_TEST_STEAM_SDK` ustawione na folder SDK; z `STEAM_WEB_API_KEY` test pyta też prawdziwe Web API (app 480).
