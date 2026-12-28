# Upscaling and frame generation (DLSS, FSR, XeSS)

Status: **done; tried with the makers' libraries on an RTX 3070** (§6). Affects: `me.graphics` (add-ons to the Vulkan device, frame generators in the swapchain), `me.render.universal` (the upscaler hook), `me.rendering` (settings, C#), core (vendor files of packages), the editor (downloads, builds). New packages: `me.upscaling.fsr`, `me.upscaling.xess`, `me.upscaling.dlss`.

## 1. The problem

Below a render scale of 1 the engine had TAA with temporal upscaling. Players expect the graphics card makers' upscalers and frame generation by name. These are closed libraries with licenses of their own, each with another API, and they reach into places the renderer kept to itself: the Vulkan device's creation, the swapchain, the frame's timing.

| | Library | API we use | License of the binaries |
|---|---|---|---|
| NVIDIA | Streamline 2.14.16 with DLSS, DLSS-G, Reflex | Vulkan | NVIDIA's own: for applications, with notice and duties of the game's maker |
| AMD | FidelityFX (FSR) SDK 2.4.0 | Vulkan | free to redistribute with the notice |
| Intel | XeSS SDK 3.0.2 | Vulkan (frame generation: Direct3D 12 only) | Intel Simplified Software License: unmodified, with the notice |

The headers of all three are MIT and are in the packages' `third_party/`, except those of XeSS Frame Generation: Intel publishes them without such a license, so `XefgLibrary.h` declares the dozen functions it calls itself.

## 2. Decisions

1. **One hook each for upscalers and frame generators, a package per maker.** `me::render::Upscaler` and `me::render::FrameGenerator` get a `TemporalFrame` (images, jitter, camera) in the renderer's conventions; every package translates. Considered: NVIDIA Streamline as the common layer (it had plug-ins of other makers once; today only NVIDIA's are maintained), Microsoft DirectSR (Direct3D 12 only).
2. **The engine ships no vendor binaries.** package.json names them (`vendorFiles`: https address, SHA-256, size, the files to keep); the Package Manager shows the license and downloads after a person accepted it. NVIDIA's license does not let an engine under MIT hand its libraries on; the other two would allow it, but one way for all is simpler, and the engine's download stays about 150 MB smaller.
3. **The game decides, the player may change it, nothing breaks.** Quality levels store names; whatever cannot run is replaced by another one, in the end by TAA.
4. **The renderer stays on Vulkan.** The makers' Vulkan paths cover everything but XeSS frame generation, which gets a presenter of its own (§4). Considered for it: a Direct3D 12 backend of the renderer (years of upkeep for one library).

## 3. The renderer's side

- `SceneRenderer` asks `Upscalers::choose` with the level's name. `prepare` makes what the sizes need; when it fails the view falls back to TAA and is not asked again until something changes. The pass *Upscale* takes TAA's place (before motion blur, depth of field, bloom and tonemapping): the later passes run at full size.
- **Conventions** of `TemporalFrame`: jitter = how far the picture's content moves, in pixels right and down (the three SDKs agree on it); motion = now minus before in uv, all three want the way back, hence the negative scales; depth reversed; color linear HDR with the exposure in it.
- Jitter length `8 · ratio²` and a mip bias of `log2(scale) − 1` (XeSS: `log2(scale)`). Samplers exist per bias.
- **Noise in the picture must be another one in every frame.** An upscaler keeps what stays where it is on the screen, because that is what the scene's own detail looks like. The engine's TAA hides such noise (it clips the history to the 3 × 3 pixels around), so it went unseen for a while: ambient occlusion turned its noise by 0.06 a frame, and the soft edge of the sun's shadow (PCSS), screen-space reflections and the water's never changed it. With DLSS and FSR they were small diagonal stripes, also at Native. Now they turn by about the golden ratio a frame wherever frames are averaged, and stay still where they are not. AO starts from a 4 × 4 tile that its blur removes completely, so there is hardly any noise left in a single frame either. The one exception is the last step to 8 or 10 bits, after the upscaler: its dither stays still for frame generation.
- `recordVulkan` puts a library's commands into a command list; the renderer binds everything again after it.

## 4. The device and the swapchain

