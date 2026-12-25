# Intel XeSS

Intel XeSS Super Resolution and Frame Generation for the [Universal Render Pipeline](package:me.render.universal): the scene is drawn smaller and XeSS makes the full picture from it and the frames before with a neural network. It is at its best on Intel Arc and runs on graphics cards of every maker, on Windows with Vulkan.

## Turning it on

1. Enable the package in the **Package Manager**.
2. In its details, under **Vendor files**, read Intel's license, accept it and press **Download** (about 101 MB). The files are kept in your user folder and serve every project on this computer. Restart the editor.
3. *Project Settings → Quality*, in every level that should use it: **Upscaler** → *Intel XeSS*, or *Automatic* for the best one on each player's card. **Upscaling quality** sets how small the scene is drawn. **Generated frames** and **Frame generator** → *Intel XeSS* show new frames between the drawn ones.

Game builds for Windows get Intel's libraries and their license in `Vendor/me.upscaling.xess`.

XeSS takes pictures from a third of the size up to the full size.

## Frame generation

XeSS Frame Generation works with every upscaler and without one. On Intel Arc it can show several new frames for a drawn one, on other makers' cards one. Xe Low Latency, which shortens the way from the input to the screen, is always on with it.

Intel makes it for Direct3D 12 only and the engine draws with Vulkan, so the package hands every finished frame to a small Direct3D 12 part that shows it. The graphics driver must let the two share pictures; when it does not, `Upscaling.FrameGenerators` says so and another generator is used.

What a player can change in the game, and the other upscalers: [Upscaling and frame generation](upscaling.md).
