# Loading screens and heavy work

A **loading screen** covers the picture while something takes a moment: a map loads, the player is moved far away, a city is built. The engine shows it for every change of map, and your code shows it whenever it wants one. It has one progress for everything it waits for, and it goes when the player can see a finished picture.

The very first screen of a built game is the [start screen](engine-logo.md): your picture or the engine's logo, for two seconds while the game loads. Your loading screen takes over from it.

## Your picture and colors

Without any document, Project Settings → Player → **Look of the start and loading screens** gives the engine's screen your picture, background and colors, your own bar and captions, with a preview. The [start screen](engine-logo.md#with-your-own-picture) has the same look.

## The game's own document

For full control, make a UI document (Project window → *Create → UI document*) and choose it in Project Settings → Player → **Loading screen**. A map can have another one (Project Settings → Maps → *Loading screen*). There is no code to write: the document reads what happens.

| Variable | |
|---|---|
| `$progress` | 0 to 1, for a progress bar; it never goes back while the screen is up |
| `$busy` | true while the current step cannot tell how long it takes: show something that moves instead of the bar |
| `$step` | what happens now: "Models", "Shaders" (or your own words for them, set in *Captions*), or the text your code gave |
| `$note` | why the first launch takes longer, while it does; empty otherwise |
| `$map` | the map being loaded; empty without a change of map |

Your own values come from [LoadingScreen.SetVar](api:LoadingScreen.SetVar): `LoadingScreen.SetVar("tip", "Rain hides your steps.")` is `$tip` in the document. The package [me.ui](package:me.ui) has a sample to start from (*Loading Screen*).

A game that wants to draw everything itself turns **Draw the engine's screen** off and reads [LoadingScreen.IsShown](api:LoadingScreen.IsShown), [Progress](api:LoadingScreen.Progress) and [Opacity](api:LoadingScreen.Opacity).

The document lives outside of the client's world, because the world ends when a player goes from the menu into a game. So `Ui.*` does not reach it, and its buttons send no events. For "press any key" there is [LoadingScreen.AnyKeyPressed](api:LoadingScreen.AnyKeyPressed).

## Heavy work without a change of map

In a client system:

```csharp
async Task ShowPlanet(PlanetData planet)
{
    await LoadingScreen.Run("@loading.planet", async load =>
    {
        for (int i = 0; i < planet.Pieces.Count; i++)
        {
            BuildPiece(planet.Pieces[i]);
            load.Progress = (i + 1f) / planet.Pieces.Count;
            await Work.Yield();      // the screen keeps moving
        }
    });
    // here the player sees the planet
}
```

[LoadingScreen.Run](api:LoadingScreen.Run) waits until the screen covers the picture, does the work, waits until what the camera now sees is loaded, and lets the screen go, also when the work throws. The text can be a key of the game's translations (`@loading.planet`).

For a wait that starts in one place and ends in another there is [LoadingScreen.Show](api:LoadingScreen.Show): the screen stays until you dispose what it returns.

While the screen covers the picture, the game's input actions read as released, so nobody walks blindly. The events [LoadingScreenShown](api:LoadingScreenShown) and [LoadingScreenHidden](api:LoadingScreenHidden) tell when to turn the music down.

## Work in pieces

`await` alone does not make work light. What takes long has to be cut, and there are three ways:

| Work | How |
|---|---|
| creating entities or meshes, anything that uses `World` or `Net` | a loop with `await Work.Yield()` |
| computing without them: a path, noise for a terrain, unpacking a saved game | `await Task.Run(...)`: another processor core, no hitch |
| one long call that cannot be cut | show the screen first (`Run` does), and the picture stands still for that time |

[Work.Yield](api:Work.Yield) goes on at once while this frame has time left for such work, and in the next frame otherwise. So call it often, after every small piece: it costs almost nothing. It works without a loading screen too, to spread work over frames while the game goes on.

