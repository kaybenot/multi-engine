# NVIDIA DLSS

NVIDIA DLSS for the [Universal Render Pipeline](package:me.render.universal), on Windows with Vulkan:

- **DLSS Super Resolution** (GeForce RTX): the scene is drawn smaller and DLSS makes the full picture from it and the frames before with a neural network. With *Native* quality it is **DLAA**: only anti-aliasing.
- **DLSS Frame Generation** (GeForce RTX 40 series and newer): one new frame between two drawn ones, more on cards that can. It brings **Reflex**, which lowers the delay between the player's hand and the picture.

## Turning it on

1. Enable the package in the **Package Manager**.
2. In its details, under **Vendor files**, read NVIDIA's license, accept it and press **Download** (about 276 MB; what stays on the disk is smaller). The files are kept in your user folder and serve every project on this computer. Restart the editor.
3. *Project Settings → Quality*, in every level that should use it: **Upscaler** → *NVIDIA DLSS*, or *Automatic* for the best one on each player's card. **Upscaling quality** sets how small the scene is drawn.
4. For frame generation set **Generated frames** to 1 or more.

Game builds for Windows get NVIDIA's files and their licenses in `Vendor/me.upscaling.dlss`.

## Before the game comes out

The libraries are under NVIDIA's own license, not the engine's MIT license, and whoever makes the game accepts it. Among other things a game names DLSS and shows NVIDIA's marks on its splash screen, in its about box and in its credits, and its maker tells NVIDIA about a commercial game [before the release](https://developer.nvidia.com/sw-notification). Read the current text; this page is only a pointer to it.

## Frame generation

- It works in the game's own window: a build, or a client the editor starts as a separate process. The editor's Game view shows only drawn frames.
- Windows needs *Hardware-accelerated GPU scheduling* (Settings → System → Display → Graphics). When it is off the game says so in `Upscaling.FrameGenerators`.
- With Vulkan it does not go with vsync: while it is on, the window is shown without it.
- A menu over the whole screen, a loading screen or a split screen shows only drawn frames.

DLSS does not update itself: the game runs the version it was built with.

What a player can change in the game, and the other upscalers: [Upscaling and frame generation](upscaling.md).
