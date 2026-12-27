# AMD FSR

AMD FidelityFX Super Resolution for the [Universal Render Pipeline](package:me.render.universal): the scene is drawn smaller and FSR makes the full picture from it and the frames before. **FSR Frame Generation** shows a new frame between two drawn ones. FSR runs on graphics cards of every maker, on Windows with Vulkan; the newest AMD cards run its neural network, others the version made of shaders.

## Turning it on

1. Enable the package in the **Package Manager**.
2. In its details, under **Vendor files**, read AMD's license, accept it and press **Download** (about 103 MB). The files are kept in your user folder and serve every project on this computer. Restart the editor. After an engine update that added files, press **Download** again.
3. *Project Settings → Quality*, in every level that should use it: **Upscaler** → *AMD FSR*, or *Automatic* for the best one on each player's card. **Upscaling quality** sets how small the scene is drawn, **Upscaling sharpness** sharpens the result.
4. For frame generation set **Generated frames** to 1.

Game builds for Windows get AMD's files and their license in `Vendor/me.upscaling.fsr`. Keep the license there: AMD asks for its notice to come with the libraries.

## Frame generation

- It works in the game's own window: a build, or a client the editor starts as a separate process. The editor's Game view shows only drawn frames.
- New frames make motion smoother, but input is read once per drawn frame. Start from about 60 drawn frames per second.
- The interface is drawn over the finished picture; FSR compares the two and keeps the interface sharp.
- A menu over the whole screen, a loading screen or a split screen shows only drawn frames.
- The new frames go to the display through Direct3D 12, so that they come at even times while the card draws the next frame. Where the graphics driver cannot do that, FSR presents with Vulkan; the log says which one is used.
- Known limit: when the graphics card has no time to spare, the frames can still come a little unevenly. If that shows, a limit on the frame rate gives the card some; or try XeSS Frame Generation, which was smoother on the one card compared (RTX 3070).
- FSR puts one new frame between two drawn ones, whatever number is set.

What a player can change in the game, and the other upscalers: [Upscaling and frame generation](upscaling.md).
