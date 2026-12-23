# Cameras that draw into textures and parts of the screen

Render textures (mirrors, monitors of security cameras, minimaps, portals) and split screen / picture in picture.
Roadmap item 5 ("Cameras and input, stage 2"); the touch and multi-gamepad half of that item, the game's UI per part
of the screen and render texture cameras on a schedule are in [local-players-and-touch.md](local-players-and-touch.md).

## 1. The problem (checked in the code)

- A client drew one camera: `findActiveCamera` picked the highest-priority `Camera`, `render::ClientFrame` built its
  view and `SceneRenderer::render` drew it into the caller's render target. Every other camera was ignored.
- The renderer already had what more cameras need: several render targets sharing meshes, materials and textures
  (`createTarget` / `setTarget`, used by the editor's Game view next to its Scene view), each with its own temporal
  history (TAA, exposure, shadow cache), and `render()` may run several times per frame.
- Materials and UI images name textures by asset id; the texture of a slot is resolved once per material
  (`MaterialSystem::prepareMaterial`) and kept in its descriptor set.
- A target's picture (`kColorFormat`, RGBA8 *unorm* holding sRGB-encoded values) is what the UI shows. A material that
  sampled it directly would read the sRGB bytes as linear values (too bright), and a mirror that sees itself would
  sample the image it is drawing into.

## 2. Decisions

1. **A render texture is an asset** (`.rendertexture`, `AssetType::RenderTexture`, package me.rendering): JSON with a
   size, `{"version": 1, "width": 512, "height": 512}`. Materials, UI images and the camera's `targetTexture` field
   name it by its id, like any texture; the editor's pickers and drag and drop work unchanged; a game build ships the
   file as it is (it is not a texture source that the importer converts). Considered: a texture made only from code
   (no asset). Rejected as the main path because a material made in the editor could not name it; it stays possible
   for tests and tools (`GpuResources::defineRenderTexture`).
2. **The camera draws into a target of its own; the texture is a copy.** Each render texture is an RGBA8 *sRGB* image
   (`GpuResources::createRenderTexture`) in the renderer's texture table. A camera draws into its own render target
   (sized like the texture), then `SceneRenderer::copyToRenderTexture` copies the bytes into the texture
   (`vkCmdCopyImage` / `copyTextureToTexture` between RGBA8 and RGBA8 sRGB: same size class, and WebGPU allows formats
   that differ only in sRGB). This solves both problems of §1: materials read linear colors, and the texture is never
   the image being drawn - a mirror that sees itself shows the frame before. Considered: drawing straight into the
   texture (no copy, but the self-sampling hazard and an sRGB view of a unorm image, which needs
   `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`), and two textures swapped every frame (no copy, but every material that
   shows one would need a new descriptor set each frame, and the TAA history of a target would be two frames old).
   The copy of a 512×512 texture is about 1 MB of bandwidth: nothing next to drawing the view.
3. **Parts of the screen are drawn whole and copied into place.** A camera with a smaller viewport draws into its own
   target of exactly its part's pixel size, then `SceneRenderer::copyToTarget` copies it into the caller's target at
   its offset. Considered: drawing straight into a rectangle of the caller's target (viewport and scissor in every pass).
   Rejected: the render graph's transient textures, post-processing, TAA history, screen-space effects and renderer
   features all assume the target is the view; each would need an offset. The copy keeps all of them unchanged.
4. **`ClientFrame` puts the pictures together; the caller still sees one target.** The built client, the editor's
   Game view, screenshots and automation read one image as before and need no change.
5. **Which camera draws where** (`planCameras`, me.render.universal `WorldView.h`), compatible with scenes that have
   only full-screen cameras:
   - a camera with `targetTexture` draws into it, every frame, lower priority first (a monitor that shows another
     camera's texture, later in the list, shows this frame's picture). It never draws on the screen and is never the
     active camera: not `findActiveCamera` / `Camera.FindActive`, not the audio listener (`AudioSystem`), not the
     centre of map streaming (`ClientHost::streamingCenter`);
   - the screen shows the highest-priority camera whose viewport is the whole screen (as before), and over it every
     camera with a smaller viewport, lower priority first. Without a full-screen camera the screen is cleared to black
     first: split screen. Considered: "every camera draws, by priority" (Unity's model). Rejected: today a game switches
     cameras by changing priorities, and lower-priority full-screen cameras must keep costing nothing.
6. **Viewport fields, not a rectangle type**: `viewportX`, `viewportY`, `viewportWidth`, `viewportHeight` (floats, 0..1
   from the top-left corner like the screen and the UI). The component registry has no `Vec4` kind, and four floats
   keep the C# mirror plain (`Camera.SetViewport(x, y, w, h)`). They are clamped into the screen when used
   (`cameraViewport`); pixel rectangles round the edges, not the sizes (`viewportPixels`), so halves touch exactly.

## 3. Design

### 3.1. Data

- `me::Camera` (C++ and C#, same layout): `viewportX/Y/Width/Height` (defaults 0, 0, 1, 1) and `targetTexture`
  (`uint64_t` asset id, `AssetRef` in C#, `ME_FIELD_ASSET` with `AssetType::RenderTexture`). Old scenes load with the
  defaults. Cameras are not replicated.
- `RenderTextureAsset` (me/rendering/RenderingAssets.h): `parseRenderTexture`, `readRenderTexture`,
  `writeRenderTexture`, and `renderTextureAsset(id)`, which reads it through the AssetManager (reloaded when the file
  changes) and answers null for any id that is not a render texture of the active project.

### 3.2. Renderer (me.render.universal)

- `GpuResources::textureFor(id)` (materials, UI images through `textureView`) makes a black RGBA8 sRGB image for a
  render texture at first use. `renderTextureSize(id)` says whether an id is one, and how big.
- `SceneRenderer::copyToRenderTexture(cmd, id)`: the current target's picture into the texture; when the asset's size
  changed, the image is made again in the same slot and every material's texture set is rewritten (extensions get
  `invalidateTexture`).
- `SceneRenderer::copyToTarget(cmd, target, x, y)` and `clearPicture(cmd, color)`: split screen.
- Render targets get `TRANSFER_DST` (pictures are copied into them, or they are cleared). The render graph already
  imported the target's color with `AllTransfer` among the stages of its initial state, so the next frame's first pass
  waits for the copies.
- Barriers: a picture `render()` left in `SHADER_READ_ONLY` goes to a transfer layout and back after each copy; the
  graph's final barrier already made its writes available, so only an execution dependency and the layout change are
  needed.

### 3.3. A frame (`render::ClientFrame`)

`prepareGameView` plans the cameras, builds the screen camera's view as before (or, with split screen only, the active
camera's view: overlays and the game's UI are drawn for it), then one view per render texture camera (aspect of the
texture) and per part of the screen (aspect = screen aspect × part's aspect). Lighting is collected once and shared;
the environment (volumes) is per camera, from its own position and volume layers. Draw items are collected once and
shared by every view.

`renderGameView`:

1. every render texture camera: its target (`ensureTarget` with the texture's size), `render`, `copyToRenderTexture`;
2. the caller's target: the screen camera as before, or black (`clearPicture`) when only parts of the screen draw;
3. every part of the screen: its target in its pixel size, `render`, `copyToTarget` into the caller's target.

The cameras' own targets are kept by entity from frame to frame (temporal history goes on) and destroyed when the
camera goes, its world changes or the renderer changes. A camera that appeared this frame starts its picture over
(`SceneView::cut`). Each view is labelled `Camera <name>` in the Frame Debugger and the profiler's GPU track.

### 3.4. Editor

- Create → **Render Texture** (package me.rendering's editor), an inspector with the size (presets 128..2048) and
  **Create a Camera That Draws Into It** (a `ClientOnly` camera with the texture), the number of cameras of the open
  scene that draw into it.
- The Camera inspector: viewport fields as 0..1 sliders (hidden when the camera draws into a texture), Target Texture
  takes only render textures.
- Texture pickers that take render textures too: material texture slots (Shader Graph package's material inspector),
  UI Builder's Image, component fields guessed as textures from their name.
- The Game view in edit mode shows the edited scene's cameras like a build: render texture cameras draw there too, so
  materials in the Scene view show their pictures while the Game view is open.

## 4. Stages and progress

1. Data: asset type, `RenderTextureAsset`, camera fields, C# mirror. **Done.**
2. Renderer: render texture images, copies, `TRANSFER_DST` targets. **Done.**
3. `ClientFrame`: planning, views, targets per camera, composition. Active camera, audio listener and streaming centre
   skip render texture cameras. **Done.**
4. Editor: Create menu, inspector, camera fields, pickers. **Done.**
5. Tests: `render_tests` (CPU: planning, viewports in pixels, the asset; GPU with `--gpu`: split screen halves and a
   render texture through `ClientFrame`), `Engine.Managed.Tests` (`ScreenPointToRay` in a viewport). **Done.**

## 5. Open questions

- **Cost control.** Done in part: `Camera::renderInterval` / `renderRequest` (every Nth frame, or only when asked; see
  [local-players-and-touch.md](local-players-and-touch.md)), and a cheaper quality per camera (§6). Still open:
  culling a camera whose texture no visible material or UI image uses.
- **The game's UI per part of the screen.** Done: `UiDocument::camera` and `player` (see
  [local-players-and-touch.md](local-players-and-touch.md)).
- **Statistics.** `RenderStats` and the Frame Debugger show the last `render()` of the frame (the last part of the
  screen with split screen), not the sum of the views.
- **Render textures in other formats** (HDR for reflections that go through the scene's lighting, depth for effects)
  and mipmaps (a far-away monitor shimmers): not needed by the first users.

## 6. A cheaper quality per camera

A texture camera ran every pass of the game's quality level. Two fields of `Camera` make it cheaper:

- `effects` (`CameraEffectBits`, C# `CameraEffects`): what the camera draws of what the level allows. All bits by default, so
  existing scenes look the same and effects added later are on. Ready-made levels: `Medium` (sun shadows, volumetric
  clouds, post-processing) and `Low` (none). The inspector shows them as a **Quality** list with a box per effect.
- `renderScale`: times the level's render scale.

`cameraQuality(game, camera)` (GameFrame.h) turns them into the `QualityLevel` the renderer has while that camera draws;
`applyCameraShadows` takes the shadows off the lights of that camera's view. `ClientFrame` puts the game's level back after
each camera.

Decisions:

1. **A mask over the game's level, not a second list of levels.** Considered: named camera levels in Project Settings >
   Rendering, chosen by index. Rejected: a player on Low would get monitors dearer than the screen unless every camera
   level had a variant per quality level, and an index breaks when the list is reordered. A mask can only take away.
2. **Only what belongs to one view changes.** Water, visual effects, the sky's update rate, the size of the grading LUT and
   the shadow maps' sizes stay the level's. They are resources all views share, and two cameras that disagree about them
   would make them again several times a frame.
3. **Shadows are left out through the lights**, not through `ShadowSettings`: turning those off frees the shadow maps. The
   planner keeps what the other cameras drew when a view has no shadows, so the screen's camera keeps its staggered
   cascades and cached tiles. With a second camera that has sun shadows, both draw all cascades every frame.
4. **FXAA takes the place of TAA and MSAA**, not nothing: it costs one pass and no history. A texture camera that skips
   frames has no history to blend, so it gets FXAA in place of TAA whatever its effects say.

Tests: `render_tests` (CPU: `testCameraQuality`, the shadow planner; GPU: `testCameraEffects`, which also prints the passes
and GPU time of each level).
