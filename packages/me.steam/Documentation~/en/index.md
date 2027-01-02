# Steam

Steam for a game: its status and **Join game** in the friends list, invitations, playing with friends over Steam's own network, achievements, statistics, DLC and the overlay.

Status and joining work through [Presence](api:Presence) and [Joining](api:Joining) of [Status and Joining Friends](package:me.social), the same as for Discord. A copy started without Steam (a player who bought it elsewhere, a computer without Steam) runs as always.

## Setting up

1. **The Steamworks SDK** is not part of the engine: Valve gives it out under its own agreement. Download it from [partner.steamgames.com](https://partner.steamgames.com) and put its folder into Project Settings → **Steam** → **SDK folder**, or into the environment variable `ME_STEAMWORKS_SDK`. SDK 1.57 or newer.
2. **App id**: the game's number on Steam. Until you have one, use `480`, Valve's test game Spacewar.
3. Start Steam, build the game and start it. The log says `steam: connected`, or why not.

Steam starts before the game's window, because its **overlay** (Shift+Tab) can only join graphics that start after it. It works in a build, not in the editor's play mode. On Linux and macOS, start the game from your Steam library to have it.

A game build takes the Steam library along next to the client. Without the SDK the build says so in a warning and the game runs without Steam.

| Setting | |
|---|---|
| App id (`appId`) | without it the package does nothing |
| SDK folder, Steam library (`sdkPath`, `library`) | where the library is on this computer; not part of a build |
| Play over Steam's network (`networking`) | a game opened to friends takes them over Steam too |
| Steam friends only (`friendsOnly`) | off: everybody with the game who knows the host's SteamID can join |
| Status text (`displayToken`) | the token of the translation file (below) |
| Always start through Steam (`restartThroughSteam`) | a game started outside Steam closes, and Steam starts it. Not for a game that is also sold elsewhere |

## The status in the friends list

Steam shows a game's text only through a **translation file** which you upload once: partner site → your app → Edit Steamworks Settings → Community → Rich Presence Localization. For the status of `Presence.Set` this one is enough:

```
"lang"
{
	"english"
	{
		"tokens"
		{
			"#Status"	"%status%"
		}
	}
}
```

Until then friends see only that the game is being played; joining works all the same. (App 480 is Valve's, so its status text cannot be changed.) The status is `Details` and `State` joined with a dash.

## Playing with friends

```csharp
Session.OpenToNetwork();                 // UDP as always, and Steam
inviteButton.Visible = Joining.CanInvite;
inviteButton.Clicked += () => Joining.Invite();   // Steam's window for inviting friends
```

A friend presses **Join game** in the friends list or accepts the invitation, and is in. Steam starts their game first if needed.

- **No open port, no IP address.** Steam finds a direct path or relays the game through Valve's network, encrypts it and vouches for who is on the other side. The host's address stays hidden.
- **Next to UDP.** Friends without Steam, on the LAN or with a [join code](single-and-multiplayer.md), play in the same game. When the UDP port is taken, the game is open over Steam alone.
- An address is `steam:<SteamID64>`: `Session.Connect("steam:76561197960287930")` works too, e.g. for a list of friends in the game's own menu:

```csharp
foreach (var friend in SteamFriends.InThisGame())
    AddRow(friend.Name, friend.Status, join: friend.JoinAddress is { } address ? () => Session.Connect(address) : null);
```

- Dedicated servers are found and joined by their address. A server with a name is given to friends in the status; to sign Steam players in on it use [Sign-in: Steam](package:me.auth.steam), which shares the connection to Steam with this package.

## Achievements and statistics

Create them on the partner site (Stats & Achievements) and publish; the game uses their API names.

```csharp
SteamAchievements.Unlock("FIRST_WIN");
SteamStats.Add("kills", 1);
if (SteamStats.Get("kills") is var kills && kills < 100) SteamAchievements.ShowProgress("HUNDRED_KILLS", (uint)kills, 100);
```

Achievements are sent at once, statistics once a minute and when the client ends. All of these return `false` (or the fallback) without Steam, so the game needs no `if`. A player can change these values on their own computer: what matters for others belongs on your server.

## Everything else

- [Steam](api:Steam): `IsRunning`, `Problem`, `UserId`, `UserName`, `Language` (Steam's name for the language the player chose for the game, e.g. `polish`), `IsDlcInstalled`, `IsOverlayOpen` (pause a single-player game), `OpenWebPage`, `OpenStore`.
- **Cloud saves**: Steam Auto-Cloud needs no code: on the partner site give it the folder of the game's saves ([where they are](data.md)).
- **What is missing here** (workshop, leaderboards, inventory): [Steam.Interface](api:Steam.Interface) and [Steam.Function](api:Steam.Function) give Steam's own C functions (`steam_api_flat.h` in the SDK), and [Steam.MessageReceived](api:Steam.MessageReceived) their answers.

A game that already uses Steamworks.NET or Facepunch.Steamworks should keep to one of the two: both would read, and take away, the same messages.

## Trying it

Playing together takes two Steam accounts on two computers. In the editor, play mode uses Steam only with Project Settings → Status and Joining → **Also in the editor**, and `Session.OpenToNetwork` does nothing there: try friends with a build.
