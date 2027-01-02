# Supported hardware and graphics tiers

The game client draws through one of two graphics APIs and at one of two renderer tiers. It picks them itself at start; the game and its scripts look and behave the same, only the most expensive effects differ.

| | **Full** tier | **Compat** tier |
|---|---|---|
| Vulkan | Vulkan 1.3, or 1.2 with `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` and buffer device address | Vulkan 1.1 or newer |
| WebGPU (package [Graphics (WebGPU)](package:me.graphics.webgpu)) | — | Direct3D 12, Direct3D 11 (feature level 11) or Vulkan, through Dawn |

## What a game needs

- **Without the WebGPU package**: a graphics card with a Vulkan 1.1 (or newer) driver. Current cards with an up-to-date driver get the Full tier.
- **With the WebGPU package** (Package Manager → Graphics (WebGPU)): also any Windows computer with a Direct3D 12 or Direct3D 11 (feature level 11) card, even without a Vulkan driver, at the Compat tier. The game build is about 11 MB larger then (`webgpu_dawn.dll`).
- The editor needs Vulkan (any tier).

## How the client chooses

1. Vulkan: the Full tier when the card has everything Full needs, otherwise Compat.
2. When Vulkan cannot run (no driver, a card that is too old) and the game has the WebGPU package: WebGPU through Direct3D 12, then Direct3D 11, then Vulkan through Dawn. Graphics cards only; drawing on the CPU (WARP) has to be forced.
3. When nothing runs: one message with the reason for each API and what the game needs.

What was chosen and why is in `client.log` (`graphics: ...` lines) and on the **F3** overlay of the client: the API, the card, the tier, why this tier, why this API. In C#: `Graphics.Backend`, `Graphics.Tier`, `Graphics.TierReason`, `Graphics.BackendReason`, `Graphics.Adapter`.

## Changing the choice

In this order, the last one wins:

| Where | What |
|---|---|
| Project Settings → Rendering → **Graphics API** | the API game clients try first (Auto, Vulkan first, WebGPU first) |
| Project Settings → Rendering → **Full tier** | off: Compat on every computer (to test how the game looks on older cards) |
| The game's own settings menu | the player's choice, stored in their Prefs: `GraphicsSettings.SetApi(Prefs, GraphicsApi.WebGPU)`, then `Session.Restart()`. Show the WebGPU option only when `GraphicsSettings.IsApiAvailable(GraphicsApi.WebGPU)` |
| The command line | `--rhi=vulkan`, `--rhi=webgpu`, `--rhi=webgpu-d3d11`, `--rhi=webgpu-vulkan`, `--rhi=webgpu-warp`, `--tier=compat`, `--tier=full` |

The project's and the player's settings are preferences: when that API cannot run on the computer, the game uses the other one. An API given with `--rhi` runs or the game ends with a message (for testing).

## What works at which tier

| | Full | Compat |
|---|---|---|
| Lighting (clustered forward), PCF / PCSS shadows | full | full, at most 2 sun shadow cascades |
| Volumetric clouds | as in the quality settings | low quality (≤ 1) |
| Volumetric fog | as in the quality settings | coarser grid (tiles ≥ 16 px, ≤ 32 slices) |
| GTAO (ambient occlusion) | as in the volume | off |
| SSR (screen-space reflections) | as in the volume and the quality settings | off |
| Water | as in the quality settings | low quality (≤ 1) |
| Materials and Shader Graph, VFX Graph, terrain, TAA, MSAA, post-processing, depth of field, motion blur, UI, renderer features | full | full |
| Light assignment and culling on the GPU (multi-draw indirect) | yes | yes; on WebGPU a draw call per batch instead of multi-draw |
| Occlusion culling | yes | yes |

**Textures on WebGPU, browsers included.** A shader there reads at most 16 textures, the renderer's and the material's together. A lit material with one texture gets everything; one with more goes without some of the renderer's, in this order: contact shadows, a detail of screen-space global illumination (its normals), cloud shadows, decals and the patterns of lights, the directions of lightmaps, reflection probes (the sky is reflected instead). A see-through material keeps everything up to 3 textures. The deferred path lights with 5 textures of its own, so patterns of lights (cookies) do not show there. A lit material with more than 7 textures does not work on WebGPU: put maps together in the channels of one texture, or use a texture array.

The renderer applies these limits itself; `SceneRenderer::quality()` returns what it really draws. A game may hide options that are not there on Compat (`Graphics.Tier == GraphicsTier.Compat`).

