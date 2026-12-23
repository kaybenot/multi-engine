# Online split screen: a client per person on the screen

Two people at one computer play with others over the internet, each on their own account. Before this, everyone at one
screen shared the client's connection ([local-players-and-touch.md](local-players-and-touch.md) §2.3): one player on the
server, one account, and the game's code had to send each local player's moves itself.

## 1. Decision

**One `ClientHost` per person, in one window.** The game client's session (`GameSession`) keeps a list of clients instead
of one. Each has its own connection, credential, world, packages' client systems and copy of the game's C# client systems.
To the server they are players like any others; nothing in the protocol changed.

Considered:

- **Several players on one connection** (the server gives a connection several player ids, messages carry the local
  player's index). One world to receive and simulate, so the cheapest to run. Rejected: accounts, `Player`, `Net.Self`,
  interest management, input streams, prediction, kicks and RPC limits are all per connection, so every one of them, and
  every game's code, would need to learn about "which of the local players". A game that wants one connection already has
  `Input.Player(i)`.
- **Several processes, each drawing into a part of one window.** No engine change on the client, but the assets are loaded
  twice, input and audio have to be shared between processes, and consoles and browsers do not allow it.
- **A client per person** (chosen): the engine already ran several `ClientHost`s in one process (play mode's test
  clients), so worlds, modules and packages were ready for it. What was missing is what is one per window: input,
  picture, sound, and who starts and ends a game. The cost is a world per person.

The gain for games: code written for one player works unchanged, because each copy of it has exactly one player.

## 2. Who leads

Player 0 is there from the start and runs the menu. The others' clients exist only while a game does (`SessionMode` is not
`None`). Requests of the session (start, connect, open to friends) apply to the whole screen, whoever's code makes them.
`Leave` differs: by player 0 it ends the game for everyone, by another player it removes that player only. A closed
connection is tried again for its player alone. Considered: a menu per person (rejected: two menus over one session fight
over it) and a session per person (rejected: people on one couch want one game; two games in one window are two windows).

A player's **number** is the lowest free one and does not change when others leave. It names what is kept between runs:
`prefs-player2.json`, the signed-in account (`Auth/Player2`), the guest id (`guest-id-2.txt`), the local account `local:2`.

Everything runs between frames: a player added or removed by game code gets or loses the client in the next update.

## 3. The parts

| Part | Where | What it does |
|---|---|---|
| Who, devices, layout | `me/runtime/LocalPlayers.h` (me.netcode) | numbers, a gamepad slot and / or the keyboard and mouse per player, `splitScreenPart` (a grid for any number of players), a view of one's own |
| Clients | `GameSession` (seats), `PlaySession` (screens) | a client per player, credentials, reconnecting, leaving |
| Input | `LocalPlayers::beginFrame` / `endFrame` | each client reads a copy of the window's `InputState`: its player's gamepad as slot 0, the pointer relative to its part; then the cursor mode and text input the players asked for go back to the window |
| Picture | `render::ClientFrame` (`GameViewInput::part`, `others`) | a child `ClientFrame` per other player: all of its cameras, render textures and UI, into a target of the part's size, copied into the output |
| Sound | `AudioEngine::setFocus` with several worlds | a listener per world; the same sound in several worlds is heard once |
| C# | `LocalPlayers`, `LocalPlayer` | adding, removing, devices, layout, state |

With one player none of this is in the way: the client reads the window's `InputState` itself, and the picture is drawn
straight into the output target.

**Input.** The game's UI consumes input by clearing the held bits of the state its client reads. With a copy per player
that would come back in the next frame, so `LocalPlayers` remembers which held keys and buttons a player's UI took and
hides them until they go up. The window has one cursor: the first player with the mouse who locks or confines it decides.

**Accounts without me.auth.** A local game's authenticator reads the credential `local-player` (the number), which only
clients in the same process can send, since only connections in memory reach that branch. A friend's game gets a guest id
per player: with one id for the whole screen the second person would be refused as a second login of the first.

**The host.** Everybody on the host's screen is a host (`Net.IsHost`): they sit at the computer that runs the game.

**Sound.** Two clients in the same place both play an explosion: summed it is 6 dB louder, and phasey as they are a few
milliseconds apart. Among the worlds heard, instances of one event count as one sound when they are both without a place
or within 1 m, and both loop or started within 0.25 s. The one its own listener hears loudest plays; the others are silent
copies that keep their timeline, so another one can take over when the listeners move (it must be 1.25 times louder, so
that a sound halfway between two players stays put). Considered: one listener for all, placed between the players
(rejected: what a player hears has nothing to do with where they are), and tracking replicated sounds by their entity
(rejected: sounds of client code have none). The spatializer (Steam Audio) simulates one listener: the first world's. The
other worlds' sounds go through the built-in panner.

## 4. No limit on people

The number of players is not capped anywhere; the grid, the seats and the views are lists. What ends first is hardware (16
gamepad slots, [limits.md](limits.md)) and settings of the server: connections per address (Network > Security) and Max
friends of a host count every person.

## 5. Known limits

- A render texture belongs to the asset, not to a player. One whose camera draws every frame is drawn anew for each player
  before their picture, so it is right for everyone. One whose camera skips frames (`Camera.RenderInterval`), or that a UI
  document draws into, shows every player what was drawn into it last. Use a texture per player there.
- `GraphicsSettings.LastFrame` counts the last part drawn, as with several cameras (render-targets.md).
- The warm-up of a map (shader compilation) follows the first player's map. A player on another map compiles what is
  missing there while playing.
- Steam signs in one user per process: the first player.
- Quality settings, the audio mixer and snapshots are the window's: the last player who changes them decides.

## 6. Status

Done in one stage. Tests: `engine_tests` "split screen" (layout, devices, a local game, an online game with accounts,
leaving and reconnecting, play mode), `managed_auth_tests` (an account per player on one screen with me.auth),
`audio_tests` (shared screen), `render_tests --gpu` (each world in its part), `Engine.Managed.Tests` (prefs). Not tried
by hand yet: real gamepads.
