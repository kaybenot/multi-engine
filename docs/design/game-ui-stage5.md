# Game UI, stage 5 (the me.ui package)

Roadmap item 12: touch on in-game screens (UI documents in render textures), and objects in front of an in-game screen
blocking its pointer. Stage 4 is in [game-ui-stage4.md](game-ui-stage4.md), fingers and their owners in
[local-players-and-touch.md](local-players-and-touch.md), section 6. User documentation: the package page
(`packages/me.ui/Documentation~/en/index.md`).

## 1. Starting state

- The pointer reached a document on every mesh that shows its texture, also through walls: game code had to decide.
- A finger already landed on such a document, because it goes the way of the mouse. In use it fell short:
  - a slider stopped where the finger ran off the screen, a stick froze there. An in-game screen is small in the view, so
    on a phone this happens all the time;
  - a resting finger did not notice that the camera moved the screen under it;
  - one finger at a time was the pointer of all documents, so two people could not use two screens;
  - after a tap the mouse stayed where the finger had been, and the button there stayed highlighted;
  - a document with a high `order` in a texture took the pointer from a HUD button drawn over it.

## 2. Decisions and approaches considered

**What the player sees blocks the pointer: rays against the drawn models.** When a pointer's ray hits a screen, the
package looks for solid models between the near plane and the hit, in the pose the renderer draws them (interpolated,
skinned, deformed cloth): a sphere around each model first, then its triangles.

- Rejected: physics raycasts. Colliders are not what is drawn: the player's own capsule, a trigger or a coarse box around
  a monitor would block a screen that is in plain sight, and props without colliders would not block at all.
- Rejected: reading the depth buffer back. The answer comes frames late, and a finger needs it in the frame it lands.
- Rejected: collecting everything in front of every screen while drawing. It costs every frame; the question comes up only
  while a pointer is on a screen.
- The mesh of a model whose sphere the ray meets is read at once if it is not in memory: a tap has no hover before it that
  could have loaded it in the background. It stays for about ten seconds after its last use.
- Triangles are grouped in runs of 32 with a box each. Neighbours in a mesh's order are mostly neighbours in space, so a
  ray skips most of a large mesh without a tree to build. Posed and deformed meshes have no boxes and are tested whole.
- Transparent materials let the pointer through (a terminal behind glass works), and so do foliage, particles and water. A
  cutout material blocks with its whole triangles.
- Terrain is drawn by a renderer extension, not as models: `ExtensionType::raycast` asks a package for the solid surface
  it draws.
- Things closer to the screen than 5 mm (and 0.1 % of the distance) do not count: decals, bezels and the screen's own body.
- A rectangle that stands in for a texture no model shows (a decal) is not tested: it may lie inside the wall.

**Two switches, not a rule.** `Model.FlagPointerPasses` for what is always in front of the camera (hands, a weapon) and
`UiFlags.ThroughObjects` for a document that must work anyway. Reach stays with the game: it knows how long an arm is.

**A press holds on to its screen.** From press to release it stays with the entity, the camera and the triangle it is on.
Past the mesh's edge the plane of the last triangle goes on, so a slider reaches its end. Nothing that comes in between
takes the press away. It is a click only when it is lifted on the document.

**A pointer per document.** The first finger on a document is that document's pointer; one of these fingers is also the
pointer documents without one of their own see, as before (it closes a dropdown when it lands beside it). A second finger
on the same document does nothing.

**No pointer after a tap.** While the mouse has not moved since the last finger was lifted, there is none.

**Documents over the screen come first**, whatever the order of the document in the texture. The ones with *Mouse passes
through* do not count.

## 3. Design

- `UiSurface.h`: `surfaceHit`, `UiSurfaceHold` with `holdSurface` / `heldPoint`, `partBlocks`, `deformSurface`; the runs of
  `UiSurfaceMesh`.
- `UiOcclusion.cpp`: `surfaceBlocked`. `UiSurfaceMeshes.h`: the triangles, shared with `collectSurfaces`.
- `UiTouch.h`: `UiTouchLanding` (owner and document), `UiTouches::pointerOf`.
- `UiWorld::frontSurface` puts it together for the mouse and for fingers; `UiWorld::pointerBlocked` lets `ui_interact` and
  `build_client_ui` say why a click would not arrive.
- `MaterialSystem::isTwoSided`, `ExtensionType::raycast` in me.render.universal.

## 4. Tests

- `ui_tests`: holds (past the edge, a turned camera, repeated textures, a screen that is gone), blocking meshes (order,
  backs, two-sided, deformed, a mesh of 1600 triangles through its runs), pointers per document.
- By hand on Linux with a software renderer: the mouse in the editor's play mode, and SDL finger events in a built game (a
  tap on a wall in front of a button, two fingers on two screens, a slider dragged past the edge and behind the wall).
  Not tried: a real touch screen, a browser, terrain and characters in front of a screen.

## Open questions

- The pointer uses the mesh's UVs: materials that change them (tiling, scrolling) are not followed.
- Foliage never blocks, and neither do the trees of `me.vegetation` (it registers no `raycast` yet). Trees made of `Model`
  entities do.
