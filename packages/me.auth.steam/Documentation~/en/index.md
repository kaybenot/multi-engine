# Sign-in: Steam

Steam accounts for games on Steam. Provider `steam` of [me.auth](package:me.auth): the player is signed in by the Steam client they already run, with no login screen at all.

```
 game client ──GetAuthTicketForWebApi("multi-engine")──► Steam client ──► ticket
 game client ──ticket in the handshake──► game server ──AuthenticateUserTicket──► Steam Web API ──► SteamID, owner, bans
```

## Setting up

1. **Steam itself** is package [me.steam](package:me.steam), which this one switches on: set the SDK folder and the app id in Project Settings → Steam, as its page says. The Steamworks SDK is not part of the engine (Valve's license and download are yours); without it everything builds, and picking Steam says exactly what is missing. `providers.steam` can still have an `sdkPath`, a `library` and an `appId` of its own: they come first.
2. **Settings:**

   ```json
   "steam": { "webApiKey": "${STEAM_WEB_API_KEY}" }
   ```

   App id 480 is Valve's test app (Spacewar): use it until your game has its own. `webApiKey` is a **publisher** Web API key (Steamworks → Users & Permissions → Manage Groups); it is server only and never in a client build.
3. Put `steam` in the providers: `build.providers` for the server, and the client tries it silently (`client.providers`), so a player who started the game from Steam is in at once.

Game builds copy the Steam library next to the client. Steam must know the app id: when the game is not started from Steam (play mode, a build run by hand) the package sets `SteamAppId` for the process, so no `steam_appid.txt` is needed.

## The account

`player.Account.AccountId` is `steam:<SteamID64>`, `DisplayName` the Steam persona name (from `GetPlayerSummaries`; `"fetchName": false` skips it). Claims:

| Claim | |
|---|---|
| `steam.owner` | the SteamID that owns the license |
| `steam.familyShared` | `true` when the player plays someone else's copy (Steam Family Sharing) |
| `steam.vacBanned` | a VAC ban on the account |
| `steam.publisherBanned` | banned by you (the publisher) |

Settings `denyPublisherBanned` (default `true`), `denyVacBanned`, `denyFamilySharing` (default `false`) refuse such players in the handshake.

## Other settings

| Setting | |
|---|---|
| `identity` | the identity tickets are made for (default `multi-engine`; the same on both sides) |
| `apiHost` | `https://partner.steam-api.com` (default, publisher keys) or `https://api.steampowered.com` |
| `initSteam` | `false` when the game runs the Steam API itself (Steamworks.NET, Facepunch.Steamworks; leave the app id of Project Settings → Steam at 0 then, so that only one of them reads Steam's messages): it then gets the ticket there (`GetAuthTicketForWebApi("multi-engine")`) and passes it: `Auth.LoginAsync("steam", new() { ["ticket"] = hex })` |

## Why the Web API and not BeginAuthSession

A game server could also check tickets itself with `ISteamGameServer::BeginAuthSession`. That needs the Steamworks game server library on the server, the server logged in to Steam and its ports open to Steam. The Web API needs only HTTPS: any server, any host, Linux containers. What BeginAuthSession adds (being told when a license is revoked during play) can be added later as an option; the Web API check gives the same account and ownership at sign-in.

## Testing

`build.bat test` checks the Web API path against a fake server. To get a real ticket too: Steam running and signed in, `ME_TEST_STEAM_SDK` set to the SDK folder; with `STEAM_WEB_API_KEY` set the test also asks the real Web API (app 480).
