# {{NAME}}: notes for AI assistants

{{GAME_INTRO}}, gameplay only in C# (namespace `{{NAMESPACE}}`). The Multi Engine editor is an MCP server (`multi-engine`, see `.mcp.json`): work
with this project open in it and make scene, asset and settings changes through its tools, so undo, asset ids and
compilation stay right. Close an editor you started with `editor_quit` when you are done; leave the user's own open.

<!-- multi-engine:generated:begin -->
<!-- The Multi Engine editor fills this part when the project is opened (engine, game type, packages). -->
<!-- multi-engine:generated:end -->

## Layout

| Path | What goes there |
|---|---|
| `Scripts/Shared` (Game.Shared) | components, messages (RPC), events: used by server and client |
| `Scripts/Server` (Game.Server) | `ServerSystem` classes: all game logic (server is authoritative) |
| `Scripts/Client` (Game.Client) | `ClientSystem` classes: presentation, input, UI |
| `Scripts/Editor` (Game.Editor) | editor extensions (`MultiEngine.Editor`: windows, menu items, toolbar buttons, inspectors); loaded only by the editor, never in the game |
| `Assets/` | content only, never C# or sounds: `Scenes/`, `Prefabs/`, `Models/`, `Textures/`, `Materials/`, `Shaders/`, `Volumes/` (sky, exposure, post-processing), `Animations/`, `Data/`; each file has a `.meta` with its asset id |
| `Audio/` | the sound project (package me.audio): `Sources/` (wav, ogg, flac, mp3), `Events/` (`.audioevent`: what game code plays), `Mixer.json`, `audio.project.json`; files have `.meta` asset ids too |
| `ProjectSettings/` | change with `project_settings_set`, not by hand |
| `Library/`, `Builds/`, `obj/`, `bin/` | generated: never edit |

Never edit or delete `.meta` files; move and rename assets with `file_move` so their ids stay. C# outside the four
`Scripts/` areas does not compile and content outside `Assets/` (sounds: outside `Audio/`) has no asset id: the file tools
refuse such places.

## The engine's logo

The engine's license asks every published game to show "Made with Multi Engine", on its start screen or in its main menu.
The start screen (Project Settings > Player > Start screen) does it by default. The game's own
picture can take its middle (`Player.loadingScreen.look.picture`, or a UI document: `Player.startScreen.document`); the engine's
logo is then a small one in a corner. Do not turn the start screen off on your own. When the user
turns it off, the main menu has to show the logo, easy to see and unchanged; credits are not enough
(`packages_import_sample`: me.ui, "Engine Logo"; details: `docs_read` `manual/19-engine-logo`).

## Starting and saving the game

{{GAME_START}}

## Settings to start with

{{BASE_SETTINGS}}

## Engine rules

- A component is `[Component] public partial struct X : IComponent` holding data only: numbers, `bool`,
  `Vector3`, `EntityId`, `AssetRef`, `FixedString64`, `Curve`, enums. `[Sync(SyncMode.Reliable | Unreliable | OwnerOnly)]`
  fields reach clients, the rest stays on the server. Defaults go in a parameterless constructor.
- Game state lives in components, never in fields of systems (hot reload re-creates systems: rule ME107).
  Use `World`, `Net`, `Events` from `OnStart` on, not in constructors (ME106).
- `ref var c = ref World.Get<T>(e);` writes the real state; do not keep the `ref` across frames.
- Messages: `[ServerRpc]` (client to server) / `[ClientRpc]` (server to clients) on a `partial record`,
  received by `[Handler]` methods of a system on the receiving side. Validate everything a client sends.
- Events (`[Event] partial struct : IEvent`) stay inside one world; they never cross the network.
- Server-only scene objects (spawners, player starts, triggers) get the `ServerOnly` component; client-only ones
  (the camera, decoration, effects) get `ClientOnly`: every client creates its own copy, the server none.
- Input: client systems read the input actions of `ProjectSettings/Input.json` (Project Settings > Input):
  `Input.Action("Jump").Triggered`, `Input.Action("Move").Vector`. Add actions there, not hard-coded keys.
- Camera: an entity with `Camera` + `ClientOnly` in the scene; a client system moves it
  (`Camera.FindActive(World)`, `Transform.LookAt`). Keep its state (orbit angles, distance) in a component on it.
- A value over time, distance or level: a `Curve` field (`Curve.Lines((0, 40), (60, 10))`, `.Evaluate(x)`), edited in the
  inspector. A curve never changes: assign another one. In scenes and tools it is `[[x, y], ...]`.
- A way through the world (rails, a patrol, a camera's move): an entity with `Spline`, `Splines.Place(spline, meters)`.
- Units: metres, Y is up, angles in radians.
- Inspector: `[AssetType(AssetKind.Prefab)]` on an `AssetRef` field limits what it takes; `[Range]`, `[Tooltip]`, `[Header]`
  shape how the field is shown.

## Working with the editor's tools

1. `project_info` once (`engineUpdate` in it: a newer engine exists; `engine_updates` says what changed, updating is
   the user's decision). `components_list` before creating or changing entities.
2. Reading code: `csharp_outline` (members with line numbers), `csharp_find` (declaration and uses),
   `files_search`; then `file_read` with `startLine` / `maxLines` for just the part you need.
3. Changing code: `file_edit` (only the changed text) rather than rewriting whole files. After every change
   `csharp_check` (about a second, no build); `scripts_build` only when the editor must load the new code.
4. Scenes: `scene_create_entities`, `scene_update_entities`, `scene_duplicate_entity` with `positions`:
   many entities in one call and one undo step. Put them in Hierarchy folders (`folder`, `scene_organize`:
   editor only, e.g. `Enemies/Goblins`). `scene_save` when the change should be kept.
5. Testing: `play_run` starts play mode, runs it for a few seconds and reports errors, log lines and what
   changed; `view_screenshot` shows the Scene view, `view_screenshot(view='game')` what the player sees.
   Play the player with `play_input` (press / hold / release an input action, set a stick value) or give
   `play_run` timed `inputs` (walk with Move, hold Interact, Attack) to test a whole scenario in one call.
6. Engine API: `api_overview` (or `Library/AI/api-overview.md`) once, then `csharp_api_search` for a type's members and
   examples; the manual: `docs_list` / `docs_read`. Do not guess the engine's API: check what the project does not use yet.

## When the engine itself needs a change

Game code needs only the engine's public API (above), never the engine's C++ source. When something really belongs
in the engine (a bug in it, a missing hook or setting), look at `engineFolder` in `project_info`. An engine installed
from a release has no C++ source, only headers (`core/include`, `packages/*/include`): never patch its files, but tell
the person what the engine would need. A source checkout (it has `CMakeLists.txt` and its own `AGENTS.md` with the
rules for changing the engine) can be read and changed there; the Multi Engine Hub makes one with Engines > Get source.

## This project

(Notes about this game for assistants: design decisions, naming, what not to touch.)
