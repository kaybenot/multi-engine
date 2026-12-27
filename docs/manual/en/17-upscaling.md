# Upscaling and frame generation

An **upscaler** draws the scene smaller than the screen and makes the full picture from it and the frames before. The game gets more frames per second, and the picture stays close to one drawn at full size. **Frame generation** shows new frames between the drawn ones, so motion looks smoother.

The engine's own way needs nothing: a **render scale** below 1 with TAA. The libraries of the graphics card makers do it better and are packages, off by default:

| Package | Upscaler | Frame generation | Runs on |
|---|---|---|---|
| [NVIDIA DLSS](package:me.upscaling.dlss) | DLSS Super Resolution, DLAA | up to several new frames (RTX 40 series and newer), with Reflex | GeForce RTX |
| [AMD FSR](package:me.upscaling.fsr) | FSR | one new frame | cards of every maker |
| [Intel XeSS](package:me.upscaling.xess) | XeSS Super Resolution | one new frame, on Intel Arc up to several, with Xe Low Latency | cards of every maker, best on Intel Arc |

All of them need Windows and Vulkan. On other systems, in a browser, with WebGPU and on cards that cannot run any, the same settings draw with TAA, so a game can always leave them on.

## Turning it on

1. Enable the packages in the **Package Manager**. A game can have all three.
2. The makers' libraries are not part of the engine, because their licenses are between the maker and whoever makes the game. In the package's details, under **Vendor files**, read the license, accept it and press **Download**. This is once per computer. Restart the editor.
3. In *Project Settings → Quality* every level has:

| Setting | What it does |
|---|---|
| **Upscaler** | *Off*, *Automatic* (the best one on the player's card: DLSS on GeForce RTX, FSR or XeSS elsewhere) or one by name |
| **Upscaling quality** | how large the scene is drawn: *Native* 100 % (only anti-aliasing), *Quality* 67 %, *Balanced* 59 %, *Performance* 50 %, *Ultra performance* 33 %, *Custom*: the level's render scale |
| **Upscaling sharpness** | more sharpness, for upscalers that have it (FSR) |
| **Generated frames** | new frames between two drawn ones, 0 is off |
| **Frame generator** | *Automatic* or one by name |

An upscaler takes the place of the level's anti-aliasing. When the named one cannot run on the player's computer another one does, and when none can, TAA scales the picture up.

Building the game copies the libraries and their licenses to `Vendor/<package>` next to it. When they are not on the computer that builds, the build says so and the game runs without them.

## Letting the player choose

`Upscaling` (C#, on the client) lists what the game was built with and what runs on this computer, and changes the level's settings for this player:

```csharp
foreach (UpscalerInfo u in Upscaling.Upscalers)
    AddOption(u.Name, enabled: u.Available, tooltip: u.Reason);

Upscaling.Upscaler = "fsr";                    // or Upscaling.Auto, Upscaling.None; null: the quality level's
Upscaling.Quality = UpscaleQuality.Balanced;
Upscaling.GeneratedFrames = 1;                 // twice the frames
```

What is set lasts until the game ends: save the choice with [Prefs](data.md) and set it at start. `Upscaling.ActiveUpscaler` and `Upscaling.ActiveGeneratedFrames` say what works now.

## Frame generation: what to expect

- It is for games that already draw about 60 frames per second. Input is read once per drawn frame, so the game does not answer faster, and below 40 the new frames show mistakes.
- It works in the game's own window, not in the editor's Game view.
- A split screen, a loading screen and a menu that hides the world show only drawn frames.
- A counter of drawn frames (`Stat.Fps`, the frame time) shows the lower number. `Stat.ShownFps` counts what the display gets, the generated frames too; **F3** in a game build shows both.
- No new frames? `Upscaling.FrameGenerationProblem` says why, in words for the player, and F3 shows it too.
- Without V-Sync a picture may tear where the display has no G-Sync or FreeSync, or where the shown frame rate is above its refresh rate. Turn V-Sync on, or limit the drawn frames to less than half the refresh rate. DLSS Frame Generation paces its frames itself and turns V-Sync off.

## Good to know

- Do not draw a half-transparent surface as random dots (**Alpha Clip** against **Random Range** or **Dither**). Dots that stay where they are on the screen become a pattern of stripes, and dots that change with **Time** run out of precision after some minutes of play: neighbouring pixels then get the same number, and an upscaler shows dark spots in diagonal rows. Make the material transparent instead: it takes the light around it like a solid one.
- The first camera of the screen is upscaled. Cameras that draw into [render textures](input-and-cameras.md) use TAA or FXAA.
- Textures are read sharper to match the full size, so a material that shimmers at full size shimmers here too.
- Something is wrong with the picture? Start the game with the environment variable `ME_VENDOR_DIR=off`: the libraries are not loaded, and the difference shows whether they are the cause.
- With [HDR on the display](package:me.rendering) all three upscale as before. DLSS Frame Generation works with HDR10 only, FSR and XeSS with every kind of HDR output.
