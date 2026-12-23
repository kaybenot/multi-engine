# Game UI, stage 4 (the me.ui package)

Roadmap item 12: soft-edged and image masks, the pointer on any mesh that shows a UI texture, and drawing UI textures
less often than every frame. Stage 3 is in [game-ui-stage3.md](game-ui-stage3.md). User documentation: the package page
(`packages/me.ui/Documentation~/en/index.md`).

## 1. Starting state

- A mask cut the triangles of an element's subtree against an outline on the CPU: exact, but every edge was hard and a
  picture could not be a mask.
- The pointer reached a document in a render texture only on a Plane-like rectangle of the document's own entity, seen
  through the screen's camera (with split screen: not through each part's).
- Such a document was drawn every frame. Cameras already had `renderInterval` and `renderRequest`
  ([local-players-and-touch.md](local-players-and-touch.md)).

## 2. Decisions and approaches considered

**Soft and image masks are layers.** The masked subtree is drawn into a picture of its own over transparent black, a
second pass writes that picture through the mask (a distance to the shape's outline, or the mask image) into another one,
and the UI shows the result as one quad on the same pixels. Sharp shapes keep the CPU path of stage 3: no extra passes
and no extra memory.

- Rejected: vertex alpha (more triangles along the edge with fading colors). It cannot follow an image, and a soft edge
  over overlapping elements would let the lower ones show through: each element would fade on its own, not the group.
- Rejected: callbacks in ImGui's draw list that bind a mask texture. Both ImGui backends (Vulkan, WebGPU) and the texture
  pass would each need their own pipeline, and overlapping elements would have the same problem.
- The layers of a frame share pages (512 pixels, growing to 2048, larger only for a larger layer), so many small masks
  cost two passes, not two each. A layer that shows another layer (a mask in a mask) goes into a later page.
- The result has straight alpha, because ImGui blends that way; the content page has its colors multiplied with alpha,
  which is what blending over transparent black gives. The mask pass divides once.
- A layer covers only the part of the shape that is inside the clip rectangle, in whole framebuffer pixels: text stays as
  sharp as without a mask.
- The feather goes inwards from the outline, so a soft mask never shows more than the sharp one and hit tests keep using
  the exact shape. An image mask takes clicks in the element's whole rectangle: the CPU does not have the picture.
- Without a renderer (tests) a soft shape falls back to the sharp one. A missing mask image shows the element unmasked,
  as other missing pictures do; while it is still loading, the element is not drawn.

**The pointer on meshes: rays on the CPU.** Once per frame the package looks for models whose material has the document's
texture, takes the triangles that show it (the whole mesh, or the submeshes with that material) and tests the pointer's
ray against them when input is processed. The UV at the nearest hit is the document's point.

- Rejected: a picking pass that writes UVs on the GPU. It would follow every material, but the answer comes a frame or
  more late, needs a readback on every backend, and `ui_interact` needs the opposite direction (from a document's point to
  the screen), which triangles give as well.
- Rejected: physics raycasts. Screens would need mesh colliders with UVs, and the package would depend on physics.
- Skinned meshes use the pose the renderer gets (`skinPoseSource`).
- Every camera on the screen is a view: the part under the pointer decides which one the ray goes through.
- Among several documents in textures only the nearest hit gets the pointer, whatever their drawing order.
- When no model shows the texture, the rectangle of stage 3 is used, so decals and materials made by code still work.

**Drawing less often: the camera's convention.** `UiDocument.renderInterval` (1: every frame, N: every Nth, 0: on request)
and `renderRequest`, with the same meaning as on `Camera`. Layout, bindings, animations and input still run every frame,
only the drawing waits.

- A document that is used (the pointer is on it, it has the keyboard, a gamepad navigates it) draws every frame and for
  half a second longer, so a slow interval never makes a screen feel slow. Documents the mouse passes through do not.
- It is also drawn when the texture has no complete picture of it: first shown or shown again, reloaded, the texture's
  size changed, a picture in it was still loading, or the frame it was queued in was never rendered.
- Edit mode previews draw every frame, so a change shows at once.

## 3. Design

- `me.render.universal`: `UiTexture.h` (`UiMask`, `UiLayerDraw`, `UiLayer`), `SceneRenderer::queueUiLayer` /
  `uiLayerView`, pages in `UiTexturePass`, `shaders/uimask.slang`; `MaterialSystem::materialShows`.
- `me.ui`: `MaskDesc` (`feather`, `image`, `imageMode`, `luminance`, `invert`; `MaskShape::Image`), `maskImageUv`,
  `Painter::softMask` and `collectSurfaces` in `UiRender.cpp`, `UiSurface.h/.cpp` (meshes, views, rays and back).
- `UiDocument.renderInterval` / `renderRequest` (C++ and C#, at the end of the component: older scenes load unchanged),
  `uiDocumentRenderDue`, `UiWorld::Doc::picture`.
- The editor draws the queued layers before its own windows (`EditorViewport.cpp`), so the UI Builder shows soft masks
  also when the Game view is hidden.

## 4. Tests

- `ui_tests`: the file format, hit tests and image modes of masks; the pointer on planes, curved, repeated, partial,
  mirrored and skinned meshes, in split screen and from behind; the interval.
- `render_tests --gpu --ui-only`: soft shapes, image masks (alpha, brightness, inverted, fitted), a mask in a mask and
  700 masks in one UI, on both tiers of the renderer.

## Open questions

- Walls and objects in front of an in-game screen do not block the pointer; game code has to decide.
- The pointer uses the mesh's UVs: materials that change them (tiling, scrolling) are not followed.
- A large mesh that shows a UI texture is tested triangle by triangle (after its bounding box). Fine for monitors; a UI
  on a mesh with hundreds of thousands of triangles would want a tree.
- With `renderInterval` above 1 a camera's render texture shown inside the document updates only when the document draws.
