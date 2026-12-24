# The Scene view's tool palette

## Decision

Every interactive tool of the Scene view (the editor's Move / Rotate / Scale, the terrain's brushes and road points,
the modeler's shapes and mesh editing) is a tool of one palette drawn by the editor. Exactly one tool is active; only
the active tool gets the mouse. Packages register tools through `EditorPackage::registerPaletteTools` and the
`ScenePalette` interface (`editor/include/me/editor/SceneTools.h`).

Before, each package decided by itself when its tool was active (`EditorPackage::sceneTool` ran for every package
every frame), drew its own buttons (the modeler a mode strip in the Scene toolbar and a tool strip over the view, the
terrain a mode toolbar in the Terrain inspector), and the editor's gizmo ran next to them. Tools could fight over a
click (the gizmo of a selected road volume and the road's point handles, a terrain brush and the modeler's shape
drawing), and the user had no single place to see and pick a tool.

## Approaches considered

- **Only a convention on `sceneTool`** (packages check each other's capture flags): no change to the API, but still
  no single place to pick a tool and no "exactly one".
- **A tool palette owned by the editor** (chosen): tools are data (id, group, icon, availability, callbacks), the
  editor draws them and owns the active tool.
- **Options in the Inspector** instead of a panel in the view: the Inspector shows the selected entity, and tools
  change the selection (the modeler selects what it creates, a click on a road selects it); the options would jump
  or need a special "tool" mode of the Inspector, which may also be docked behind another tab. The options panel
  over the view (top right, foldable) stays put whatever is selected and is where the user works.

## Design

- `PaletteTool`: `id`, `group` (tools of a group sit together; groups in the order they were first added, so the
  editor's Transform group is first), English `label` / `tooltip` / `unavailableHint` (translated when drawn, in
  the domain of the package that added the tool, so they follow a language change), `shortcut` text and an optional
  `key` the editor handles, a `ui::Icon` or a `drawIcon` callback (the modeler's own icons), `available`,
  `activate` / `deactivate`, `scene` (every frame while active, gets `SceneToolInput`) and `options`.
- `ScenePalette`: `add`, `remove`, `activate`, `activateDefault`, `active`. Reached through
  `EditorContext::scenePalette()` (null in hosts without a Scene view).
- The default tool is the transform tool used last. **Esc** returns to it unless the tool set
  `SceneToolInput::escapeHandled` (it cancelled something of its own: a shape half drawn, a ramp drag, a modal
  operation); **Q** returns to it unless the tool captures the keyboard. A second click on the active tool does the
  same, and so does the palette when the active tool stops being available (play mode, the road was deselected).
- The entity gizmo is drawn only while a transform tool is active.
- `EditorPackage::sceneTool` stays: it runs for every package after the active tool, for what picks one of the
  package's tools: keys (the modeler's B / C / T / N / U / G / Tab) and a click on a handle shown while a transform
  tool is active (a NavLink's end, a joint of the clip being edited; `SceneToolInput::transformToolActive`).
- Callbacks run inside the editor's guard: a failing tool switches its package off and its tools are removed. A
  switch asked for from inside a callback waits until the callback returned.
- Packages keep their own state (the terrain's `mode_`, the modeler's `tool_` and edit mode) and keep the palette
  in step once per frame (`syncPalette` in their `update`): a change made elsewhere (a key, the Modeler window, a
  tool for AI assistants, a new terrain starting in Sculpt) activates the matching tool; the palette's callbacks
  set the package's state when the user picks a tool there. Callbacks are idempotent for that reason.

## Tools moved

| Group | Tools | What it replaced |
|---|---|---|
| Transform | Move, Rotate, Scale (W / E / R) | the three toggles of the Scene toolbar and the editor's W / E / R |
| Curves (the editor's own) | Curve points (an entity with a Spline selected; a click on a point picks it) | new with Path joints; its handles are `ScenePoints` (me/editor/ScenePoints.h). Also edits roads and rivers: the terrain's Points tool is gone |
| Terrain | Sculpt, Paint, Holes (available when the scene has a terrain), Points (a road or river selected) | the Terrain inspector's mode toolbar (Settings stays in the inspector as a section); the always-on point handles of a selected road / river |
| Modeler | Draw shape (one tool, the shape in its options), Cut opening, Measure, Paint, Edit mesh (Vertex / Edge / Face and the edit-mode tools in its options) | the modeler's mode toggles in the Scene toolbar, its tool strip over the view and the Tool section of the Modeler window |

| Navigation | Link ends (an entity with a NavLink selected) | the handles that took the mouse whenever a NavLink was selected |
| Animation | Pose bones (the Animation window shows a clip of a skeleton) | clicking joints with any tool; the bone's gizmo followed the entity's Move / Rotate / Scale |

Link ends and Pose bones came later. Their handles were useful without picking anything first, so a click on one with
a transform tool still works: it picks the tool and starts there. With any other tool (a terrain brush) the handles
leave the mouse alone. Pose bones owns the mouse: a click beside the joints no longer selects another entity, which
used to close the clip's preview and drop its pins. W / E / R choose the bone's gizmo while it is active.

## What changed during implementation

- Brush tools no longer need the terrain to be selected: they worked on every terrain under the brush anyway. The
  Paint options show the layers of the selected terrain, else of the terrain under the brush, else of the first one.
- The twelve shapes of the modeler are one palette tool with a picker in its options, so the palette fits a normal
  view height in one column (it wraps into more columns in a small view).
- In edit mode, Esc with nothing selected now leaves editing (it did nothing before).

## Open

- The palette's state (the folded options panel, the last transform tool) is not saved between sessions.
