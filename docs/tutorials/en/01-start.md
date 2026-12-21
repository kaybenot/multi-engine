# Start here

These tutorials take you from an empty project to a small multiplayer game: a few players run around a level and collect coins, while the server enforces the rules and keeps the score in a database. Each part takes 10–20 minutes and ends with something you can run. They are meant to be read in order.

| Part | What you learn |
|---|---|
| [1. Your first scene](first-scene.md) | Multi Engine Hub, the editor's windows, entities and components, light and camera, play mode (F5) |
| [2. Your first script](first-script.md) | a component and a server system in C#, hot reload, what reaches the clients (`[Sync]`) |
| [3. The player character](player.md) | prefabs, spawning players, movement with prediction, a follow camera, two clients at once |
| [4. Coins](coins.md) | RPC messages both ways, validation on the server, events, fields only the owner sees |
| [5. Saving and building](saving-and-build.md) | a database without SQL, the Database window, a server and a client that run without the editor |
| [6. A single-player game](singleplayer.md) | the local server, a main menu (`Session`), pause, saving into slots, back to multiplayer |
| [7. A first NPC walking on a navigation mesh](first-npc.md) | the navigation mesh (bake), a `NavAgent`, `Navigation.SetDestination`, agents in play mode |
| [8. Your own performance overlay](performance-overlay.md) | `Performance` (FPS, frame time, ping, your own metrics), `DebugHud`, a `Chart` in a UI document, the ready-made overlay, `--benchmark` |
| [9. Your first animation](first-animation.md) | a clip with keys made in the editor, tracks of fields and bones, clip events, the same motion on every client with no network traffic |
| [10. Fast interactions over the network](fast-interactions.md) | actions with windows (`.action`), inputs with their times, an interaction judged as the target saw it, predicted results, elastic stops |
| [11. Your first song](first-song.md) | an event with a tempo, drums on the sampler in the step sequencer, bass on the synthesizer in the piano roll, effects, a layer and a filter that follow a parameter, export with loudness, the music player in C# |
| [12. Music that reacts to the game](reactive-music.md) | sections, transitions on bar lines, stingers, layers, the music's clock (`AudioBar`) in C# |
| [13. Your own effect](custom-effect.md) | an audio effect (and an instrument) in C++ in a project package, the rules of the audio thread |
| [14. Animate a character in the Studio](animate-in-studio.md) | a rig with joint limits, posing by dragging limbs, keys and ease, chaining clips (follows, entry variants, exit poses, the Sequence view), root motion |

## Before you start

- The engine is built (`build.bat`), or you have an unpacked release with `MultiEngine.bat`. Start the editor with `build.bat editor` or `MultiEngine.bat`.
- You know basic C# (classes, structs, loops). You do not need experience with game engines or network programming.
- The editor can be in English or Polish (Edit → Preferences → Language). These pages use the English names.

## Three things worth knowing up front

**1. Entities, components, systems (ECS).** There are no game object classes with their own update methods. An **entity** is just a number. A **component** is a piece of data attached to an entity (position, model, health). A **system** is code that goes over the entities with given components every tick and does something with them. An enemy is an entity with `Transform`, `Model` and, say, `Health`; its behavior is a system that reads `Health`.

**2. The server decides, the client shows.** Every game is networked, even with one player: a single-player game's client runs the server in its own process (a local server) and talks to it through memory. The server runs all the game logic and sends each client what it can see. The client reads the player's input, draws and plays effects. Play mode in the editor (F5) runs the server and the clients in one process, so from the first minute you see the game the way players will.

**3. Three script folders.** Where a file lives decides who gets it:

| Folder | What you write there | Who gets it |
|---|---|---|
| `Scripts/Shared` | components, messages, events | server and client |
| `Scripts/Server` | game logic (`ServerSystem`) | the server only |
| `Scripts/Client` | input, camera, effects (`ClientSystem`) | the client only |

Server code never ships to players, so it cannot be read or changed on their side.

## When something does not work

- The **Console** (Ctrl+Shift+C) shows compile errors and exceptions of game code. Double-click an error to open the file at that line.
- In the code editor, hover a name to see what it does, or press **F1** to open its page in this documentation.
- The code editor underlines code that compiles but would not work in the game (rules [ME1xx](rules.md)) and says why.
- Every part of the engine is described in full in the [manual](scripting.md) and on the package pages.
