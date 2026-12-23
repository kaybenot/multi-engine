# Editor and renderer fixes (November 2026)

Eight fixes reported after working with the `MultiShowcase` project: project loading, the editor grid,
placeholders, `Model` defaults, the theme, component groups, clouds and shared undo. Each item
is a separate stage and a separate commit ("Editor fixes, stage N: …"), after which `build.bat test` passes,
and the editor, `MultiShowcase` and play mode (server + clients) work.

"Before / after" screenshots: [editor-fixes-2026-11/](editor-fixes-2026-11/). Measurements in a Debug build
(`build.bat`), RTX 3070, the `MultiShowcase` project (start scene `Hub.scene`, 87 entities), unless
stated otherwise.

---

## Stage 1: opening a project without freezing the window

### Starting state (checked in the code and measured)

`EditorApp::openProject` did everything in sequence on the main thread, and with `--project` even before
the window was shown. Measurement of each step (temporary timing logs in `openProject` and in the `main.cpp` loop):

| Step | Warm start | Cold start (a copy of the project without `Library/`) |
|---|---:|---:|
| `Project::load` + `closeProject` | 4 ms | 3 ms |
| `assets_.open` (scan of `Assets/`, `Audio/`, `.meta` files) | 350–400 ms | 330 ms |
| `loadPackages` (package editor libraries) | 55–72 ms | 61 ms |
| `writeEngineProps`, `refreshAiFiles`, `ensureEditorScriptsProject`, `buildOutdatedPackages` | 6 ms | 6 ms |
| `refreshAssets` (`refresh` + package importers) | 400–500 ms | **22,957 ms** |
| `loadManagedModule` (.NET, types, tools, C# extensions) | 170–190 ms | 149 ms |
| `openScene` | 40–65 ms | 66 ms |
| `codeEditor_.openProject`, `checkRecovery`, script check | 15 ms | 12 ms |
| **Total, one blocked frame** | **1.0–1.2 s** | **23.6 s** |

After opening, the next frames: 330–480 ms (the first draw of the whole editor: UI 178 ms, render 144 ms),
200 and 420 ms (loading meshes, textures, materials: about 40 ms in total, the rest is the first
draw), and then a UI spike of 120–220 ms every 3 seconds. The last one is the Project window:
`checkProjectLayout` (checking the project's file layout) computed every 3 s on the main thread.

On a cold start the window was blocked for 23.6 s, so Windows marked it as "Not responding".

### What was done

* **`EditorTask`** (`editor/include/me/editor/EditorTask.h`, `editor/src/EditorTask.cpp`): a general task
  with a list of steps. A `Worker` step runs on a background thread, a `Main` step on the main thread in slices (`More`:
  again in this frame if the budget allows; `Wait`: in the next frame). `pump(budget)` once per
  frame, weighted progress, the current step, notes, an error (`fail` or an exception), cancellation at a step boundary
  (steps marked as non-interruptible finish before cancelling), step times and the longest slice.
* **Opening a project as a task** (`editor/src/ProjectOpen.cpp`):

  | Step | Where | Notes |
  |---|---|---|
  | Closing the previous project | main | `closeProject`, `Project` loaded earlier (a quick read of `.meproject`, an error at once) |
  | Scanning assets | background | `AssetDatabase::open`; the main thread does not touch the database meanwhile |
  | Loading packages | main, slices | one editor library per slice (`beginLoadPackages` / `loadEditorPackage` / `endLoadPackages`) |
  | Importing assets | background | `refresh` + `importAssetsWork` of the packages that allow it |
  | Updating imported assets | main, slices | `assetsImported` (or a package's whole `importAssets` without a split), one package per slice |
  | Loading C# | background | `ManagedModule::load` (starting .NET, the game assembly) and reading the start scene's JSON |
  | Registering C# types | main, 3 slices | types, `[EditorTool]` tools, editor extensions |
  | Opening the scene | main, 2 slices | `EditScene::loadData` from the JSON read in the background; then the language server and the script check |
  | Preparing the scene view | main, waits frames | the editor already draws under the loading screen until the renderer has loaded meshes and textures (`loadingAssets() == 0`, at least 3 frames, a 20 s limit) |

* **Loading screen**: a full-window modal (colours and font from the theme, a bar in the accent colour): the project
  name, a progress bar, the step name, the last 6 log lines, a Cancel button (greyed out in non-interruptible
  steps), and on an error a message and "Back to Hub". Window title: "Opening …". Until loading
  finishes, menus, shortcuts, windows, file drops, the refresh after focus returns and
  system dialogs are disabled; MCP tool calls wait in a queue. The same when opening from the Hub, with
  `--project` (the task starts in `init`, the window shows at once), from the menu, a new project and a clone.
  `project_open` / `project_create` (MCP) reply after the task finishes.
* **Background importers**: `EditorPackage::importsOnWorker()`, `importAssetsWork()`, `assetsImported()`.
  Split in the engine packages: `me.modelimport.assimp`, `me.modeler` (`compileFiles` without the renderer),
  `me.shadergraph` (textures, graphs), `me.vfx`. A change of the class layout: `kPackageAbiVersion` = 6.
* **Renderer: meshes and textures in the background** (`SceneRenderer::setAsyncLoading`, enabled in the editor): one
  thread reads `.mesh` / `.tex` files, the main thread uploads the results at the start of `render()` (a 4 ms budget per
  call). A mesh on its way: `meshFor` returns `kMeshLoading`, the item is not drawn (no fallback,
  because it is not an error). A texture on its way: the property's default value; after loading, materials refresh
  their texture sets. After new meshes the shadow cache is cleared. Invalidating an asset during
  a read discards the result (a ticket per asset), `invalidateAllAssets` (closing the project) waits
  for the current read.
* **Project window**: `checkProjectLayout` every 3 s on a background thread (`std::async`), the result picked up in
  the frame.

### Measurements after the change

Warm start (`Project opened in …` from the log):

| Step | Where | Time | Longest slice |
|---|---|---:|---:|
| Closing the previous project | main | 1 ms | 1.2 ms |
| Scanning assets | background | 488 ms | — |
| Loading packages | main | 121 ms | 42 ms |
| Importing assets | background | 613 ms | — |
| Updating imported assets | main | 3 ms | 3 ms |
| Loading C# | background | 163 ms | — |
| Registering C# types | main | 85 ms | 79 ms (`rebuildTypes`) |
| Opening the scene | main | 51 ms | 29 ms |
| Preparing the scene view | main | 458 ms | — |
| **Total** | | **2.0 s, the window draws the whole time** | **79 ms** |

Cold start: 32.9–34.7 s (import 31–33 s in the background), the longest slice on the main thread 60–69 ms.
Loading screen frames during the import: usually under 50 ms, a few of 80–160 ms (presenting the
frame while the importers occupy all cores); the window never stopped responding. The import in
the background takes longer than before in one frame (23 s), because the main thread draws meanwhile, and the Debug
build of the importers competes with it for the CPU.

The first frame of the whole editor (under the loading screen): 188 ms (UI 46 ms, render 141 ms: the first
creation of targets and pipelines of all passes). The UI spikes every 3 s are gone (the Project window 12–30 ms).

Measured only in Debug; in Release all main-thread times are several times shorter.

### Where `EditorTask` is worth using (not converted in this stage)

* ~~Refreshing assets after focus returns~~: done without an `EditorTask`, see "Open issues", 1.
* Opening a large scene and streaming map cells (`openScene`, `openCells`), adding a scene to
  cells (`addSceneToCells`), building HLOD (`buildHlods`).
* Importing files dragged from Explorer (`importAssetFiles` → `refreshAssets`).
* Terrain and navmesh bakes in the packages (today separate threads with their own status bar).

### Test

`editor_tools_tests`, "editor tasks, opening a project without a window": main steps in slices,
a background step on another thread, `Wait` yields the frame, progress and times, an error and an exception stop the task,
cancellation waits for the end of a non-interruptible step; then a new project from a template opened without a window
with the same steps that do not draw (the project file, the asset scan in the background, refresh and reading the scene in
the background, `EditScene::loadData` on the "main thread"). The full path in the editor checked through MCP on
MultiShowcase (warm and cold start) and a screenshot of the loading screen.

---

## Stage 2: the editor grid without z-fighting

### Starting state

The grid (`SceneRenderer`, the "Grid" pass after opaque objects; `gridVS` / `gridPS` in
`packages/me.render.universal/shaders/scene.slang`) is a quad in the y = 0 plane drawn with the depth test
`LessOrEqual`, without writing. Checked in the code:

* depth convention: regular Z (cleared to 1, `LessOrEqual` comparison), a `D32Float` buffer,
  the editor camera `zNear` 0.1 m, `zFar` 4000 m: precision far from the camera is poor (a buffer step at
  1 km is about 0.6 m in linear distance);
* the grid got a matrix **without** the TAA jitter (`view.viewProj()`), and meshes with the jitter: with TAA the
  same points of the plane landed at different places in the pixel, so the depth of the grid and of a mesh at y = 0
  differed every frame by the slope times the jitter offset; this was the main source of flicker with TAA;
* without TAA a surface at y = 0 had the same depth as the grid up to rounding
  (different triangles: the grid quad with a 2 × 400 m side, small mesh triangles), so sometimes one won, sometimes the
  other;
* dense lines far away and when looking along the plane produced moiré (fading was only by
  distance).

### Solution and rationale

The chosen direction: **the grid compares itself with the scene's depth with a tolerance in linear
space**, but without reading the depth buffer in the shader. A grid fragment computes its distance from
the camera `d`, moves the point along the camera ray by the tolerance
`t = 2·10⁻⁴·d + 0.75·fwidth(d)` (a relative error growing with distance + the depth slope in that
pixel, i.e. the viewing angle), writes the depth of the moved point through `SV_Depth`, and never less
than 16 steps of the `D32Float` buffer above its own depth (far from the camera this term decides).
The hardware depth test does the rest: a surface in the grid's plane or just under it (within
`t`) always wins, objects above the plane hide the grid as before, and objects
passing through y = 0 cut it where they pass (moved by `t`, invisible up close).

Why not read the scene depth in the shader: it would need a copy of the depth buffer (with MSAA: a resolve),
an extra resource set for the grid pass and a separate path on WebGPU (a depth buffer cannot
be a target and a texture at the same time). `SV_Depth` is already used by `msaa.slang`, works on
Vulkan Full, Compat and WGSL, with MSAA (one fragment depth for all its samples, the test on
samples) and does not depend on the Z convention (the depth is computed with the same matrix as rasterization). A regular
depth bias (`depthBiasConstant` / slope) works in buffer units, whose linear value changes
with the square of the distance, so it either does not help far away or covers the grid up close.

TAA: the grid now gets the same jittered matrix as meshes (`frameViewProj_`), so it rasterizes
the plane exactly like a mesh lying in it; the lines are smoothed by TAA like the rest of the scene.
Drawing the grid after TAA was not needed.

Moiré: the 1 m and 10 m grid lines fade smoothly when a cell is smaller than about 2–7 pixels (`fwidth`
of the grid coordinates in both axes, so also when looking almost parallel to the plane).

### Checked

A test scene in a copy of the project (not in MultiShowcase): a built-in 24 × 24 m Plane at y = 0, a cube
standing on 0, a cube passing through 0, a 48 × 48 m terrain at height 0. Views up close, far away
(170 m) and at a sharp angle (the camera 0.35 m above the plane), with TAA and with 4× MSAA, Vulkan Full and Compat:
screenshots `2-before-*` / `2-after-*`. Before the change the grid axes showed through the terrain and the Plane, after the change
they are under them; up close the grid does not show on the Plane or under the cubes. WebGPU: the grid shader
compiles to WGSL (only the editor, which runs on Vulkan, draws the grid).

Along the way: `view_screenshot` (MCP) brings the Scene / Game tab to the front when it is hidden behind another
tab (it used to return an error).

---

## Stage 3: an empty entity is not a cube

### Starting state

`EditorApp::renderScene` (`EditorViewport.cpp`) gave every entity with a `Transform` and no `Model` a grey
cube (mesh 0), except for a few hand-written exceptions (lights, cameras, a lone collider, terrain,
a terrain volume). This affected, among others, empty entities, `AudioEmitter`, `VisualEffect`, `Volume` and entities with
only game components. The game (`collectDrawItems`) drew only entities with a `Model`. The Scene view had no
box selection (only a click), and **F** framed only entities with a mesh.

### What was done

* A general rule instead of a list of exceptions: the renderer gets only entities with a `Model` (and `ServerOnly`
  markers). A new package with a component without a `Model` will not suddenly get a cube.
* Icons in the editor overlay (`drawEntityIcons`) for entities that nothing renders: not a `Model`, not
  a light or camera (they have their own icons), not `ServerOnly` (a block), not terrain (the package draws it and it is
  clickable through `raycastScene`). Icon: a speaker (`AudioEmitter`), a script (C# game data), a generic one.
  A selected one has the accent colour. It respects hiding in the Hierarchy, and is switched off in **Gizmos → Show entity
  icons** and in Preferences (`showEntityIcons`, saved in the editor settings).
* Picking: the `sceneIcons_` list (formerly `lightIcons_`) covers lights, cameras and the new icons; a click
  picks an icon before the mesh under it.
* **Box selection** in the Scene view (dragging from an empty spot, Ctrl / Shift adds):
  models and markers by the centre of their on-screen bounds, the rest by icon; locked ones are skipped. It works
  in play mode too (it picks the last one).
* **F** for an entity without a mesh frames its position.
* MCP tools: `editor_focus_window` (opens a window and brings its tab forward) and `view_pick` (what is at
  a point or in a rectangle of the Scene view, with selection, like a mouse click and drag).

### Decisions

* **`ServerOnly` markers stay blocks.** Spawners and spawn points have a size and rotation (the block
  shows the direction and scale of the area) and a label with the name; an icon would lose that information. They are
  still toggled separately (**Show server-only markers**).
* A collider without a `Model` gets an icon (until now it was not clickable in the view, only its wireframe was
  drawn).

Screenshots: `3-before-empty-entity.png` (an empty entity and an `AudioEmitter` as cubes), `3-after-empty-entity.png`
(icons; the selected empty entity under the gizmo, the spawner unchanged). Click and box checked
with the new MCP tool `view_pick` (the same logic as the mouse, view coordinates 0..1): a box over the whole
view returns Floor, Cube, Spawner, Empty and Sound, a click on the speaker icon returns Sound. The mouse drag itself
was not clicked by hand (it would require taking over the window).

---

## Stage 4: `Model`: explicit defaults and an error fallback

### Starting state (checked in the code)

* `Model::mesh = 0` → `SceneRenderer::meshFor(0)` gave handle 0, i.e. the cube uploaded at renderer
  start; a mesh whose file was missing also gave 0 (the cube). `Model::material = 0` → the default
  lit material; a broken material → the default too (with a warning). "Not set" could not be told apart
  from "missing".
* **0 in `material` had a second meaning**: `appendModelItems` then drew each part of an
  imported model with the material the importer made for it (only when `material != 0` did the whole
  model get one material). The same in `Foliage` ("0 = the model's materials") and in thumbnails.
* `BuiltinMesh` had Sphere / Plane / Cylinder / Capsule, without Cube; the menu **Entity → 3D Object → Cube**
  added a `Model` with 0.
* C# game code creates models as `new Model { Mesh = x }` (e.g. MultiShowcase `LabClientSystem`),
  leaving the material at 0, i.e. the imported materials.

### What was done

* `BuiltinMesh::Cube` (0x4D45'0000'0000'0005) and `BuiltinMaterial::DefaultLit` (0x4D45'0001'0000'0001),
  `isBuiltinAsset()` in the core, `builtinMaterialName()`. In C#, `BuiltinAssets` (Cube, Sphere, Plane,
  Cylinder, Capsule, DefaultLit).
* Defaults: `Model{}` (so `ComponentDesc::defaults`: Add Component, MCP, C# without values) and
  the C# constructor `Model()` = Cube + Default Lit; `Foliage` material = Default Lit.
* Renderer: `meshFor(0)` = `kMeshNone` (nothing is drawn); a mesh that cannot be loaded = **the error
  mesh** (a cube drawn with the error material), a warning once per asset; `materialFor(DefaultLit)` =
  the default material; `materialFor(0)` and a broken / missing material / one with a shader that does not compile
  = **the error material**. `updateMaterial` never changes the shared error material.
* `error.slang`: a purple-and-black checkerboard in world space (0.5 m squares), unlit
  (`ME_UNLIT`: colour 1 to 1 regardless of exposure), written like a shader graph, so it has all
  material variants: prepass, shadows (it casts them, like any opaque surface), MSAA, motion
  vectors; it compiles to SPIR-V Full, Compat and WGSL.
* A VFX effect that failed to compile: a 0.5 m error mesh at the effect's position (previously nothing).
* A console warning once per entity and cause, with the entity's name (`reportModelProblems`, called in the editor's
  Scene view and in the game's `collectDrawItems`), e.g. "Lamp Post: its material … is drawn with the error
  material: not a material or shader graph".
* The `Model` inspector: warnings "no mesh", "no material", "error mesh: …", "error material:
  …"; the picker shows the built-in meshes and Default Lit as read-only assets ("(built-in)").
  A model without a mesh has an icon in the Scene view (like entities without a model, stage 3).
* Migration: scene version 4 (`scene::kVersion`), an upgrader in the me.rendering package: in `Model` and `Foliage`
  a saved or missing 0 in `mesh` → Cube, in `material` → Default Lit. Scenes,
  prefabs, streaming map cells and recovery files go through it (everything read by `scene::readJson`),
  also in a game build. A newly cleared field in a version 4 file stays 0.
* Thumbnails, "Fit to model" (physics), the model inspector and the navmesh understand the new meanings (the navmesh
  does not look for a collision file for built-in meshes).

### Checked

The `engine_tests` test "Model defaults and the version 4 upgrade": the defaults of the struct and the registry,
a v3 scene with zeros and with a missing material → Cube / Default Lit (also `Foliage`), a v4 scene with
cleared fields stays 0. Screenshots: `4-after-error-material.png` (from the right: a new Model, without
a material, a broken material, a mesh without a file; a model without a mesh is an icon), `4-after-inspector.png`
(Cube (built-in), no material, a warning). MultiShowcase before / after with the same camera
(`4-before-showcase-hub.png`, `4-after-showcase-hub.png`): identical (apart from the animated clouds), no
warnings in the console, play mode without errors.

A bug from stage 1 found along the way: the start scene's JSON was read in the background by `readJson`, i.e.
with migration **before** the package types were registered (upgraders register together with types), so
the file got version 4 without the migration running. Now only parsing happens in the background, and `upgradeScene`
runs on the main thread after the types are registered.

---

## Stage 5: the default theme: square, from the user's settings, respected everywhere

### Starting state

Themes in `EditorUi.cpp` (`builtinThemes()`, default "Multi Dark"), `applyTheme` forced
`ScrollbarRounding = max(frame, 2) × 2` (the scrollbar always rounded), `ui::badge` drew
pills (`box.y × 0.5`), and about 40 places in the editor and packages had rounding written as a number
(graph nodes 6–8 × zoom, cards and thumbnails 6, chips, panels over views, icons in the Scene view).
User settings: `settings.json` → the user's own custom theme (a file in `Themes/`, read
read-only).

### What was done

* **The "Multi" theme** (first in the list, the default for new installations: `EditorSettings::theme`):
  colours, accent, font size 16, spacing, borders and the name column exactly from the user's theme, all
  roundings 0 (also those that were 1 in the user's file: windows, tabs, popups). The user's
  setting (`theme` in their `settings.json`) was not changed: their editor still uses their
  own theme; "Multi" is chosen in Settings → Appearance.
* **One source of truth**: `ui::rounding(ui::Shape)` (`Frame`, `Window`, `Popup`, `Tab`, `Grab`,
  `Scrollbar`, `Pill`, `Node`, `Card`), with DPI and the theme scale; `Pill` with the chip height (at most
  half). New theme fields: `scrollbarRounding` (< 0 = as before, for old files), `pillRounding`,
  `nodeRounding`, `cardRounding`; saved and read in theme files (old files: the defaults, i.e. the
  look as before). The forced `ScrollbarRounding` was removed.
* All rounding literals replaced (editor: picker, the Project window, the code editor, the Scene view,
  the node canvas, chips; packages: VFX Graph, Animator, Audio Designer, Modeler, Profiler, Shader Graph,
  Terrain, Terrain Graph, UI Builder). C# windows draw with editor widgets (without their own roundings).
* The theme editor: "Corner rounding" sets all of them (0 = square everywhere), "Corners": each
  kind with its own slider.
* **A safeguard**: the `editor_tools_tests` test "rounding comes from the theme" scans `editor/` and
  `packages/*/editor`: the rounding argument of `AddRect`, `AddRectFilled`, `PathRect`, `AddImageRounded`,
  `drawAssetPicture` and the value of `PushStyleVar(ImGuiStyleVar_*Rounding)` must not contain a number other
  than 0 (nor one added to a theme rounding, e.g. `FrameRounding + 2`), unless a
  `rounding-ok` comment gives a reason. On its first run the test found two missed places.
  The rule is described in the manual (Editor → Themes).
* Along the way: the editor flag `--user-dir <folder>` (settings, themes, layout and the MCP address in a
  folder other than `%APPDATA%`), so that tests and screenshots do not touch the user's settings.

Screenshots: `5-after-multi-editor.png` / `5-after-multi-hub.png` (Multi: the "Server + clients" and
"Gameplay" chips, Shader Graph nodes, square cards) and `5-rounded-multi-dark-*.png` (a rounded theme:
pills, rounded nodes).

Where shapes with a rounding independent of the theme remain: icon drawings (`ui::drawIcon`: folder,
camera etc. are glyphs, not interface elements) and game UI in the me.ui package (`UiRender.cpp`: roundings
from `.meui` documents, not from the editor).

---

## Stage 6: component groups in "Add Component"

### Starting state

The "Add Component" popup (`EditorPanels.cpp`) had two flat lists ("Game (C#)", "Engine"), the
**Component** menu grouped by C# namespace. `ComponentDesc` had no category, `ComponentAttribute`
in C# only `Name`.

### What was done

* `ComponentDesc::category` (a path "Rendering/Lights"), `ComponentRegistry::setCategory` (also after
  `finalize`: it is only editor metadata). The schema hash does not include it (a test).
* Categories of the engine components assigned in each package's registration: Core (Transform, Name,
  Attachment), Network (ServerOnly, ClientOnly, Static, Relevance, AlwaysRelevant), Rendering (Model,
  Foliage, Camera), Rendering/Lights, Rendering/Environment (Volume, LocalFogVolume), Physics, Animation,
  Audio, Navigation, Terrain, Water, UI, Effects (VisualEffect).
* C#: `[Component(Category = "Combat/Weapons")]`: a named property in the existing attribute (not a separate
  attribute: the category describes the component just like `Name`, and one place is easier to find in
  completions). Registration (`Registration.cs`) passes it through a new native interface function
  `componentSetCategory` (API version 19). It works for game components and project packages; the language server
  and the API documentation take the description from the property's `///` comment.
* `ComponentTree` (editor): a "Game (C#)" tree with the game's groups, then the engine groups, "Other" at the end.
  The "Add Component" popup: a tree with the number of components in a group, expansion remembered in the editor
  settings (`modules.addComponent`), arrows / Enter / Esc (ImGui keyboard navigation), a flattening
  search (name, full type name, group path, also in the translated UI language), Enter adds the first result;
  a tooltip with fields and replication as before, entity components hidden as before. The **Component** menu:
  the same groups as submenus. The MCP tool `components_list` gives the category. The Hierarchy filters
  by text (it has no list of component types), prefabs use the same inspector.

### Checked

The `editor_tools_tests` test "component groups (Add Component)": game and engine branches, "Other",
search by group path, the filter, an unchanged schema hash after a category change. End to end in
a copy of MultiShowcase: `[Component(Category = "Showcase/Characters")]` on `Hero`, building scripts through
MCP, `components_list` → `MultiShowcase.Hero -> Showcase/Characters`, `MultiShowcase.Health -> Other`,
`MultiEngine.PointLight -> Rendering/Lights`.

---

## Stage 7: volumetric clouds

### Reproduction

An empty scene (a copy of the project), a sun, a plane, a `Volume` with a profile enabling the physical sky and
clouds with **default** parameters: `7-before-ground.png` (from the ground: vertical "organ pipes" with flat
walls), `7-before-side.png` (from the side at cloud height), `7-before-above.png` (from above: streaks
converging at the nadir, i.e. constant along world vertical). MultiShowcase (`7-before-showcase-hub.png`):
the same, plus almost complete cloud cover above the horizon.

### Cause (hypotheses checked)

* **A wrong axis / texture size: no.** The noise is generated isotropically (`cloudnoise.slang`, the same period in
  three axes, a 64³ / 32³ 3D texture with a depth of 64 / 32: `VulkanDevice` creates
  `VK_IMAGE_TYPE_3D` with the full depth). Experiment: the density replaced with an artificial 3D lattice (bands every
  300 m vertically, a 1.6 km checkerboard) renders correctly, with clear horizontal bands: ray
  marching and image composition do not smear vertically.
* **The actual cause: the shape came from a 2D mask, not from 3D noise.** Perlin-Worley noise after
  remapping through Worley fBm lies almost entirely in the 0.72–1 range, so where the weather map
  gave full coverage, the density was almost constant along every axis. The shape was decided by: the weather map with
  a sharp threshold (`/0.08`: vertical walls), an almost rectangular height gradient (a fast entry, flat
  up to 60% of the height) multiplying the density instead of shifting the threshold, and an 8 km noise tile for a 3 km layer.
  The result: a 2D outline extruded upwards.
* The march step and the layer range: no bug (the 3D lattice matches); the step is longer for almost horizontal
  rays, but that was not what made the columns.

### What changed

* The height profile (`cloudHeightGradient`): a smooth, fast entry (a flat base) and a quarter circle towards
  the top; the cloud type shifted towards low ones (`top = lerp(0.25, 1, type²)`): most clouds are low and
  wide, few reach the top of the layer, stratus (type 0) stays low and flat.
* Coverage decreases with height and **shifts the noise threshold** instead of multiplying the density: near the top
  only the strongest billows pass, so the cloud narrows and ends in a dome; the noise before thresholding is stretched from
  0.72–1 to 0–1.
* The weather map: a soft threshold (a 0.22 band instead of 0.08), cells of ~7 and ~20 km.
* Shape noise: a 4.5 km tile (was 8 km): billows of ~1 km, comparable to the layer thickness; erosion
  0.9 km. Tops leaning with the wind by 200 m.
* The light march with a per-pixel and per-step offset (jitter): with 4–6 steps, fixed positions drew streaks
  towards the sun. Skipped for very sparse samples (billow edges are almost fully
  lit anyway); an early exit before the 3D noise when the coverage at a given height would let nothing through.
* Defaults: base 1000 m (was 1500), thickness 1800 m (was 3000). Volumes with saved
  values keep theirs; MultiShowcase overrides only `coverage`, so it gets the new look.
* Cloud shadows use the same density function: consistent with the new shape. It works at every
  quality level (Compat: clouds at level 1) and compiles to SPIR-V Full / Compat and WGSL.
* Parameter descriptions in the inspector (ranges) and a new "Volumetric clouds" section in the me.rendering
  package documentation.

### Performance

The same scene and camera (from the ground), `profiler_record` 4 s, the "GPU ms" counter of the whole scene view frame,
clouds on minus off:

| | With clouds | Without clouds | Cloud cost |
|---|---:|---:|---:|
| Before | 1.66 ms | 0.62 ms | 1.04 ms |
| After (the first version of the shape) | 1.93 ms | 0.61 ms | 1.32 ms |
| After (skipping the light march in sparse samples and an early exit) | 1.27 ms | 0.60 ms | **0.67 ms** |

Screenshots after: `7-after-ground.png`, `7-after-side.png`, `7-after-above.png`, `7-after-showcase-hub.png`.
From above (9 km over the layer) thin streaks along the rays remain near the horizon (too few steps for
almost horizontal rays): see "Open issues".

---

## Stage 8: a shared undo / redo system (Ctrl+Z)

### Starting state (checked in the code)

Seven separate mechanisms: `EditScene` (the scene + "participants" `addUndoParticipant`, e.g. terrain and
the modeler), `JsonUndo` (Shader Graph, Terrain Graph, `AssetDocument` = Animator and Audio Designer),
their own state vectors in VFX Graph and UI Builder, the code editor's document undo. Ctrl+Z / Ctrl+Y were
checked in six places (`Menus.cpp`, `AssetDocument.cpp`, `NodeCanvas.cpp`, `UiBuilder.cpp`,
`VfxGraphCanvas.cpp`, `CodeEditorDraw.cpp`), and `Menus.cpp` handed shortcuts to modules through
`wantsShortcuts()`. Without undo: Project Settings (with Input Actions and Maps), Preferences (with the theme and AI
Assistants), Play settings, Build Settings, Prefs, Audio Mixer, the file Inspector (materials, import
settings), file operations in the Project window, C# windows. Edit → Undo worked only for the scene.

### What was done

* **`me/editor/Undo.h`**: `UndoStack` (a history with step names), `SnapshotUndo` (a JSON "capture /
  restore" stack: a window provides only these two functions), `UndoService` (one per editor,
  `EditorContext::undo()` / `undoService()`): a window binds a stack while drawing (`bind`), says that it does not
  edit data (`bindNone`), uses an editor stack (`bindShared("scene" | "projectSettings" |
  "preferences")`), non-data fields are in `UndoService::Ignore`. The History window has `passFocus()`.
* **Automatic reporting of edits** from every widget (ImGui, `ui::`, C# `Gui`): Dear ImGui's "test engine" hooks
  (`IMGUI_ENABLE_TEST_ENGINE`, `cmake/imgui/ImGuiHooks.cpp` in `imgui.dll`) give the status of
  every widget; changes of value fields count (check box, drag, slider, input, colour, a combo choice).
  Numeric fields confirmed with Enter are marked by ImGui as changed only after the active id is released;
  those are caught at the end of the frame (`ActiveIdHasBeenEditedThisFrame` + the item active in this or the previous
  frame). Picking in lists (Selectable) and menu commands are not edits. A step ends when nothing
  is being dragged or typed (as before in the scene); the step name is the label of the field or the property
  row ("Change “Position”"), and code can give its own (`changed("Add Wave")`,
  `markChanged("Delete Entity")`).
* **One place for shortcuts**: `UndoService::handleShortcuts()` in `EditorApp::handleShortcuts()`; Ctrl+Z,
  Ctrl+Y and Ctrl+Shift+Z go to the stack of the focused window (with a menu open: the last focused window),
  without a stack to the scene. An active ImGui text field keeps its own text undo. Local checks of
  these keys removed from all six places; `wantsShortcuts()` stays for Ctrl+S / F2,
  `JsonUndo` and `CanvasHost::requestUndo/Redo` stay for older packages (marked as
  deprecated).
* **Stacks**: the scene (an adapter over `EditScene`, step names for creating / deleting / duplicating entities,
  Hierarchy folders, the Move/Rotate/Scale gizmo, MCP tools), project files (rename, move, create,
  duplicate, delete, writes through `file_write` / `file_edit`), Project Settings (+ Input Actions, Maps,
  Navigation), Preferences (+ the theme, AI Assistants), Play settings, Build Settings, Prefs, Audio Mixer,
  the file Inspector (the file + `.meta`), each document (Shader Graph, Terrain Graph, VFX Graph, UI Builder,
  Animator, Audio Designer, through `SnapshotUndo`), the code editor (an adapter over the document undo), C# windows.
  Terrain and the modeler keep their efficient steps in the scene history.
* **The Edit menu**: "Undo <step>" / "Redo <step>" of the current stack, greyed out without steps, and **History**
  (also Window → General): the steps of the focused window's stack, a click jumps.
* **Files**: deleting moves the file with its `.meta` to the project trash `Library/Trash` (Ctrl+Z restores it with the
  same id); when the project closes the trash goes to the system trash. Package "Create" items are
  steps (the new files of the folder after the click).
* **MCP**: scene steps named after the tool ("Tool scene_update_entity", also package changes through
  `markSceneChanged` during a tool), `file_write` / `file_edit` / `file_move` / `file_delete` are
  steps of the Project window, `scene_undo` has `history: "files"` and returns step names.
* **C#**: `EditorWindow.UndoMode` (`Auto`, `Own`, `Scene`, `None`), `CaptureUndoState` /
  `RestoreUndoState`, `Undo.Ignore()`, `Undo.MarkChanged(name)`; `EditorGuiApi` version 2, package ABI 7.
  The C# window template declares `UndoMode`.
* **Safeguards**: in Debug a console warning (once per window) when a widget changed a value in a window
  without a stack and without `bindNone`. The test `editor.exe --self-test undo` (in `build.bat test`, skipped by
  `ME_TEST_SKIP_EDITOR=1`): creates a project from a template in `%TEMP%` (with two C# windows), opens every
  window from the Window menu (editor, packages, C#) and the package documents, changes a value in each like a
  user (activating a widget from the keyboard, typing a number, Enter), presses Ctrl+Z and Ctrl+Y through
  the ImGui input queue and compares the state; then rename and delete in the Project window. A JSON report, exit
  code 0 / 1. Plus a unit test of the stacks in `editor_tools_tests`.
* Documentation: manual 08: "Undo and redo" for users, "Undo" in extending with C# (with
  an example of a window with its own state) and in C++ packages (with a window example); manual 06 (MCP).

### Bugs found by the test (fixed)

* **C# window fields changed their ImGui id every frame**: the `##csgrid<N>` table counter was not reset, so
  dragging or typing in a C# window field could break off. The counter goes back to 0 at the start of the window,
  the toolbar and the inspector.
* **The code editor lost text focus after opening a file** (a delayed window focus took the
  keyboard away from the text field: you had to click into the text).
* Undo of project settings did not remove a section created during the edit (`ProjectSettings::fromJson`
  merges): restoring is now exact.
* View options treated as data: the VFX preview (Night, Ground, Move, speed, bloom), the modeler grid and
  snapping, Navigation overlay options, the Audio Designer search: now `Ignore`.

### Test result

36 targets: 13 "ok" (a step undone and redone: Inspector, Input Actions, Play settings, Maps, Build
Settings, Project Settings, AI Assistants, Preferences, Audio Mixer, Navigation, a C# window with its own
state, Shader Graph, the code editor), 14 explicitly without undo (Game, Console, Network, Instances, Events,
Package Manager, History, Project Layout, Database, Profiler, Frame Debugger, UI Builder without a file, Git,
a C# window with `None`), 9 without a field to edit in the test state (Scene view: gizmo editing, Hierarchy and Project:
only search, Animator and Audio Designer without a document, Modeler without an edited mesh, Prefs without
files, VFX: node fields in the canvas, not widgets). File operations: 7/7. Editing windows without
undo: 0.

---

## Decisions

### Stage 1

1. **MCP tool calls during loading wait** instead of getting an error: `tools_.pump()`
   does not run while the project is opening. Package tools do not check whether the project is
   half open, so waiting is the only safe answer, and the MCP client waits for the
   reply up to the tool's timeout anyway.
2. **Material pipelines stay synchronous**. A measurement of the first frame with MultiShowcase: 31
   pipelines in 4.5 ms (the driver has them cached), reading a compiled shader 2 ms;
   meshes (13–16 ms for 36) and textures (17 ms for 5) are most of the cost. Creating pipelines in the background
   would need a thread-safe RHI on WebGPU (Dawn) too, so it stays on the main thread.
3. **Background importers only when the package declares it.** The engine packages' earlier `importAssets`
   touched the renderer and previews (`invalidateAsset`, `materialPreview_`), so running them in
   the background without a split would be a race. An external package without a split works as before, one per frame.
4. **.NET starts on a background thread.** `ManagedModule::load` calls nothing from the editor except the log;
   registering C# types, tools and windows stays on the main thread.
5. **The windowless test does not create `EditorApp`**: the editor needs a graphics device and an SDL window. The test
   checks `EditorTask` and the steps that do not draw, on a new project; the full path is checked
   in the editor (MCP).
6. Along with the measurements: window screenshots for the documentation are taken with `PrintWindow` (only the image of the editor
   window, without changing focus), not a desktop screenshot.

### Stage 4

1. **Default Lit keeps the former meaning of 0 for imported models** (parts get the imported materials,
   the rest the default lit material), instead of drawing the whole model with one material. The prompt talks
   about migrating 0 → Default Lit; if Default Lit meant one material for the whole mesh, every
   imported model with textures (e.g. MultiShowcase's characters and buildings) would lose its
   textures after the migration, and C# code `new Model { Mesh = x }` would change its look. This way the migration and the C# constructor are
   backward compatible, and forcing one material on a whole model is done as before: with your own `.mat`.
2. **The error mesh = a cube with the error material** (a separate handle, so the renderer and tools can tell
   it apart from the built-in Cube). A separate shape would not give more information than the checkerboard.
3. **The error material casts shadows**: it is ordinary opaque geometry; no shadow would suggest that the
   object is an effect or is transparent.
4. **Other components with a material / shader field** (reviewed): `Foliage`: the same rules as `Model`;
   renderer features (`RendererFeatures.cpp`): 0 means "a feature without a material / disabled" and that
   stays, a broken material now gives the error material (override) or a warning (full screen, as
   before); VFX: the error mesh at the effect's position; terrain (`TerrainMaterial`, its own layer shader), water
   (its own shader), UI (textures) have no `.mat` / shader graph material fields, so they are not affected.
   A Shader Graph with a compile error → the error material (through `shaderFor`).

### Stage 8

1. **Windows without undo by choice**: Events (recording, filters, traps: a debugging tool), Instances
   (commands for a running server: kick, ban, closing an instance: these cannot be undone),
   Network and Profiler (measurements), Console, Game, Package Manager (installing / removing packages: actions
   with confirmation), Version control (git history is its own), Database (a live database: sent
   queries cannot be undone), Hub. Written as `bindNone()` with a reason in the code.
2. **Deleting through the project trash** (`Library/Trash`), not straight to the system trash: restoring
   from the system trash needs a system-dependent shell API, and the project trash works the same everywhere;
   when the project closes, its contents go to the system trash anyway.
3. **The "Packages" section of project settings is not in the history**: enabling / disabling a package is an action
   (loading libraries), as in the Package Manager.
4. **The file Inspector history**: a snapshot of the file and its `.meta` (up to 1 MB, text only; for images and models,
   their `.meta` with import settings), separately for each file (up to 32 at once), restoring = writing and
   reimporting.
5. **Prefs**: a change of the file from outside (a save by a playing world) starts the history anew, so that undo does not
   revert changes the user did not make.
6. **View and tool options are not data** (preview, snapping, filters, thumbnail size, options
   in menus and context menus): they are not steps. Picking in lists (Selectable) is not either.
7. **The test changes values through the ImGui keyboard** (activating a widget and typing), not by simulating
   the mouse: the cursor position from the SDL backend would overwrite the injected one when the editor window has focus.
8. **Step names in English in the code, translated when created** (`tr`), so changing the language does not
   change the names of steps already in the history.

---

## Open issues

1. ~~**Refreshing assets after focus returns blocks the frame** (0.5–0.8 s in Debug for MultiShowcase,
   mostly the file scan in `AssetDatabase::refresh`).~~ Closed in December 2026. In a Release editor with a project
   of 620 assets (235 `.clip` files) every return took 1.8–2.1 s, of which about 1.5 s was `importOutdatedClips`: it
   parsed every clip only to find out whether it has a base or a reference clip. Now (`editor/src/ProjectScan.h`):
   * When focus returns, a worker reads the names, sizes and times of the project's files and of the packages'
     shader sources into one number (about 35 ms). The same number as last time: nothing else happens, and the
     main thread does no work.
   * Another number: the worker also reads the asset index (`AssetDatabase::scan`, 0.3–0.5 s in all) and the main
     thread takes it over (`apply`), runs the importers and sends `FilesChanged`: one frame of about 70 ms in that
     project. When the editor changed its assets meanwhile (`AssetDatabase::revision`), the scan is made again.
   * `importOutdatedClips` parses only clips that name a base or a reference, and remembers what it found until the
     file changes. Every other refresh of the assets gains from it too (1.8–2.1 s before, 0.4–0.5 s now).

   What remains: importing what did change (a new model, a large texture) still runs on the main thread. Importers
   on a worker with a live editor would need packages to declare explicitly that their `importAssetsWork` shares
   no state with the UI (e.g. an import queue with a lock per package).
2. ~~**The renderer's first frame** (140 ms in Debug: targets, pipelines of all passes, sky tables)
   is under the loading screen, but it is still one long frame.~~ Closed in
   [pipeline-cache.md](pipeline-cache.md): the project opening step "Preparing shaders" (`EditorTask`)
   warms up the engine's pipelines on pipeline threads, and the project's `VkPipelineCache` is in
   `Library/ShaderCache` (saved after warm-up, in the background and on exit). Pipelines created at renderer
   start compile side by side (`rhi::AsyncPipelines`). What remains: a persistent Dawn cache (an open
   issue in pipeline-cache.md).
3. `rebuildTypes` (79 ms in Debug) and a single package library (up to 42 ms) are the longest indivisible
   slices. Splitting `rebuildTypes` needs rebuilding the type registry in the background and swapping it.
4. `me.navigation`: `update` reads the project's maps every 700 ms (`MapRegistry::load`), about 30 ms in Debug.
   Proposal: read only after `SceneOpened` / `SceneSaved` / `FilesChanged` events.
5. **Clouds from a great height**: almost horizontal rays cross the layer over tens of
   kilometres with a fixed step count (32–64), so thin streaks are visible near the horizon. Proposal:
   a step growing with distance and a march length limit that depends on the quality level.
6. The Project window costs about 8 ms per frame in Debug with MultiShowcase open (the profiler zone
   "Project"): to be checked (the thumbnail grid / folder listing).
7. **Package "Create" items that ask for a name in a separate window** (and create the file later) are not
   a creation step: only files created right after the click are steps. Proposal: a
   "file created" event in `EditorContext` for packages.
8. **Moving files through Tools → Check Project Layout** is not a step of the Project window.
9. **Document histories do not survive closing the document or the editor** (as before); a C# window after
   a script rebuild starts the history from the new instance.
10. **The undo test needs a GPU and a desktop** (`ME_TEST_SKIP_EDITOR=1` skips it) and takes about 2–3 min in
    Debug (building the test project's C#). Some windows are checked only in the "empty document / nothing
    selected" state (Animator, Audio Designer, Modeler, VFX: node fields drawn without ImGui widgets).
