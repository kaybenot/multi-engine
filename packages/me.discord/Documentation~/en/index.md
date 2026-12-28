# Discord Status

Shows on the player's Discord profile what they do in the game, with a **Join** button when friends can come along. The game sets its status with [Presence](api:Presence) and hears of friends through [Joining](api:Joining), both from [Status and Joining Friends](package:me.social): there is no Discord code to write.

The package talks to the Discord app running on the same computer. There is nothing to download, no login and no key. Without Discord the game runs as always, and a Discord started later is found by itself.

## Setting up

1. Create an application at [discord.com/developers](https://discord.com/developers/applications). Its **name** is what Discord shows as the game.
2. Copy the **Application ID** (General Information) into Project Settings → **Discord**. It is not a secret.
3. Optional: upload pictures under Rich Presence → Art Assets, and put the name of one into **Picture**. An `https` address of a picture works too. New assets take some minutes to appear.
4. Call `Presence.Set` where the game's state changes ([examples](package:me.social)).

| Setting | |
|---|---|
| Application id (`applicationId`) | without it the package does nothing |
| Picture, Picture text (`image`, `imageText`) | the big picture; `PresenceInfo.Image` replaces it for one status |
| Discord starts the game (`registerLaunch`) | Join also works when the game is closed (below) |
| Links (`buttons`) | up to two buttons with web addresses, shown while nobody can join |

## Joining

The Join button appears as soon as friends can join: a game opened with `Session.OpenToNetwork`, or a server with a name. Which address they get, and what a game can do about it, is on the page of [me.social](package:me.social).

- **With the Steam package too**, friends join through Steam's network, without open ports. Otherwise a host needs a rendezvous service for join codes, or **Share IP addresses**.
- **When the game is closed**, Discord starts it: at its first start a built game registers itself for the player's account (Windows: `HKEY_CURRENT_USER\Software\Classes\discord-<id>`; Linux: a `.desktop` file). A copy installed by Steam is started through Steam. macOS has no such registration, so there the game has to be running.
- **Asking to join**: Discord shows the question to the host; the game can too (`Joining.Asks`).

## What Discord decides

- Texts have 2 to 128 characters: longer ones are cut.
- An address has at most 128 characters. One that is longer (a very long server name with a key) gives no Join button, and the log says so.
- Links and the Join button do not go together: while friends can join, they see Join.
- Players do not see the Join button on **their own** profile. To try it you need a second Discord account, on another computer or signed in to another Discord app.
- A player can hide their activity in Discord's settings (Activity Privacy).

[DiscordStatus.User](api:DiscordStatus.User) has the name and the picture of whoever is signed in, for a greeting. A server cannot check them: signing players in is [me.auth](package:me.auth).

## Trying it

A built game, or play mode with Project Settings → Status and Joining → **Also in the editor**. The log says `discord: connected (name)`, or why nothing is shown.