## Work on the GPU: lights and culling

Two jobs of the renderer can run on the CPU or on the GPU (Project Settings → Rendering → **Light assignment** and **Culling**; Auto by default):

- **Light assignment** sorts the lights of a view into the clusters of clustered forward lighting. On the GPU a compute shader does it, one thread per cluster, which pays off with many lights: Auto uses it from 128 lights in view. A cluster keeps up to 256 lights on the GPU.
- **Culling** drops objects outside the camera, outside each sun shadow cascade and outside the shadows of local lights. On the GPU a compute shader tests every object's bounding sphere and writes the visible ones and the draw arguments, and objects whose materials share a shader are drawn with one multi-draw indirect call, whatever meshes they have (see the mesh arena and material batching below). Auto uses it from 256 objects or 64 animated ones. WebGPU, and so every game in a browser, has no multi-draw: there each group of the same mesh and material is an indirect call of its own. The shadow of a local light is only drawn again when something in it moved, appeared or disappeared, so lamps in a quiet street cost almost nothing.

**Occlusion culling** (the setting below Culling): objects hidden behind others, such as the rooms behind a wall or the houses behind the first row, are not drawn, and neither are parts of a terrain behind its hills. The same goes for shadows: what the sun cannot see, such as the furniture under a roof, and what a lamp cannot see, such as the room next door, is left out of the shadow maps. The picture stays the same: what comes into view is found in the same frame, so nothing appears late. There is nothing to bake and nothing to mark, every opaque object and the terrain hide what is behind them. It works where the GPU culls. Auto uses it from 1024 objects or 1 million triangles, for a terrain also from 64 of its patches in view (on WebGPU the shadows only take part with **On**); **Off** can be faster in open scenes where little is hidden, **On** uses it for small scenes too. "Occluded instances" in the performance statistics says how many objects it left out, "Occluded shadow casters" and "Occluded terrain patches" the rest. Objects whose material moves vertices (wind, waves) are always drawn.

**Depth first** (the setting below Occlusion culling): the depth of all opaque objects is drawn before their colors, so that light and shadows are worked out only for the surfaces one sees, not for every wall and leaf behind them. The picture stays the same. Ambient occlusion, reflections, contact shadows and global illumination on the screen need that depth anyway; without them, Auto uses it in scenes with alpha-clipped materials (leaves, fences) or from 4 lamps. **Off** can be faster where little is covered and lighting is simple.

**Mesh arena** (the setting below Depth first): static meshes share vertex and index buffers, so one call can draw many different models of a material. The number is how big a shared buffer gets (128 MB by default, for vertices and indices each) before another one is added; with more buffers there are a few more draw calls, nothing else changes. A bigger mesh gets a buffer of its own size, and 0 gives every mesh its own buffers. Not used on WebGPU.

**Mesh memory** (512 MB by default): when the meshes on the graphics card take more than this, those that nothing has shown for about five seconds are dropped, the ones not used for the longest time first, and loaded again when something shows them. This keeps the memory of a long journey through a big world steady. Used is what an entity in the world refers to, also behind the camera; such meshes always stay, so a value that is too small only means that models are loaded more often. 0: no limit, every mesh stays until the game ends. "Meshes on the GPU" in the performance statistics (Memory) says what they take.

**Texture streaming** (on by default): a texture starts with its small levels, and its sharp ones are loaded in the background when something near or large on the screen shows it. The memory they may take is a value of each quality level (Quality → **Texture memory**: 512 MB on Low, 1 GB on Medium, 2 GB on High, 4 GB on Ultra; 0: as much as the card has). When the picture needs more, all textures are a little less sharp, those out of view first. A game can offer it in its menu with `GraphicsSettings.TextureMemoryMB`, and `TextureStreaming.IsSharp` says when a loading screen may go. **Texture upload per frame** (8 MB) is how much is copied to the card in one frame: more makes a new place sharp sooner, less keeps frames shorter. A texture with **Always sharp** in its import settings is loaded whole. "Textures on the GPU" and "Textures getting sharper" in the performance statistics show how it goes, and "Textures needed" is what the picture would take without the limit: a limit above it changes nothing. In a browser this saves memory of the graphics card, not the download.

**Material batching** (on by default): objects whose materials use the same shader graph are drawn with one call; each keeps the values and textures of its own material. So the number of draw calls follows the number of different shaders on screen, not the number of materials, and a few shader graphs with many materials are cheaper than many graphs. Textures of different materials can share a call on Vulkan graphics cards with descriptor indexing (nearly all of the last ten years). On other cards, on the Compat tier and on WebGPU, materials that only differ in values share a call, and those with other textures get their own. The picture is the same with the setting off.