- `VulkanAddon` (registered when a package's library loads) may add instance and device extensions, features and queues, and may name a library that stands in for the Vulkan loader (Streamline). Without add-ons the device is made exactly as before.
- **The editor makes its window before a project is open**, so the packages of the project are too late. `loadGraphicsAddons` loads the libraries of those packages whose vendor files are installed before the window. After a download the editor has to start again. A game client loads its packages first.
- `VulkanFrameGenerator` stands in for the swapchain functions. `FrameGeneration::request` is called every frame by whoever draws the game; when the choice changes, the swapchain is made again through the generator. A frame nobody prepared is presented as it is.
- **FSR** presents through Direct3D 12 like XeSS (`FsrPresenter`, below), for the reason in the next section. Where the driver does not share pictures with Direct3D 12, or AMD's files for it are missing, AMD's swapchain for Vulkan takes its place: it needs three queues besides the renderer's (compute, present, acquire) and submits to the renderer's queue from its own thread, so every use of the queue holds `queueMutex()`.
- **DLSS** hooks the Vulkan functions itself. DLSS-G is loaded only while it is used, because loaded it costs a copy per frame; Reflex runs with it, fed by `FrameMarker`s. Its swapchain has no vsync (NVIDIA supports that with Direct3D 12 only). No over-the-air updates: a game runs what it was tested with.

- **XeSS** Frame Generation exists for Direct3D 12 only. `Direct3DPresenter` (me.graphics; a library adds its swapchain and its calls, `XessPresenter` and `FsrPresenter`) makes a Direct3D 12 device on the same card and the library's swapchain on the window. The swapchain images the renderer draws into are Direct3D 12 textures that Vulkan imported (`VK_KHR_external_memory_win32`), three of them, each with copies of the depth, the motion and the picture without the UI. One Direct3D 12 fence, imported as a timeline semaphore, orders both sides: drawn (Vulkan), copied and presented (Direct3D 12), free again. Depth goes through a buffer, because Vulkan copies it into a colour format in no other way. The cost: about two copies of the picture per frame. Xe Low Latency is required by the library and gets the `FrameMarker`s.

### What the player sees of it

A game cannot tell from its frames whether new ones are shown: `Stat.Fps` and the frame time are of the drawn ones. So every generator says how many pictures its library presented (`FrameGeneration::shown`: AMD's present count, Intel's status of the last present, NVIDIA's state), and `Stat.ShownFps` is their number per second over the last half second. F3 shows both numbers. `Upscaling.FrameGenerationProblem` says why frames that were asked for are not generated.

The number says that pictures were presented, not that they were presented at the right moment: two pictures right after each other count as two and look like one, with a tear where the display does not wait. A graphics card without time to spare did that to XeSS in the photoreal demo: when a frame is finished, the next one is already waiting to be drawn, and the work for the new frame competes with it.

- **XeSS**: Intel's library makes the new frames in the Direct3D 12 queue it is given and presents from a queue of its own with a high priority. In a Direct3D 12 game that first queue is the game's, so the new frames are made before the next frame is begun; here the game draws with Vulkan, beside it. So the renderer's next submission waits on the card until that queue is done with the frame before (`Direct3DPresenter::acquire`), and the queue has a high priority. Judged by eye on an RTX 3070 in full screen, by the person who had reported the tearing: very smooth with it. The times on the display, and what the wait costs in drawn frames, were not measured yet.
- **FSR**: its swapchain for Vulkan makes both pictures in the renderer's queue right behind the frame, so they are ready before the next frame is begun. But it presents the drawn one with an ordinary Vulkan present half a frame later, in the middle of the next frame. On the RTX 3070 both generators were tried in one build: 49 frames a second drawn where the card needed 16 ms for one, with frame times that swung between 2 and 40 ms. The driver's present of Vulkan can stand behind a frame that is queued after it; that is what made the game uneven without frame generation too, until the next frame was held back. With frame generation that is no way out, because the second present always falls into a frame. AMD's swapchain for Direct3D 12 presents from a queue with a high priority, as Intel's does, so FSR takes that way.

  That was not enough. Recorded on the RTX 3070 (PresentMon, 2560x1440, full screen, V-Sync, 8 seconds, one run each), AMD's swapchain called present every 8.5 and 8.9 ms, but the display changed after 13.3 and 4.2 ms in turn; with XeSS after 11.2 and 6.0 ms, which looks smooth. AMD composes the drawn picture on its own queue only after the new one went out. By then the card is at the next frame, and other work gets in only between two submissions, however high its priority; the renderer sent a frame in one. So with FSR a frame goes to the card in about 24 submissions (`VulkanContext::setFrameParts`; a new command buffer binds again what the passes before left bound). Three buffers instead of two, a queue of normal priority, no wait of the next frame and AMD's looser pacing were recorded too: none was even at FSR's full frame rate. Judged by eye on the same card with the split: acceptable, but the frames are still a little unstable, with a slight drop at times. The display times with it were not recorded. **Known limit:** XeSS Frame Generation is the smoother one on that card.

## 5. Vendor files

`<user cache>/MultiEngine/Vendor/<package>/<version>/`, once per computer. Order of search: `$ME_VENDOR_DIR/<package>`, `Vendor/<package>` next to the program, the user's cache. A download goes to a `.part` folder, is checked against its SHA-256 and only then moved into place. The version is compiled into the package too; a test compares both. `GameBuild` copies the files with their licenses into client builds for the platforms named and warns when they are missing.

## 6. Tests

- `render_tests --gpu <out> --upscaling-only --validation`: stand-ins for an upscaler and a frame generator, on lavapipe: images, sizes, layouts, the direction of the jitter, falling back, changing at run time, the swapchain through a generator.
- The same run looks at the noise an upscaler gets (`testUpscalerNoise`): ambient occlusion beside a wall and a wide soft shadow, one frame against the mean of eight. Of the shadow's noise 93 % were left in the mean before the change above, 26 % now.
- `fsr_tests`, `xess_tests`, `dlss_tests`: the manifest fits the code, reasons, quality settings. `engine_tests`: vendor files of a manifest.
- `render_tests --vendors <packages folder> [--gpu <out>]`: the real libraries, on Windows with a graphics card and the vendor files (by hand, not in CI). It compares each upscaler's picture, moving and still, with the one drawn at full size and with the engine's own scaling, and watches the window on the screen for frames between the drawn ones.

The check of the frame generators has two parts: a slow game of 20 frames a second whose graphics card is idle most of the time, and one that keeps the card busy without a pause (4K pictures nobody sees, until a frame takes 13 ms). The second is the one that shows new frames made too late: they are counted as shown and hardly ever seen.

On an RTX 3070 (driver 616.92, 960x540) every upscaler and the frame generation of FSR and XeSS worked. The difference from the full picture, moving / still:

| Quality | Engine | DLSS | FSR | XeSS |
|---|---|---|---|---|
| Native | 0.0038 / 0.0025 | 0.0076 / 0.0059 | 0.0056 / 0.0045 | 0.0072 / 0.0055 |
| Quality | 0.0068 / 0.0067 | 0.0080 / 0.0062 | 0.0062 / 0.0057 | 0.0076 / 0.0056 |
| Performance | 0.0103 / 0.0103 | 0.0068 / 0.0055 | 0.0065 / 0.0061 | 0.0083 / 0.0058 |

(The full picture is drawn with the engine's TAA, so the engine's own column has an advantage at Native.) XeSS shows ragged edges on thin things that move; they are clean when still. With frame generation 46 to 49 % of the looks at the screen showed a place between two drawn ones, without it none.

**FSR without a graphics card.** AMD's own libraries (FSR 3.1.6) run on Linux in Wine on lavapipe, over frames written to files by a stand-in upscaler: a small Windows program loads them and gives them color, depth, motion and jitter as `FsrUpscaler` does. (lavapipe's only kind of memory is visible to the CPU, and AMD's code does not accept that for images, so the program has to answer `vkGetPhysicalDeviceMemoryProperties` in its place.) With it: the signs of jitter and motion are right (turned around, the error grows by 30 % and by 116 %), and the noise along a wide soft shadow falls from 2.95 to 1.14 of 255 in a still picture and from 1.46 to 1.09 in a moving one, that of ambient occlusion from 0.27 to 0.06 and from 0.16 to 0.04. Whether DLSS does the same has to be seen on a card.

What the card showed that the stand-ins could not: Windows does not load `d3d12.dll` or `nvapi64.dll` by name when asked to search beside the file too (`native::open`), and Streamline and FSR use Vulkan features they do not ask for (`requestDevice` of their add-ons).

## 7. Open

- XeSS Frame Generation starts again with every new size of the window.
- No mask for particles and transparent surfaces that have no motion vectors: they may leave trails.
- Samplers of terrains and of renderer extensions with their own do not get the mip bias.
- The Frame Debugger shows the upscaling as one step and cannot replay into it.
- DLSS on Linux.
- DLSS Frame Generation was never seen working: it needs a GeForce RTX 40.
- DLSS upscaling with the frame generation of FSR or XeSS: Streamline says once that its `presentCommon()` was not observed, because those present past it. The picture is right and memory stayed flat for 6000 frames; changing the window's size in this state was not measured.
- Mistakes inside AMD's library that Vulkan validation reports (formats its shaders declare, the state of its back buffers, three small semaphores left by each of its swapchains) are AMD's to repair; `vendor_test.inl` lists them.
