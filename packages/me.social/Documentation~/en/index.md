# Status and Joining Friends

What platforms such as Steam and Discord have in common, as one API for the game: the **status** friends see ([Presence](api:Presence)) and **joining** a friend's game from the platform ([Joining](api:Joining)). The package shows nothing by itself. Add [Steam](package:me.steam), [Discord](package:me.discord) or both; the game's code stays the same, and a game without either package, or a player without either program, plays as always.

## The status

```csharp
// anywhere in client code, whenever something changes
Presence.Set(new PresenceInfo
{
    Details = "Exploring the old mine",
    State = "Level 12 knight",
});
```

- Call it as often as you like: platforms hear only of changes, and only as often as they allow (Discord: about once in 4 seconds; the newest status wins).
- `Since` shows how long something has lasted, `Until` how long it still takes (a round). Without both the time since the game started is shown; `ShowTime = false` shows none.
- `PartySize` and `PartyMax` are for the game's own groups. Left out, a game open to friends counts its players by itself.
- `Image`, `SmallImage` and their texts are for platforms with pictures (Discord).
- [Presence.Enabled](api:Presence.Enabled) is for the game's options menu: some players do not want to show what they play. Save the choice yourself (`Prefs`).

A game that never calls `Presence.Set` still shows that it is being played, and friends can still join.

## Joining

Friends can join when there is an address to give them. The engine picks it:

| The player is | Friends get |
|---|---|
| host of a game open to friends (`Session.OpenToNetwork`) | the platform's own network (Steam), else the join code (rendezvous service), else the public IP address if **Share IP addresses** is on |
| on a server | the server's address if it has a name (`play.example.com:7777`), or a numeric one if **Share IP addresses** is on |
| in the menu, in a local game that is not open | nothing: no Join button |

- [Joining.Problem](api:Joining.Problem) says in words why friends cannot join now, [Joining.SharedAddress](api:Joining.SharedAddress) what they get.
- `Joining.Allowed = false` takes the Join button away, for example during a ranked match.
- [Joining.Address](api:Joining.Address) is an address of the game's own, e.g. of a lobby server.
- [Joining.Invite](api:Joining.Invite) opens the platform's window for inviting friends, where there is one (`Joining.CanInvite`): one line for an "Invite friends" button.

A player who presses **Join** on the platform, or accepts an invitation, is connected with `Session.Connect`. That also works when the platform had to start the game first. Nothing else is needed; to ask first (unsaved progress), hold the request:

```csharp
[Handler]
void OnJoin(in JoinRequested e)
{
    if (!HasUnsavedProgress || Joining.Request is not { } request) return;
    request.Hold();
    Ask($"Leave this game and join {request.FriendName ?? "your friend"}?", yes: request.Accept, no: request.Dismiss);
}
```

Someone may also **ask to join** (Discord): the event [JoinAsked](api:JoinAsked) arrives and [Joining.Asks](api:Joining.Asks) lists who. Answer with `Accept` or `Reject`; after half a minute the question goes away. Discord itself shows it too, so a game does not have to.

An address from a platform is somebody else's text. Only the form of an address is accepted, and it can only make the game connect, never set other options. Who may play is decided by the server, as always ([me.auth](package:me.auth)).

## Settings

Project Settings → **Status and Joining**:

| Setting | |
|---|---|
| Join automatically (`joinAutomatically`) | on: a pressed Join connects at once unless the game holds it. Off: every request waits for `Accept` |
| Share IP addresses (`shareIpAddress`) | off: a numeric address is never given to a platform. It tells friends, and friends of friends, where the host lives |
| Also in the editor (`inEditor`) | the first test client of play mode shows its status, as the built game would |

On a [split screen](single-and-multiplayer.md) the first player's client is the one platforms see. Browser games and dedicated servers do not use the platforms.

## A platform of your own

Any package or game can add one: derive from [SocialPlatform](api:MultiEngine.Social.SocialPlatform) and give it a constructor without parameters; it is found by itself.

```csharp
public sealed class MyLauncher : SocialPlatform
{
    public override string Id => "mylauncher";
    public override void Update(SocialStatus? status, bool changed)
    {
        if (changed) Launcher.Show(status?.Info.Details, joinWith: status?.JoinAddress);
        if (Launcher.TakeInvitation() is { } address)
            Joining.Raise(new JoinRequest { Address = address, Platform = Id });
    }
}
```

A platform whose network carries the game itself (as Steam's does) adds an `me::ITransportProvider` in C++: it gives addresses a scheme (`steam:...`), connects to them and listens beside UDP. [How it is built](https://github.com/kaybenot/multi-engine/blob/main/docs/design/steam-and-discord.md).
