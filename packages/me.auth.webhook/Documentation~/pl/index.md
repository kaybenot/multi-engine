# Logowanie: webhook

Kim jest gracz, decyduje twój backend. Serwer gry wysyła token gracza na twój URL (HTTPS) i dostaje odpowiedź tak/nie i konto. Dla usług bez JWT (bilety sesji PlayFab, tokeny Discorda sprawdzane przez twój backend) i dla studiów, które już mają konta graczy. Dostawca `webhook` pakietu [me.auth](../../../me.auth/Documentation~/pl/index.md).

## Przykład użycia

```csharp
// Klient: token, który gra dostała (sesja twojego backendu, SDK usługi)
await Auth.LoginWithTokenAsync("webhook", token);
```

Twój backend dostaje:

```http
POST https://api.example.com/game/verify
Authorization: Bearer <sekret>
Content-Type: application/json

{ "token": "...", "gameId": "moja-gra", "player": 3 }
```

i odpowiada:

```json
{ "ok": true, "accountId": "42", "displayName": "Ala", "claims": { "tier": "gold" } }
{ "ok": false, "code": "banned", "reason": "cheating" }
```

`player.Account.AccountId` to wtedy `webhook:42`. `code` może być dowolnym kodem odmowy me.auth (klient go tłumaczy) albo twoim własnym.

## Ustawienia

Project Settings → Auth → `providers.webhook`:

| Ustawienie | |
|---|---|
| `url` | twój backend (https; http tylko do localhost). Tylko serwer |
| `secret` | wysyłany jako `Authorization: Bearer`: twój backend go sprawdza. Tylko serwer, użyj `${WEBHOOK_SECRET}` |
| `idPrefix` | domyślnie `webhook:`; `""` bierze twoje id bez zmian (upewnij się, że nie zderzą się z id innych dostawców) |
| `timeout` | sekundy (domyślnie 5) |
| `retries` | gdy backend nie odpowiedział albo odpowiedział 5xx (domyślnie 1) |
| `cacheSeconds` | zapamiętaj dobrą odpowiedź dla tego samego tokenu (domyślnie 0) |

## PlayFab

`"mode": "playfab"` sprawdza bilet sesji PlayFab w samym PlayFab, bez twojego backendu:

```json
"webhook": { "mode": "playfab", "titleId": "ABC12", "secretKey": "${PLAYFAB_SECRET_KEY}" }
```

Klient loguje się SDK PlayFab i podaje jego `SessionTicket` (`LoginWithTokenAsync("webhook", ticket)`); konto to `playfab:<PlayFabId>`.