**Animated characters** are posed together, one compute dispatch per model, and where the GPU culls they are drawn together too, each in its own pose. On WebGPU every part of a character is a draw call. Shader graphs that read *Bind Pose Position* or *Bind Pose Normal* draw animated characters one by one everywhere.

Both give the same picture as the CPU. The Profiler shows them as the passes "Light Clusters", "GPU Culling", "Occlusion Culling" and "Shadow Caster Culling"; the draw call count drops with GPU culling. The design and its limits: `docs/design/gpu-driven.md` in the engine's repository.

## Testing without other hardware

| To check | Do |
|---|---|
| how the game looks at Compat, in the editor | Preferences → Graphics → **Compat tier preview** (after restarting the editor) |
| a client at Compat | `--tier=compat`, or Project Settings → Rendering → Full tier off |
| an older Vulkan card | the variable `ME_VULKAN_MAX_API=1.1` (the card is seen as Vulkan 1.1: render passes and classic barriers); the real limits of old cards are simulated by the Khronos Profiles layer of the Vulkan SDK, e.g. the profile `VP_LUNARG_desktop_baseline_2022` |
| a client on WebGPU | `--rhi=webgpu` (Direct3D 12) or `--rhi=webgpu-d3d11`; `--rhi=webgpu-warp` draws on the CPU, no card needed |
| a computer without Vulkan | the variable `SDL_VULKAN_LIBRARY=none.dll` (SDL finds no Vulkan): the client goes over to WebGPU if the game has the package |
| several clients on different APIs at once | Build Settings → **Graphics of the clients**: each Build And Run client with its own API and tier, all on the same server |

## Browsers and mobile devices

A game runs in browsers with WebGPU: Build Settings → **Web** makes a site with the whole game (`docs/design/web-builds.md`). An installed engine needs no other tools for it. The first Web build downloads .NET for browsers from the internet (about 30 MB), later ones work without it.

**Build And Run** (or **Open in the browser** for the last build) plays the game in your browser, from a small web server that only your computer can reach. Opening `index.html` from the folder does not work: browsers load a game only from a web server. Without the editor: `dotnet <engine>/bin/tools/Engine.Tools.dll serve <Builds/Web/Game> --open`.

What players download: the engine and .NET (about 6.3 MB), then the game's content. In a game with several maps (Project Settings → Maps), meshes, textures and sounds that **only one map uses** are downloaded when a player goes to that map; the [loading screen](loading-screens.md) waits for them. The build finds this out by itself, and the build log lists the package of each map. To keep the start small:

- make a light map (a menu, a hub) the default map: what it uses is part of the first download;
- refer to assets from scenes and prefabs. An asset a script names (its id, path or name) is downloaded at the start, because any map may ask for it. An id the script puts together while the game runs cannot be seen by the build: such an asset arrives late, with a warning in the browser's console.

Put the site on a server as it is. Packages are kept in the browser's cache, so a returning player downloads only what changed.

**Threads.** By default a game in a browser runs on one processor core. With Project Settings → Player → **Threads in the browser** the site gets a second build of the engine, in which physics, animation and loading use several cores. Browsers allow it only when the web server sends two headers with every file:

```
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```

- Without them the same site works too: the page takes the build without threads. Nothing has to be changed in the game.
- Netlify and Cloudflare Pages read the headers from the file `_headers` the build puts into the site. Other servers need them in their configuration. GitHub Pages cannot send them. On itch.io it is an option of the game's page (SharedArrayBuffer support).
- On such a page, files from other sites (ads, analytics, pictures) load only if those sites allow it.
- On your computer **Open in the browser** sends them. `?threads=0` in the address turns threads off, to compare.
- A Web build takes about twice as long with this on.

**Without threads the game's own C# has one thread too.** `Task.Run` works there, its work is done between frames, but nothing may wait for it: `task.Wait()` and `task.Result` of a task that is not done throw `PlatformNotSupportedException`. Look at `task.IsCompleted` every frame instead, or do the work at once when it cannot wait:

```csharp
if (!task.IsCompleted && OperatingSystem.IsBrowser()) task = Task.FromResult(Make(piece));
```

Android and iOS: not yet; an estimate of the work is in `docs/design/rhi.md`, chapter "Platformy".
