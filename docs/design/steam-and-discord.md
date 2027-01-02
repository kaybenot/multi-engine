# Steam, Discord and joining friends

Status: works against stand-ins of Steam's library and of the Discord app. Not tried yet with real accounts (see [What was not tried](#what-was-not-tried)).

Players of a game on Steam expect three things from it: their friends see what they are doing, a friend can press "Join game", and an invitation brings the invited player into the game. Discord shows the same: a status with a Join button. The engine had none of it; only signing in with Steam existed (`me.auth.steam`).

## The decision

Three packages, all off by default. A game without them is built and runs exactly as before.

| Package | What it does | What it leaves out |
|---|---|---|
| `me.social` | What every platform shares: the status a game sets once (`Presence`), the address friends join with, and "a player wants to join this session" (`Joining`) | Anything of one platform |
| `me.discord` | Status in Discord with a Join button, requests to join, starting the game from Discord | Discord's Social SDK (friends list, chat, voice, accounts) |
| `me.steam` | Status and invitations on Steam, friends in the same game, achievements and statistics, DLC, the overlay, and playing with friends over Steam's own network | Leaderboards, Workshop, inventory, purchases, Steam Input, lobbies, Steam game servers |

`me.auth.steam` now uses `me.steam`: one part of a process may read Steam's messages, two would take them from each other.

## One way to join

A platform only ever carries a short text from one player to another. In this engine the text is an address `Session.Connect` takes, so joining needs nothing new in the session:

1. The host opens the game (`Session.OpenToNetwork`), or a player is on a server.
2. `me.social` works out the address friends can use and hands it, with the status, to every platform.
3. The friend presses Join. The platform gives their game the address (Steam also starts the game with `--connect <address>`).
4. `me.social` raises `JoinRequested`. Unless the game's code holds the request (to ask first, or to save), it calls `Session.Connect` in the next frame.

Which address, in this order:

| Address | When | Why this order |
|---|---|---|
| what the game put in `Joining.Address` | always first | the game may have a lobby service of its own |
| `steam:<SteamID64>` | the host's game is open and Steam runs | no open port, no address of the host's home |
| `code:<join code>` | a rendezvous service is set | the same |
| the server's name | on a dedicated server | it is public anyway |
| a numeric address | only with **Share IP addresses** | friends could see where the host lives, so it is off |

An address of this computer (`localhost`, `127.x`) is never shared. What arrives is treated as coming from a stranger: at most 256 characters of a small set, used only as an address. Other options on the command line of an invitation are ignored.

### Networks of platforms

`me.netcode` gets `ITransportProvider` (`me/net/TransportProvider.h`): a package's runtime object that opens connections to `<scheme>:...` and listens for friends beside UDP. The game client finds it like any interface between packages. A game opened to friends then listens on both at once (`mergeServerTransports`), so a friend without Steam still joins by address or code. When the UDP port is taken but the platform is there, the game opens with a warning. Package ABI 131.

## Discord

Discord recommends its Social SDK. It is a download behind a developer login, so an engine could neither ship it nor fetch it, and a status needs none of it. The Discord app also listens on a local pipe (`discord-ipc-0`), a documented protocol of small JSON messages. The package speaks it in C#, with nothing to install:

- Its work is on a background thread. Without Discord it looks for the pipe again every 15 s; that is all a player without Discord pays.
- Discord takes about 5 updates in 20 s. Only the newest status is sent, at most every 4 s.
- A Join button needs a party and a secret. The secret is the join address, the party's id a hash of it, so the host and the friends who joined are one party.
- For Join to start a game that is not running, the package registers `discord-<application id>://` for the player's account (Windows: the registry of the user, Linux: a `.desktop` file), or tells Discord the Steam address of the game when it has a Steam app id. macOS needs an app bundle for this, which game builds do not make.
- Discord refuses buttons with links together with a Join button, so links show only while nobody can join.

## Steam

The Steamworks SDK is under an agreement each developer accepts, so the engine does not carry it, and does not download it either: the library comes from the developer's copy (`sdkPath`, `library` or `ME_STEAMWORKS_SDK`), as for `me.auth.steam` before. Game builds put it next to the client. The package declares the few functions and structures it uses itself, from the public documentation, and finds them by name when Steam starts.

- **Interfaces carry a version in their name** (`SteamAPI_SteamFriends_v018`). The package takes the newest the library has, so a new SDK needs no new engine. `me.auth.steam` knew only versions up to 17 of one of them and would not have worked with the current SDK.
- **Steam starts before the graphics.** Its overlay hooks into the graphics device while it is made, so the game client asks packages (`IBeforeGraphics`) right before its window. C# still starts Steam with the first client: that finds it running, or tries again when the player started Steam meanwhile. On Vulkan the overlay is a layer that an environment variable turns on. Steam sets it for the games it starts; on Windows the package does it for a game started by hand.
- **One reader of messages.** `me.steam`'s native part owns the library. It reads the messages once per frame, and when the network needs it on the server's thread. Connections are handled there; the rest goes to C#.
- **Friends over Steam's network.** `ISteamNetworkingSockets` between two players by SteamID: Steam finds a direct path or relays, encrypts, and proves who is on the other side, so the engine's own encryption is not added on top. Messages longer than Steam's 512 KB are cut into pieces and joined again. A reliable message Steam has no room for waits in order; an unreliable one is dropped, as UDP would.
- **Friends only.** A SteamID is public, so anybody with the game could try to join. The host accepts only Steam friends unless `friendsOnly` is turned off.
- **Status.** Steam shows a game's own text only through a translation file uploaded on the partner site. The package always sets the token `#Status`; its documentation has the few lines to upload.
- Statistics are written once a minute and at the end, achievements at once, as Valve asks.
- **Only one reader of Steam's messages.** `me.auth.steam` gets its ticket through this package now, so a game with both has one connection to Steam. A game that runs Steam through a library of its own (Steamworks.NET) leaves the app id at 0: then nothing here starts Steam, also when Steam started the game.

## When something is missing

| | What happens |
|---|---|
| Steam or Discord is not installed or not running | one line in the log, no status, everything else as without the packages |
| No Steam library in a build | the build says so in a warning; the game runs |
| An unknown friend's address, a full game, a game that closed | the same as any failed `Session.Connect` |
| A package is on but the app id is not set | one line in the log saying where to set it |
| Dedicated server, browser | the packages do nothing there |
| The editor's play mode | off unless **Also in the editor** is on: test clients should not change what friends see |

## Tests

- `engine_tests`: friends over UDP and over a platform's network in one game, a taken port, addresses of a provider.
- `steam_tests`: the package against a stand-in of `libsteam_api` made for the test (`packages/me.steam/tests/FakeSteam.cpp`): starting, also before the graphics, versions of interfaces, friends only, two players and a real `ServerHost`-side transport with long messages and a full send buffer.
- `Engine.Managed.Tests`: which address is shared, joining, invalid addresses, the Discord protocol against a stand-in of the Discord app on a real pipe, and Steam's messages.

## What was not tried

Everything that needs an account: a real Steam client with the real library, a real Discord app, the Join buttons themselves (Discord does not show players their own, so it takes two accounts), and connections through Steam's relays.
