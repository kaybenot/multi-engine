# Sign-in: Webhook

Your own backend decides who a player is. The game server sends the player's token to a URL of yours (HTTPS) and gets back yes or no and the account. For services without JWTs (PlayFab session tickets, Discord access tokens checked by your backend) and for studios that already have player accounts. Provider `webhook` of [me.auth](../../../me.auth/Documentation~/en/index.md).

## Usage example

```csharp
// The client: a token the game got (your backend's session, a service's SDK)
await Auth.LoginWithTokenAsync("webhook", token);
```

Your backend gets:

```http
POST https://api.example.com/game/verify
Authorization: Bearer <secret>
Content-Type: application/json

{ "token": "...", "gameId": "my-game", "player": 3 }
```

and answers:

```json
{ "ok": true, "accountId": "42", "displayName": "Ala", "claims": { "tier": "gold" } }
{ "ok": false, "code": "banned", "reason": "cheating" }
```

`player.Account.AccountId` is then `webhook:42`. `code` may be any of me.auth's refusal codes (the client translates them) or your own.

## Settings

Project Settings → Auth → `providers.webhook`:

| Setting | |
|---|---|
| `url` | your backend (https; http only to localhost). Server only |
| `secret` | sent as `Authorization: Bearer`: your backend checks it. Server only, use `${WEBHOOK_SECRET}` |
| `idPrefix` | default `webhook:`; `""` takes your ids as they are (make sure they never clash with other providers' ids) |
| `timeout` | seconds (default 5) |
| `retries` | when your backend did not answer or answered 5xx (default 1) |
| `cacheSeconds` | remember a good answer for the same token (default 0) |

## PlayFab

`"mode": "playfab"` checks a PlayFab session ticket with PlayFab itself, no backend of yours:

```json
"webhook": { "mode": "playfab", "titleId": "ABC12", "secretKey": "${PLAYFAB_SECRET_KEY}" }
```

The client signs in with the PlayFab SDK and passes its `SessionTicket` (`LoginWithTokenAsync("webhook", ticket)`); the account is `playfab:<PlayFabId>`.