| Where | Time for all such work | Setting (Player → Loading screen → *Work in pieces*) |
|---|---|---|
| client, the game is visible | 4 ms a frame | Work per frame |
| client, behind the screen | 25 ms a frame | Work per frame behind the screen |
| server | a quarter of a tick | Work per server tick |

[Work.Budget](api:Work.Budget) reads and changes it while the game runs. [Work.NextFrame](api:Work.NextFrame) waits for the next frame or tick in any case.

Things to know:

- In a **browser** without threads `Task.Run` does not help: the page has one thread. `Work.Yield()` works the same everywhere.
- The engine cuts its own work the same way: a map's scenes are read in the background, and the systems of a local game's server start one after another, over several frames. One `OnStart` that takes long by itself still holds the picture, so cut it: `await Work.Yield()` works there too.
- A single piece that takes seconds stops the network as well, and a connection to a server survives only a few seconds of that.
- Code after an `await` does not run any more when its world has ended or its scripts were reloaded, and neither does its `finally`. The engine ends the loading screens of such code by itself.

## Moving a player: the server's screen

What moves a player or changes the world happens on the server, so the server covers that player's picture:

```csharp
[Handler]
async void OnTravel(Player player, TravelRequest request)
{
    EntityId self = Net.CharacterOf(player);
    await Net.LoadingScreen(player, "@loading.travel", async load =>
    {
        await SpawnVillage(load);
        World.Get<Transform>(self).Position = VillageGate;
    });
}
```

[Net.LoadingScreen](api:ServerNet.LoadingScreen) sends the screen, waits until the player's game says that it covers the picture (at most a second, a setting), and runs the work. The screen goes when the player's game has the state after the move and everything around the new place. Nobody sees the jump. The other players play on.

- [Net.HoldLoadingScreen](api:ServerNet.HoldLoadingScreen) without a player covers everybody in the map instance, and whoever enters later, until it is disposed: for a level the server generates in `OnStart`.
- [Net.IsLoading](api:ServerNet.IsLoading) tells who does not see the game yet, and the event [PlayerLoaded](api:PlayerLoaded) when they do: wait for everybody before a match starts, or hurt nobody behind a loading screen. The player's own game reports it, so it could lie; the engine stops believing it after a minute (*Longest loading of a player*).

## A local game waits for its player

Alone in a local game, the world stands still from the moment the new map is ready until the player sees it, so nobody is attacked behind the screen. Screens your code shows do not stop it, because the work may need its ticks. With friends in the game nothing stops. *A local game waits behind the screen* turns this off.

## Loading ahead

What will be needed soon can be loaded before, without any screen:

```csharp
_boss = await Assets.PreloadAsync(prefabs.Dragon, textures.Arena);   // in OnStop: _boss.Dispose()
```

[Assets.PreloadAsync](api:Assets.PreloadAsync) brings a prefab with everything it uses: models and textures on the graphics card, shaders, collision shapes. It stays in memory until it is disposed. [Maps.PreloadAsync](api:Maps.PreloadAsync) does the same for a whole map while the player still walks to its door. To show how far it is, use [Assets.Preload](api:Assets.Preload) and its [Progress](api:AssetPreload.Progress).

## What the engine waits for

A player who moves to another map stays in the old one, behind their screen, until the new map is read and its systems have started.

When the map changes: the map's files (a web game downloads them), its scenes, models and textures on the graphics card, the first view from the server, shaders. Then the screens your code holds. After that the engine draws the new place behind the screen until nothing around the camera is missing.

- **Longest wait for the picture** (30 s): then the screen goes even if a model is still missing, and the log names it. A file that failed to load holds nothing up. 0 waits without a limit.
- A screen your code holds has no limit. The log names one that is older than 30 s, because a forgotten one looks like a frozen game.

## Split screen

Every player's part has its own screen. While everybody waits at the same time, one picture covers the whole window with the lowest progress of them all; *One picture on a split screen* turns that off.
