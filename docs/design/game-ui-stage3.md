# Game UI, stage 3 (the me.ui package)

Roadmap item 12: UI drawn into render textures in the world (in-game screens, terminals, control panels), masks of any
shape, and a timeline for animations in the UI Builder. Stage 2 is in [game-ui-stage2.md](game-ui-stage2.md). User
documentation: the package page (`packages/me.ui/Documentation~/en/index.md`).

## 1. Starting state

- Documents were drawn with ImGui draw lists straight over the view (screen space, or projected at an entity in world
  space). Clipping was axis-aligned rectangles only (`clip children`, scroll views).
- Render textures (`.rendertexture`, [render-targets.md](render-targets.md)) existed for cameras: a camera draws into
  its own target, then the picture is copied into an RGBA8 sRGB texture that materials and UI images sample.
- Animations were edited as a list of keys with a *Preview* button.

## 2. Decisions and approaches considered

**Masks.** A mask is a shape on an element (`"mask": "ellipse"`, or `{"shape": "polygon", "points": [[x, y], ...]}` in
0..1 of the element): *rounded* (the element's corner radius), *ellipse* and *polygon* (convex or concave, edges must not
cross). The masked subtree is drawn into a draw list of its own, and its triangles are cut against the outline on the CPU
(Sutherland–Hodgman against each convex piece of the outline; concave polygons are split by ear clipping) before they go
into the real list, with UVs and colors interpolated at the cuts.

- Rejected: a stencil buffer. ImGui's draw lists have no stencil state, the editor's and the game's ImGui backends
  (Vulkan, WebGPU) would both need custom callbacks and pipelines, and the UI Builder preview, the chart image tests
  (CPU rasterizer) and render textures would each need it again. Geometric clipping works in every place a draw list
  goes, and antialiased edges stay as ImGui drew them inside the shape (the mask's own edge is hard).
- Rejected: alpha mask textures (an image as a mask). Possible later on top of the render texture path; shapes cover
  the common cases (round portraits, minimaps, radial menus, stars, arrows).
- Hit tests use the exact shape: a click outside the mask goes to what is below.

**UI in render textures.** `UiDocument.targetTexture` names a `.rendertexture`. The document is laid out at the
texture's size, drawn with the same `Painter` into a separate ImDrawList, and the list is handed to the renderer as a
`UiTextureDraw` (`me/render/UiTexture.h`: vertices in ImDrawVert's layout, 32-bit indices, clip rects, texture views,
and CPU images for ImGui's font atlas). The renderer has no ImGui types: the UI package converts.

- `UiTexturePass` draws the triangles into an RGBA8 picture of the texture's size (alpha blended over a clear color, the
  same bytes the screen would get), then the picture is copied into the render texture like a camera's
  (`copyIntoRenderTexture`). A document can therefore show a render texture of a camera or another document without
  reading and writing one image at once.
- The font atlas is an `ImTextureData` the main ImGui renderer owns; the pass uploads its pixels itself (whole image,
  only when ImGui marks it changed or its used rectangle grows), so no backend internals are shared.
- `ClientFrame::renderGameView` draws the queue before every camera, so cameras and the screen see this frame's UI.
- Rejected: rendering the UI with the 3D scene's pipeline (meshes per element). Every UI feature (text, shadows,
  charts, masks, rich text) would need a second implementation.

**Pointer on a texture.** A material can map the texture anywhere, so the UI cannot know where each pixel lands. It uses
a convention instead: the document's entity is a surface like the built-in Plane (1 × 1 m in local X / Z, scaled and
turned by its Transform; u along X, v along Z). A ray from the camera through the pointer that hits the plane's front
gives the document point (`UiSurface`, `surfacePoint`). The mouse and `play_pointer` go through it in
`UiWorld::processInput`; `ui_interact` clicks an element where it shows (`surfaceToView`).

- Rejected: reading back UVs from the GPU (a picking pass). Exact for any mesh, but a frame late, platform specific,
  and the common in-game screen is a flat panel.

**Timeline.** The UI Builder's animation editor became a timeline: one lane per animated property, key diamonds that
drag in time, a playhead to scrub, play / pause / stop on the selected element, double-click to add a key, right-click
to duplicate or delete keys and remove one property from a key. Scrubbing and paused playback use
`UiInstance::seek(node, animation, seconds)` (a paused animation at a time), so the preview is the real animation code.

## 3. Design

- `UiModel.h`: `MaskShape`, `MaskDesc`, `ElementDesc::mask` (JSON: a string or an object with points).
- `UiMask.h/.cpp` (core library, no ImGui): outlines, `maskContains`, polygon triangulation, `MaskClipper`.
- `UiMaskDraw.h/.cpp` (ImGui): `beginMaskList`, `appendMasked`.
- `UiSurface.h`: the plane, `surfacePoint`, `surfaceToView`.
- `me.render.universal`: `UiTexture.h` (the draw), `UiTexturePass` (+ `shaders/uitexture.slang`),
  `SceneRenderer::queueUiTexture` / `drawUiTextures`.
- `UiDocument.targetTexture` (C++ and C#, at the end of the component: older scenes load unchanged).

## 4. Stages

1. Masks: model, outline and clipping, drawing, hit tests, UI Builder editor (presets, points) and overlay.
2. Timeline in the UI Builder (seek, lanes, keys, playhead).
3. Render textures: the renderer's pass, the UI package's conversion, pointer mapping, editor field.

## 5. What changed during implementation

- Triangulation checks that the ears' areas add up to the polygon's: for a self-intersecting polygon it reports a
  failure and the mask keeps only the triangles it found (the editor's tooltip says edges must not cross).
- A paused animation counts as running (`ended` stays false), so the preview's seek does not end it.

## Open questions

Soft edges, image masks, the pointer on any mesh, split screen and drawing less often followed in
[game-ui-stage4.md](game-ui-stage4.md).

- Masks have hard edges (no feathering). Nested masks work (each level cuts what the inner one produced), at a CPU
  cost that grows with the triangles inside them; large masked lists may want a stencil path later.
- UI in a render texture is tested on the GPU in `render_tests --gpu` (not run in CI) and by checks of the pointer
  math; it has not yet been tried by eye in the editor.
- The pointer only reaches documents on a Plane-like surface of the document's own entity. Other meshes (a curved
  screen) need a UV picking pass.
- The font atlas is uploaded whole when it changes; a large atlas that changes often (many font sizes appearing)
  costs a few MB of upload in those frames.
- With split screen the pointer on a texture document is mapped through the screen's camera only (not each part's).
- A render texture document is drawn every frame, like a camera; drawing less often belongs with the render texture
  camera interval (roadmap item 5).
