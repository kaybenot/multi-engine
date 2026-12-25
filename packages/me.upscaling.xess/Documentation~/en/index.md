# Intel XeSS

Intel XeSS Super Resolution for the [Universal Render Pipeline](package:me.render.universal): the scene is drawn smaller and XeSS makes the full picture from it and the frames before with a neural network. It is at its best on Intel Arc and runs on graphics cards of every maker, on Windows with Vulkan.

## Turning it on

1. Enable the package in the **Package Manager**.
2. In its details, under **Vendor files**, read Intel's license, accept it and press **Download** (about 78 MB). The files are kept in your user folder and serve every project on this computer. Restart the editor.
3. *Project Settings → Rendering → Quality*, in every level that should use it: **Upscaler** → *Intel XeSS*, or *Automatic* for the best one on each player's card. **Upscaling quality** sets how small the scene is drawn.

Game builds for Windows get Intel's library and its license in `Vendor/me.upscaling.xess`.

XeSS takes pictures from a third of the size up to the full size. XeSS Frame Generation is not in this package: Intel makes it for Direct3D 12 only, and the engine draws with Vulkan. With XeSS as the upscaler, frame generation comes from [AMD FSR](package:me.upscaling.fsr) when that package is there.

What a player can change in the game, and the other upscalers: [Upscaling and frame generation](upscaling.md).
