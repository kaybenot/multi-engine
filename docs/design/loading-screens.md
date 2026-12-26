# Loading screens and work that takes a moment

A game shows its own loading screen while a map loads, and whenever its code wants one: before it moves the player far away, builds a
city, or loads a saved game. The screen knows how far the work is and keeps moving. Status: **all five stages are written** (2026-12-26); what differs from the plan is in [What changed](#what-changed). How to use it: [manual](../manual/en/18-loading-screens.md).

## What there is today

Read in the code of 0.9.1:

- **Waiting in C# is easy.** Systems use `async` / `await`; every world has a `WorldSyncContext`, so the code after an `await` runs on the
  world's thread at the start of its next frame (client) or tick (server).
- **Loading in the background works.** `GameWarmup::preloadMap` hands the assets of a map to `AssetManager::preloadSet`, on job threads.
  `RuntimeMeshes`, `Physics.Preload` and `Collider.Background` do the same for what game code makes.
- **Shaders report progress**: `ShaderWarmup.Progress`, `ShaderWarmup.Begin(...)`, and the built-in screen can be turned off.

What is missing:

1. **The picture is fixed.** `runtime/client/main.cpp` draws a dark rectangle with "Loading <map>..." over everything, the game's UI included.
   Only the shader screen can be replaced, and not this one.
2. **There are two screens**, one of the map and one of the shaders. They look different and follow each other.
3. **It ends too early.** `ClientHost::mapReady()` is true with the first entity or snapshot of the new instance, or after one second. Nothing
   waits for models and textures, so they appear one by one in front of the player. (With *On map load* the shader warm-up hides part of it.)
4. **The game knows no progress.** `AssetSet::done()` counts, but nobody passes it on. C# has `MapChanged`, and that is all.
5. **C# cannot load ahead and wait** for models, textures or prefabs.
6. **Without a change of map there is no screen at all.**
7. **The picture stops while the engine itself loads.** `ClientHost::enterMap` reads the map's scenes and creates their entities on the
   frame's thread, before the screen is drawn for the first time. A local game's server starts there as well, with `OnStart` of all its systems.
8. **The editor's Game view shows none of these screens**, so a game's screen could not be tried in Play mode.

## Decision

**A screen is up while somebody holds it.** A *hold* is a reason to wait, with a name and a progress. The engine takes holds for its own
work (files, scenes, models, shaders, the first state from the server), game code on the client takes them, and so does game code on the server for its
players. When the last one is released, the screen goes. A change of map is then one case of many, and a game can keep the screen for
longer just by taking a hold of its own.

**The screen is a `.meui` document** of the game, drawn over everything. Without one (or without `me.ui`) there is a plain default: a dark
background, the step and a bar.

**Work is cut into pieces instead of drawing from another thread.** `await Work.Yield()` in a loop gives the frame back when its time is spent.

## Using it

### Only a different picture

Project Settings → Player → **Loading screen** takes a document, and a map can name another one (`loadingScreen` in its `.map` file). No code:
the engine sets variables and the document's bindings show them.

| Variable | |
|---|---|
| `$progress` | 0 to 1; never goes back while the screen is up |
| `$busy` | true when the current step cannot tell how long it takes (a spinner instead of a bar) |
| `$step` | what happens now: "Models", "Shaders", or the text game code gave (`@key` is translated) |
| `$map` | the map being loaded, "" without a change of map |

### Heavy work without a change of map

```csharp
// client: a view of the whole planet, made on demand
await LoadingScreen.Run("@loading.planet", async load =>
{
    var heights = await Task.Run(() => Planet.Heights(seed));     // pure computing: another thread
    for (int i = 0; i < pieces.Count; i++)
    {
        BuildPiece(pieces[i], heights);                           // uses World: stays on this thread
        load.Progress = (i + 1f) / pieces.Count;
        await Work.Yield();                                       // goes on at once, or in the next frame if this one's time is spent
    }
});
```

`Run` waits until the screen covers the picture, does the work, waits until what the camera now sees is loaded, and takes the screen away, also when the
work throws. `LoadingScreen.Show()` returns the hold itself, for work that starts in one place and ends in another.
`LoadingScreen.IsShown`, `Progress` and `Step` can be read, and the events `LoadingScreenShown` and `LoadingScreenHidden` tell game code when to turn the music down.

"Press any key" is a hold as well: taken when the map changes, released when the key comes.

### Moving a player

The server owns the player's place, so the server asks for the screen:

```csharp
// server: fast travel within one map
await Net.LoadingScreen(player, "@loading.travel", async load =>
{
    await PrepareVillage(load);                                   // the player no longer sees anything
    World.Get<Transform>(character).Position = village;
});
```

## The parts

### Who decides in multiplayer

- **A client may cover its own picture at any time.** It changes nothing for others, and the server need not know.
- **What moves players or changes the world starts on the server.** `Net.LoadingScreen` sends a reliable message with an id, a text and the
  progress. The client answers when it is covered. The server goes on after that answer or after a time limit (1 s by default), so a
  client that never answers holds nobody up.
- **The screen must not go before the new place is there.** Messages and snapshots travel on different channels. The release therefore carries
  the server's tick, and the client keeps the screen until it shows a state of that tick or a later one. The jump is never seen as a slide, either.
- **What is around the new place comes over several ticks** (large crowds are spawned a part at a time). The server marks the moment when a player's
  first view is complete. This replaces the guess in `mapReady()`, for changes of map too. A time limit remains
  for the case that the marker does not come.
- **Who is still loading.** `Net.IsLoading(player)` and the event `PlayerLoaded` let a game wait for everybody before a match starts, or protect a
  player who sees nothing yet. The client reports it, so it can lie: the server drops it after a time the game sets, and the engine grants no
  protection by itself.
- **Everybody else plays on.** On a shared server the work runs in pieces between the ticks' usual work, and only the player who travels sees a screen.

### Work in pieces

`Work.Yield()` puts the rest of the method into a queue of its world. The world runs that queue until the time for it is spent, and the rest
waits for the next frame or tick. Several jobs share the time.

| Where | Default |
|---|---|
| client, the game is visible | 4 ms a frame |
| client, covered by the screen | 25 ms a frame: the screen moves at about 30 FPS |
| server | a quarter of the tick |

All three are settings, and a game may change them while it runs (`Work.Budget`). A single piece longer than that is not cut: the engine cannot stop
C# in the middle. The log names a piece that held a frame for more than 100 ms while a screen was up.

Three ways to do heavy work, for the manual:

| Work | How |
|---|---|
| Computing without `World` or `Net` | `await Task.Run(...)`: another core, no hitch |
| Creating entities, meshes, changing the world | a loop with `await Work.Yield()` |
| A single long call that cannot be cut | shows the screen first (`Run` waits for it), then the picture stands still. A connection to a server survives only a few seconds of this: the network is served by the same thread |

### When the screen goes

In this order, each part with its share of the bar: the map's files (a web game downloads them), scenes, models and textures *on the graphics card*, the first view from
the server, shaders and the warm-up frames, holds of the game. For a screen without a change of map: the holds of the game, then the first view, the streaming
cells and terrain around the camera, the models it sees, and shaders that are still missing.

- An asset that failed to load does not hold the screen.
- The engine's own waiting for models ends after 30 s (a setting, 0 = no limit) with a line in the log that names what is missing.
- Holds of a game have no limit. After 30 s the log names them, because a forgotten one looks like a frozen game.
- `await` in a world that has stopped, or whose code was hot reloaded, never continues, and neither does its `finally`. So the engine itself releases
  the holds of a world that ends, and a client releases the server's holds when the connection ends.
- Then the picture starts as after a camera cut, so that temporal effects do not mix it with the old place.
- Times to fade in and out are settings, 0.2 s by default. A change of map covers the picture at once, because the old map is gone.

### Where the screen lives

A client's world ends when the player goes from the menu into a game, which is just when a screen is needed. So the document does not live
in it: the process has a small world for screens (`UiWorld` already draws documents without a client, for the editor's previews). The screens' documents and
textures load when the game starts and stay. `me.ui` fills a hook for this, and the client program does not depend on the package.

Game code cannot reach into this document with `Ui.*`. It sets variables: `LoadingScreen.SetVar("tip", text)`. A game that wants everything in its own hands turns the
engine's screen off and draws one from `LoadingScreen.IsShown` and `Progress`, as with the shader screen today.

The game's input actions read as released while a player's picture is covered, so nobody walks blindly. `LoadingScreen.AnyKeyPressed` still answers.

### Single player and host co-op

- A local game goes the same way: the server is in the process, its messages arrive in the same frame, and the code above does not change.
- **The world waits for the player.** Alone in a local game, the server stands still once it has sent the new map's first view and until the screen goes,
  so nobody is attacked behind it. A hold taken by
  game code does not stop the server, because the work may need its ticks (physics that settles). With friends in the game nothing stops.
  A setting turns it off.
- Starting the local server happens behind the screen as well, its systems one after another over several frames. A world that is generated there can use `Work.Yield()` and
  `Net.HoldLoadingScreen(text)`, which covers whoever enters the instance until it is released.

### Split screen

A hold belongs to a client, and covers that person's part of the screen. Shaders at the first launch and the start of a session cover the whole window. If every person waits at the same time, one screen
covers the window with the lowest progress of them all, so that a couch game does not show the same picture four times. A setting keeps them apart.

### Browsers

- **Without threads** (the usual web build) `Task.Run` does not help: .NET runs it on the page's only thread, and the screen stands still meanwhile. `Work.Yield()`
  works the same everywhere, so it is the way the manual teaches first. Shapes and models load in the same thread; they go through the same time limit.
- **With threads** `Task.Run` runs beside the game, as on the desktop.
- Files of a map that are being downloaded are a step like any other, with the percentage there is today. The documents of all screens belong to the first download, or
  the screen would wait for itself. The build must add them, since only a map's settings name them.

### Loading ahead

```csharp
using var boss = await Assets.PreloadAsync(prefabs.Dragon, textures.Arena);   // stays in memory until disposed
```

A prefab brings everything it refers to (`prefabAssetReferences`). *Ready* means: read, on the graphics card, collision shapes made, shaders of its materials warm.
On a server without graphics it means read and collision. `Progress` can feed a hold. `Maps.PreloadAsync("Crypt")` on a client does it for a map while the
player is still walking to the door; the change of map then has little left to do.

## Approaches considered

| | Why not |
|---|---|
| Draw the screen on a thread of its own | It would move during any C# code. But window, graphics device and UI belong to the frame's thread, each of them would need locks for this one case, and browsers without threads could not do it. The network would still stand still, so long work must be cut anyway |
| Run the game's heavy code on another thread by itself | `World` is not made for access from several threads; mistakes would show up as rare crashes in games |
| Only let the game draw over the engine's screen | Every game would have to find out by itself when loading ends, which is the hard part |
| A special empty map as the loading screen | Needs two changes of map, loses the state of the old one, and does nothing for moving a player within a map |
| The screen as an entity in the client's world | Simple, and `Ui.*` would work, but it disappears when a session starts or ends |
| A client that asks the server to move it when its screen is up | The order of things would depend on the client. The server asks and waits for a limited time instead |

## Stages

Each is a pull request that is useful by itself.

1. **One screen with progress.** Holds in the engine, one progress for files, models and shaders, waiting for the first view and for models, the default picture, the editor's Game view,
   and `LoadingScreen` for reading in C#.
2. **The game's own screen.** The document in Project Settings and per map, variables, fades, split screen, web builds.
3. **Screens from game code.** `LoadingScreen.Run` / `Show` on the client, `Work.Yield`, `Net.LoadingScreen` with the answer and the tick, `Net.IsLoading`, pausing a local game.
4. **Loading ahead.** `Assets.PreloadAsync`, `Maps.PreloadAsync`.
5. **The engine's own stops.** Scenes of a map read on a job and only created on the frame's thread, the local server started in steps. Measured first: how long
   does the picture stand still in a large map?

Stages 3 and 4 need new functions for C# and a message in the protocol, so the package ABI and the protocol version grow.

## Tests

- Holds: order, nesting, an exception in `Run`, a world that ends, a hot reload, a lost connection.
- Over a simulated network with loss and delay: the screen never goes before the tick of the move is shown; a client that does not answer holds nobody up.
- `Work.Yield`: the time limit is kept, several jobs all get on, order within one method.
- Progress never goes back, also when a step finds more to do.
- The web smoke test plays a map change with a screen of the game, with and without threads.
- By hand: a large map on a real graphics card, split screen, the Game view.

## What changed

- **`HoldInstance` is `Net.HoldLoadingScreen(text)`** without a player; with one it covers only them.
- **A screen that nobody draws holds nobody up.** Whoever shows a client's picture says so every frame (`LoadingScreen::present()`). Test clients of the
  editor without a view, and clients in tests, answer the server at once.
- **Settling.** After the last hold is released the world is drawn *behind* the screen until the renderer has nothing on its way and the streaming cells
  are there, twice in a row: only drawing shows what the camera needs. The cut for temporal effects happens at the start of this, not at its end.
- **The scene is still drawn behind a screen without a change of map**, because its work may need to see it (a render texture, a picture of the city). It
  costs graphics time that the work in pieces could have.
- **The drawing of the document** is a small world per place on the window (`UiLoadingScreen`), reached through `render::LoadingScreenHooks`; the client
  does not depend on `me.ui`. The plain picture is `drawLoadingPicture`.
- **The first launch's shader screen is the same screen** with a stage of its own, so *Preparing shaders* looks like the game's screen too.
- **Preloading** goes through `AssetPreparer`: the renderer (pictures, meshes, shaders) and physics (collision shapes) each say how far they are.
- **Changing `Work.Budget`** counts from the start of the running frame.
- **Browser builds** needed no list of the documents: a map asset's own references already belong to the first download (`findMapContent`, now with a test).
- **Stage 5** came as a second pull request: [The engine's own stops](#the-engines-own-stops).

## The engine's own stops

Measured first, on scenes with 50 000 entities (optimized build): reading the JSON takes 260 ms, freeing it 157 ms, creating the entities 64 ms.
So reading is what has to leave the frame's thread; creating can stay on it, in one go, and nobody ever sees half a map.

| What stopped the picture | Now |
|---|---|
| Reading a map's scenes, for the server's world and for the client's | `MapScenes` reads them on a job into a `scene::PreparedScene`: components in their final form, ready to copy into a world. Both worlds of a local game use one read |
| The list of a map's assets (what to load, which shaders to warm) read the same scenes again | read on a job too, once for both |
| `OnStart` of all the server's systems in one frame | system by system: when the frame's time for work is spent, the rest goes on in the next frame. The instance does not tick before all have started |
| A player who changes the map waited in the new one while it was read | they stay in the old map until the new one is read and started and their screen covers it (`ServerHost::setMapReady`) |

How long the picture stood still in a small game with 20 000 entities a map and six server systems that take 70 ms each to start (Debug build, software rendering, a machine of
the cloud, so only the ratio says something):

| | Before | After |
|---|---|---|
| Start of the game | 2334 ms and 1605 ms | 152 ms |
| Change of map | 1213 ms and 2289 ms | 85 ms |

The order in which things happen stays the same for game code: `OnStart` of the server's systems in their order, then the first tick, then `OnPlayerConnected`.

What still takes a frame of its own:

- One `OnStart` that is long by itself. It is cut with `await Work.Yield()`; the engine cannot stop C# in the middle.
- `OnStart` of the client's systems, and creating the entities of a map.
- Loading a saved game: its state is read and put back in one go.
- Play mode in the editor starts at once, without steps. Its assets may change at any moment, so nothing reads them on a job.
- Browsers without threads read on the page's only thread, after the screen covers the picture.
- A dedicated server reads in the background only the maps that players move to. A map that is made for a player who just connects (one instance per player) is
  read at once.
- When nobody draws the screen (tests, a client without a window) everything happens at once, as before.

## Open questions

- How much longer do loading screens of existing games get when they wait for models? To be measured on a real card; a very short longest wait gives the old behaviour back.
- Buttons in the screen (*Cancel*) need events from a document outside of the client's world. Not in the first version.
