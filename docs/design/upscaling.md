# Upscaling and frame generation (DLSS, FSR, XeSS)

Status: **DLSS, FSR and XeSS upscaling, DLSS and FSR frame generation done; XeSS frame generation open** (§7). Affects: `me.graphics` (add-ons to the Vulkan device, frame generators in the swapchain), `me.render.universal` (the upscaler hook), `me.rendering` (settings, C#), core (vendor files of packages), the editor (downloads, builds). New packages: `me.upscaling.fsr`, `me.upscaling.xess`, `me.upscaling.dlss`.

## 1. The problem

Below a render scale of 1 the engine had TAA with temporal upscaling. Players expect the graphics card makers' upscalers and frame generation by name. These are closed libraries with licenses of their own, each with another API, and they reach into places the renderer kept to itself: the Vulkan device's creation, the swapchain, the frame's timing.

| | Library | API we use | License of the binaries |
|---|---|---|---|
| NVIDIA | Streamline 2.14.16 with DLSS, DLSS-G, Reflex | Vulkan | NVIDIA's own: for applications, with notice and duties of the game's maker |
| AMD | FidelityFX (FSR) SDK 2.4.0 | Vulkan | free to redistribute with the notice |
| Intel | XeSS SDK 3.0.2 | Vulkan (frame generation: Direct3D 12 only) | Intel Simplified Software License: unmodified, with the notice |

The headers of all three are MIT and are in the packages' `third_party/`.

## 2. Decisions

1. **One hook each for upscalers and frame generators, a package per maker.** `me::render::Upscaler` and `me::render::FrameGenerator` get a `TemporalFrame` (images, jitter, camera) in the renderer's conventions; every package translates. Considered: NVIDIA Streamline as the common layer (it had plug-ins of other makers once; today only NVIDIA's are maintained), Microsoft DirectSR (Direct3D 12 only).
2. **The engine ships no vendor binaries.** package.json names them (`vendorFiles`: https address, SHA-256, size, the files to keep); the Package Manager shows the license and downloads after a person accepted it. NVIDIA's license does not let an engine under MIT hand its libraries on; the other two would allow it, but one way for all is simpler, and the engine's download stays about 150 MB smaller.
3. **The game decides, the player may change it, nothing breaks.** Quality levels store names; whatever cannot run is replaced by another one, in the end by TAA.
4. **Vulkan stays the only backend these need.** The makers' Vulkan paths cover everything but XeSS frame generation.

## 3. The renderer's side

- `SceneRenderer` asks `Upscalers::choose` with the level's name. `prepare` makes what the sizes need; when it fails the view falls back to TAA and is not asked again until something changes. The pass *Upscale* takes TAA's place (before motion blur, depth of field, bloom and tonemapping): the later passes run at full size.
- **Conventions** of `TemporalFrame`: jitter = how far the picture's content moves, in pixels right and down (the three SDKs agree on it); motion = now minus before in uv, all three want the way back, hence the negative scales; depth reversed; color linear HDR with the exposure in it.
- Jitter length `8 · ratio²` and a mip bias of `log2(scale) − 1` (XeSS: `log2(scale)`). Samplers exist per bias.
- `recordVulkan` puts a library's commands into a command list; the renderer binds everything again after it.

## 4. The device and the swapchain

- `VulkanAddon` (registered when a package's library loads) may add instance and device extensions, features and queues, and may name a library that stands in for the Vulkan loader (Streamline). Without add-ons the device is made exactly as before.
- **The editor makes its window before a project is open**, so the packages of the project are too late. `loadGraphicsAddons` loads the libraries of those packages whose vendor files are installed before the window. After a download the editor has to start again. A game client loads its packages first.
- `VulkanFrameGenerator` stands in for the swapchain functions. `FrameGeneration::request` is called every frame by whoever draws the game; when the choice changes, the swapchain is made again through the generator. A frame nobody prepared is presented as it is.
- **FSR** replaces the swapchain by one of its own and needs three queues besides the renderer's (compute, present, acquire). It submits to the renderer's queue from its own thread, so every use of the queue holds `queueMutex()`.
- **DLSS** hooks the Vulkan functions itself. DLSS-G is loaded only while it is used, because loaded it costs a copy per frame; Reflex runs with it, fed by `FrameMarker`s. Its swapchain has no vsync (NVIDIA supports that with Direct3D 12 only). No over-the-air updates: a game runs what it was tested with.

## 5. Vendor files

`<user cache>/MultiEngine/Vendor/<package>/<version>/`, once per computer. Order of search: `$ME_VENDOR_DIR/<package>`, `Vendor/<package>` next to the program, the user's cache. A download goes to a `.part` folder, is checked against its SHA-256 and only then moved into place. The version is compiled into the package too; a test compares both. `GameBuild` copies the files with their licenses into client builds for the platforms named and warns when they are missing.

## 6. Tests

- `render_tests --gpu <out> --upscaling-only --validation`: stand-ins for an upscaler and a frame generator, on lavapipe: images, sizes, layouts, the direction of the jitter, falling back, changing at run time, the swapchain through a generator.
- `fsr_tests`, `xess_tests`, `dlss_tests`: the manifest fits the code, reasons, quality settings. `engine_tests`: vendor files of a manifest.
- What the real libraries draw needs a Windows computer with a graphics card.

## 7. Open

- **XeSS Frame Generation** exists for Direct3D 12 only. It needs a presenter of its own: the finished picture, depth and motion shared with a Direct3D 12 device, Intel's swapchain on the window, XeLL for latency. It fits behind `VulkanFrameGenerator` without changes to the renderer.
- No mask for particles and transparent surfaces that have no motion vectors: they may leave trails.
- Samplers of terrains and of renderer extensions with their own do not get the mip bias.
- The Frame Debugger shows the upscaling as one step and cannot replay into it.
- DLSS on Linux.
