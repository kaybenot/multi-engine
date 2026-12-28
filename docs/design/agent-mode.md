# Background agent mode: an editor without focus, UI state as JSON, clicking through MCP

Design note for the mode in which an AI assistant (through MCP) works on the engine and tests it while the user
does something else on the computer, e.g. plays a game in full screen. The editor does not steal focus, show
windows or play sounds, and it saves CPU/GPU. Instead of desktop screenshots the agent gets the editor state and the
widget tree as JSON, and clicks and types in the editor's UI and in the game through virtual input, without the real mouse and keyboard.
Screenshots remain for judging images (rendering, UI appearance).

Each stage is a separate commit ("Agent mode, stage N: …"). Status: the [Progress](#9-progress) section.

---

## 1. Starting state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| MCP server | Streamable HTTP on `127.0.0.1:47100` (when taken: the next 9 ports), a discovery file `<user-dir>/mcp.json` (`url`, `engine`). JSON-RPC without HTTP: `McpServer::handleMessage` (tests). Read-only mode and a list of disabled tools (the AI Assistants window). | `editor/src/mcp/McpServer.*`, `McpWindow.cpp` |
| Tools | `ToolRegistry` (about 140 tools of the editor, packages and C#). Calls from the HTTP thread go into a queue; `tools_.pump()` in `EditorApp::update` runs them between frames. A multi-frame tool: `ToolCall::defer()` + `ToolReply::finish()`. | `EditorTools.h`, `ToolRegistryImpl.*` |
| Stdio bridge | `Engine.Tools mcp`: forwards stdin/stdout to the address from `%APPDATA%/MultiEngine/Editor/mcp.json`; without an editor it answers "not running" and checks every 2 s whether the editor is back. It cannot start one. | `managed/Engine.Tools/Mcp/StdioBridge.cs` |
| Window | `main.cpp`: `settings.maximized = true`, after `init` always `window.show()`. `AppWindow` creates the window hidden (`SDL_WINDOW_HIDDEN`) and shows it only in `show()`. Loop: with a minimized window `SDL_Delay(16)` and `drawUi`/`renderScene` skipped. | `editor/src/main.cpp`, `packages/me.graphics/src/AppWindow.cpp` |
| Frames | Drawing to the swapchain (`VulkanContext::beginFrame/endFrame`: acquire, submit, present). No offscreen target. Frame limit only through vsync (FIFO); without focus the editor keeps drawing at 60 FPS. No lowering of the process priority. | `VulkanContext.cpp:637-797`, `VulkanWindow.cpp` |
| Screenshots | `view_screenshot`: a copy of the Scene/Game view color target after two frames. With a minimized window the tool returns an error at once, and waiting jobs end in a timeout. There is no screenshot of the whole editor UI (swapchain images do not have `TRANSFER_SRC`). | `Screenshot.cpp`, `BuiltinToolsProject.cpp:1441` |
| ImGui hooks | `me_imgui` (imgui.dll, shared by the editor and packages) is compiled with `IMGUI_ENABLE_TEST_ENGINE`; `cmake/imgui/ImGuiHooks.cpp` implements `ImGuiTestEngineHook_ItemAdd/ItemInfo` and forwards them to one pair of functions set by `meImGuiSetItemHooks`. Undo uses `ItemInfo` (always on: `TestEngineHookItems = true`). | `cmake/imgui/ImGuiHooks.cpp`, `editor/src/Undo.cpp:283` |
| Editor state | No tool describing open windows, modals, popups and running tasks. `editor_focus_window` switches an ImGui tab (not the system window). Editor modals: `drawModals` (`###mUnsaved` etc.), package and C# code modals separately. | `EditorApp.cpp:1503` |
| The game in Play mode | `play_input`/`play_run.inputs`: input actions simulated without focus (`ClientHost::simulateAction`, `InputState::simulated`, 8 slots, the oldest silently dropped). Mouse and keyboard read only with Game view focus (`InputState::focused`); C# (`Input.Evaluate`) and `me.ui` (`UiWorld::processInput`, C++) do not see the pointer without focus. `ui_status` only reads. | `core/include/me/core/Input.h`, `ClientHost.cpp:173-212`, `Input.cs:197`, `UiSystem.cpp:665` |
| Built game | `runServer`: `ChildProcess::start(..., newConsole = true)` → `CREATE_NEW_CONSOLE` (a console window on top). `runClient`: an ordinary game window (shown, with focus). No automation channel in the client. | `BuildAndRun.cpp:170-225`, `Platform.cpp:135` |

### 1.1. Places that can steal focus, pop up or block work

Searched for: `SDL_ShowWindow`, `SDL_RaiseWindow`, `SetForegroundWindow`, `ShellExecute`, `MessageBox`,
`SDL_Show*Dialog`, `CREATE_NEW_CONSOLE`, `std::system`, the clipboard, sounds.

| Place | What it does | Handling in the background |
|---|---|---|
| `main.cpp:119` `window.show()` | shows the editor window | not shown; `editor_window show` on explicit request, without activation by default |
| `AppWindow.cpp` `SDL_MaximizeWindow` | maximizing (deferred until shown on a hidden window) | in the background the window has a fixed background size, no maximizing |
| `AppWindow.cpp:211`, `runtime/client/main.cpp:170,264` `SDL_ShowSimpleMessageBox` | a graphics error window (with the system sound) | `errorDialogs = false` in the background: only the log and the exit code |
| `CrashHandler.cpp:161` `MessageBoxW(MB_TOPMOST)` | an "editor crashed" window on top | in the background only a report in a file |
| `EditorApp.cpp:1045-1063` `SDL_ShowOpen*Dialog` | native dialogs (open project, import, scene, package) | not opened in the background; the agent's action gets the error "pass the path in the tool's argument …" |
| `me.profiler/editor/ProfilerWindow.cpp:100` | a native dialog for loading/saving a recording | the same (through `EditorContext::nativeDialogsAllowed()`) |
| `Platform.cpp` `openUrl` (`ShellExecuteW(SW_SHOWNORMAL)`), `revealInFileManager`, `openWithDefaultApp`, `openInScriptEditor` | browser, Explorer, the default program, VS Code | not started in the background; the address/path goes to the log and to the "blocked actions" in the tool's reply |
| `BuildAndRun.cpp:228` "Rebuild Editor from Source" | a console window `start "Multi Engine build"`, waits for *every* `editor.exe` to close | in the background without a console window (the `engine_rebuild` tool, `BuildTools.cpp`): the script waits for every `editor.exe` to close, builds into a log and restarts the editor with `--background`; the tool refuses when another editor is running |
| `ChildProcess::start(newConsole)` | the game server with a console window | stage 6: `CREATE_NO_WINDOW`, log captured |
| game client (`runClient`) | the game window on top | stage 6: `--background` |
| `me.auth.oidc/Managed/OidcProvider.cs:39` `Process.Start(UseShellExecute)` | login in the browser (the game in Play mode) | in the background (`ME_BACKGROUND=1`) the address only goes to the log |
| git (cloning, pull over HTTPS) | Git Credential Manager can show a login window | in the background `GIT_TERMINAL_PROMPT=0`, `GCM_INTERACTIVE=Never` in the process environment (children inherit it) |
| `ImGui::SetClipboardText` (copy path, component values, graph nodes, …) and pasting | the user's system clipboard | in the background and during agent actions a private ImGui clipboard |
| `me.audio` in Play mode | game sound | muted in the background (`AudioEngine::setMuted`), can be turned on |
| `gameInput_.applyCursor` / `applyTextInput` (Game view) | relative mouse mode, IME on the window | skipped in the background (the real cursor is untouched) |
| notification sounds | none in the code (apart from the system sound of `MessageBox` windows, above) | — |

`SDL_RaiseWindow`, `SetForegroundWindow`: not used. The other `CreateProcess` calls in the editor
(`launchDetached`, `runCaptured`, `PipeProcess`) already have `CREATE_NO_WINDOW`.

## 2. Architecture

```
 agent (Claude Code, …)
   │ stdio                      │ HTTP (Streamable)
   ▼                            ▼
 Engine.Tools mcp ──────► editor.exe --background --project P --user-dir U
 (bridge: editor_start,        │
  instance chosen by P)        ├─ McpServer ── ToolRegistry ── pump() between frames
                               │                  ▲  wake (SDL user event) on a new call
                               ├─ AgentMode       │
                               │   ├ frame limit (active / idle), priority, silence
                               │   ├ offscreen: AppWindow → VulkanContext::setOffscreen (no swapchain)
                               │   ├ UiRecorder: ImGui hooks + ImGui text log for 1 frame
                               │   ├ AgentInput: ImGuiIO events over N frames, filter for real events
                               │   └ private clipboard, blocking dialogs / the browser
                               └─ Play mode: ClientHost (actions, pointer, keyboard simulated) → C# / me.ui
                                             built client --background --automation → build_client_*
```

### 2.1. Window modes

| Mode | System window | Drawing | ImGui input |
|---|---|---|---|
| normal (unchanged) | shown, maximized | swapchain, vsync | real SDL events |
| normal, minimized | minimized | nothing, unless an MCP request needing a frame is waiting: then offscreen at the last window size | — |
| background (`--background`) | hidden, never activated | offscreen at a fixed size (`--background-size`, default 1920×1080), no presentation | virtual only (the agent) |
| background, shown (`editor_window show`) | shown without activation (`SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN=0`) | swapchain, background frame limit | real; an agent action is interrupted when the user starts using the window |

Offscreen is an image in the swapchain format (ImGui has pipelines for that format) with `COLOR_ATTACHMENT | TRANSFER_SRC`;
in offscreen mode `VulkanContext::beginFrame` skips acquire, and `endFrame` submits without semaphores and without present.
The same image serves `editor_screenshot` in normal mode too: one frame is then drawn offscreen
(not shown; the previous one stays on screen).

### 2.2. Frame limit and resources

- In the background: `activeFps` (default 30) while Play mode, an agent action or an editor task is running, or a tool call
  is waiting; otherwise `idleFps` (default 8). Flags `--background-fps <active>[:<idle>]`, a setting in
  Preferences > AI Assistants. The loop does not sleep "blindly": it waits for an SDL event with a timeout, and the tool registry
  wakes it with an SDL user event when a call arrives, so the reply does not wait for the next frame.
- The game simulation has its own fixed step (server: `tickRate`, client: 60 Hz commands with an accumulator); the editor frame's `dt`
  is clamped to 0.1 s, which is why `activeFps` ≥ 10 applies in Play mode.
- Priority: `BELOW_NORMAL_PRIORITY_CLASS` (Windows). Child processes (`dotnet build`, the shader compiler, the game server and
  client) inherit this class automatically (`CreateProcess` without a priority flag under a BELOW_NORMAL parent).
  Optionally `--eco` = EcoQoS (`ProcessPowerThrottling`, `PROCESS_POWER_THROTTLING_EXECUTION_SPEED`): Windows 11
  moves the threads to efficiency cores and lowers the clock; building scripts then takes noticeably longer, so it is
  off by default.
- GPU: `--gpu=auto|integrated|discrete` (`ContextSettings::gpuPreference`): on a laptop with two cards the background editor
  can draw on the integrated one and leave the discrete one to the user's game.

### 2.3. Widget tree (`editor_ui_tree`)

The Dear ImGui Test Engine library has its own license (free only for some uses), so **we do not include it**.
The hooks of the ImGui core (`IMGUI_ENABLE_TEST_ENGINE`) are already in `ImGuiHooks.cpp`; we add a second pair of functions,
independent of undo (an "observer"), set only for the duration of a recording. The hooks are in imgui.dll, so they cover the windows of the editor,
packages and C# (Editor API) without registration.

A recording lasts one full frame (`beginUiFrame` → the end of `drawUi`):

- `ItemAdd(id, bb)`: every item with an ID: the window (`CurrentWindow`), the rectangle, the item flags (disabled), the depth of
  the ID stack; parent = the tree node / tab whose ID is at the top of the window's ID stack (TreePush and BeginTabItem
  push the node's ID), section = the last header (`CollapsingHeader`) in that window.
- `ItemInfo(id, label, flags)`: the label and state: `Checkable/Checked`, `Openable/Opened`, `Inputable`, `Edited`.
- Text: for the duration of the frame ImGui's log to a buffer is on (`LogToBuffer(0)`: depth 0, so the log expands
  nothing). Every drawn text goes into `g.LogBuffer`; the text between two consecutive items belongs to the
  earlier one. That gives field values (drag/slider/input: the text before the label), the combo preview and the texts of
  modals ("Save changes?"). Limitation: static text drawn right after an item sticks to it.
- Item type from flags and the window: `checkbox`, `menuItem` (an item with the Checkable flag in a menu window), `menu`
  (Openable in the menu bar / a menu), `treeNode`, `tab` (a tab item in `CurrentTabBar`), `field` (Inputable: input,
  drag, slider), `option` (an item in a combo popup), `button` (the rest with a label: button, selectable, radio,
  link), `item` (only an ID and a rectangle: combo, image, a custom widget).
- Path: `Window/Section/…/Label` (the label without the `##` part), plus `id` (the ImGui ID in hex). The ID is stable between
  frames (a hash of labels and `PushID`), the path is readable; actions accept either.

### 2.4. Virtual input (`editor_ui_action`)

An action is a list of steps, one per frame, executed in `update()` before `NewFrame`: `AddMousePosEvent`, (frame)
a check whether the target is under the cursor (`HoveredId`), `AddMouseButtonEvent(down)`, (frame) `up`, (1–2 frames)
collecting the changes. Keys: `AddKeyEvent` with modifiers (`ImGuiMod_Ctrl` …), text: `AddInputCharactersUTF8`.
`setValue`: a double-click (Ctrl+click for a slider/drag) activates text editing, Ctrl+A, typing, Enter.

Real SDL mouse/keyboard events do not reach ImGui during an action (`AppWindow::setEventFilter`). In the background
always. In a visible window, a mouse move, click or key press by the user ends the action with the error "the user is using
the editor" and hands input back to them; a bar "An AI assistant is using the editor" (with a Stop button) is visible during the
action and for 3 s after it.

The action's reply: whether the target was found and enabled, and the state difference: new/closed popups and windows, the item's value
before/after, new errors in the console, blocked actions (file dialog, browser).

### 2.5. Pointer and UI in the game

`InputState` gets a `simulatedDevices` field (bits: pointer, keyboard). `ClientHost` keeps a queue of pointer steps
(position in view units, buttons, wheel, in client time) and before each client frame writes
them into the `mouse*` fields of its `InputState` and sets the bit. C# (`Input`) and `me.ui` (`UiWorld::processInput`) read
the mouse when `focused || pointer bit`, the keyboard when `focused || keyboard bit`. That way both the UI and game code
(click-to-move: screen → world) work without Game view focus.

`ui_interact` (the me.ui package) turns a command into pointer/keyboard steps (a click in the middle of an element, dragging
a slider to a value, focus + typing text + Enter, choosing a dropdown option), so it goes the same path as
a real click (`processInput` → the element's actions → EventBus, bindings).

Action slots: 8 simultaneously held actions are enough for typical scenarios (movement, jump, sprint, attack,
aiming, interaction); overflowing is no longer silent: `play_input` returns an error with the list of held actions.

### 2.6. Built game

Dedicated server: `CREATE_NO_WINDOW`, stdout/stderr through a pipe into a buffer in the editor (`game_log`). Client:
`--background` (like the editor: hidden window, offscreen, frame limit, muted, lower priority) and
`--automation <discovery file>`: an HTTP server on `127.0.0.1:0` with a token (a discovery file with the port and token in
`Saved/`), JSON: `status`, `input`, `pointer`, `ui_status`, `ui_interact`, `screenshot`, `log`. The editor exposes this
as the `build_client_*` tools. The channel is in every client build, but without the flag it opens nothing (cost:
one argument check); a game shipped without the flag listens on no port.

### 2.7. Starting through MCP and multiple instances

- Besides `<user-dir>/mcp.json`, the editor writes an instance file `%APPDATA%/MultiEngine/Editor/instances/<pid>.json`
  (`url`, `pid`, `project`, `background`, `userDir`). The bridge picks the instance with the given project (the bridge's `--project` or
  the project from `editor_start`), otherwise the user's ordinary editor (`mcp.json`), and as a last resort the newest
  reachable instance. Files of dead processes are removed.
- A background editor: automatic port (`0`), by default a separate user directory
  `%APPDATA%/MultiEngine/Editor/agent/<hash of the project path>` (the user's window layout and settings untouched).
- Project lock: `Library/editor.lock` opened exclusively while working (the system releases it after a crash). A second
  editor gets a clear error with the PID and mode of the first.
- `editor_start` (bridge) and `Engine.Tools editor start --background --project <path>`.

## 3. Tools (new and changed)

| Tool | Arguments | Returns | Read-only |
|---|---|---|---|
| `editor_window` | `action`: `status` \| `show` \| `hide` \| `restore` \| `minimize`; `activate` (bool, default false); `idleFps`, `activeFps`; `muted` | window mode, size, frame limits, muting | no |
| `editor_state` | `writeTo` | window mode, project, scene + unsaved, selection, Play, windows/tabs (visible on top), modals and popups (title, text, buttons), tasks with progress, recent warnings/errors, the number of new errors since the previous call | yes |
| `editor_ui_tree` | `window` (title or id), `maxDepth`, `maxItems`, `visibleOnly`, `writeTo` | windows with items: `path`, `id`, `type`, `label`, `rect`, `value`, `checked`, `open`, `disabled`, `hovered`, `active` | yes |
| `editor_screenshot` | `window` (optional), `maxWidth` | a PNG of the whole UI or a cropped window | yes |
| `editor_wait` | `until`: `tasksDone` \| `popupOpen` \| `popupClosed` \| `log` \| `frames`; `text`, `frames`, `timeoutSeconds` | what happened, time, state | yes |
| `editor_ui_action` | `action`: `click` \| `doubleClick` \| `rightClick` \| `hover` \| `drag` \| `scroll` \| `type` \| `key` \| `select` \| `setValue`; target: `target` (path/ID/label) or `x`,`y` (UI pixels); `to` / `toX`,`toY` (drag), `text`, `keys` (`Ctrl+S`; with `scroll` and `drag`: modifiers held meanwhile, e.g. `Ctrl`, `Shift`), `option`, `value`, `dy` | the target found, whether enabled, changes (popups, windows, value, errors, blocked actions) | no |
| `play_pointer` | `client`, `x`,`y` (0..1 or `pixels: true`), `action`: `move` \| `click` \| `down` \| `up` \| `drag` \| `scroll`; `button`, `toX`,`toY`, `seconds`, `wheel` | the step performed, position | no |
| `play_run.inputs` | steps with `pointer: {...}` next to actions | as before | no |
| `ui_interact` | `element` (a name/path from `ui_status`), `entity`, `client`, `action`: `click` \| `toggle` \| `setValue` \| `setText` \| `select` \| `focus` \| `navigate`; `value`, `text`, `option`, `direction`, `submit` | the element's state after the action, UI events (UiClicked …) | no |
| `game_build` | `background` (default true when the editor is in the background) | as before + processes | no |
| `game_log` | `process`, `lines` | the log of the built game's server/clients | yes |
| `build_client_status`, `build_client_input`, `build_client_pointer`, `build_client_ui`, `build_client_screenshot` | `client` + as their Play counterparts | | |
| bridge: `editor_start` | `project`, `background` (default true), `userDir` | instance, address, startup time | no |

All tools with `writeTo` save the result as JSON in `Library/Automation/` (a relative path, without leaving the
folder). Actions respect the server's read-only mode (unavailable) and the list of disabled tools.

## 4. Decisions

1. **Offscreen in `VulkanContext`, not a separate renderer.** ImGui has pipelines for the swapchain format; an offscreen image in the
   same format allows the same drawing path without a second backend initialization. WebGPU (game clients only)
   has no offscreen: a client's `--background` on WebGPU shows the window without activation (open issues).
2. **The SDL window stays** (hidden), because SDL3 and the ImGui backend need a window (events, DPI, IME). An editor with no
   window at all is out of scope.
3. **Text through the ImGui log** instead of patching the ImGui sources: the log is part of the public (internal) API, works
   for every widget, and is on only in the recording frame.
4. **Virtual input through the `ImGuiIO` queue**, not through `SDL_PushEvent`: it does not touch the system cursor, does not
   need focus and does not mix with SDL's keyboard state.
5. **"The user wins"**: in a visible window the first real input event interrupts the agent's action.
6. **The client automation channel only behind a flag**, in every build (development and release): without the flag there is no
   socket or thread; with the flag it listens only on `127.0.0.1` and requires the token from the file. A separate
   "development" build variant does not exist in the engine today; adding one is described in the open issues.
7. **The project lock** applies to normal mode too (two normal editors on one project also broke things: `Library/`,
   autosave); the message says which process holds the project.

## 4a. Stages

| Stage | Scope |
|---|---|
| 0 | investigation, this document |
| 1 | `--background`, offscreen, frame limit, priority, GPU, silence, no windows, private clipboard, `editor_window` |
| 2 | `editor_start` in the bridge, `Engine.Tools editor start`, a separate user-dir, automatic port, instance files, project lock |
| 3 | `editor_state`, `editor_ui_tree`, `editor_screenshot`, `editor_wait`, `writeTo` |
| 4 | `editor_ui_action`, event filter, agent bar, reply with changes |
| 5 | `play_pointer`, pointer/keyboard in `InputState`, `ui_interact`, slots |
| 6 | server without a console + `game_log`, client `--background --automation`, `build_client_*` |
| 7 | `--self-test agent` in `build.bat test`, measurements, MCP instructions, documentation |

## 5. Measurements

Windows 11, RTX 3070, Debug build, a project from the template (a scene with a camera and a UI document), 10 s per measurement; CPU is the percentage
of one core used by the editor process (`TotalProcessorTime`), FPS and times from `performance_stats`.

| Editor | FPS | CPU (1 core) | Main thread CPU / frame | GPU / frame |
|---|---|---|---|---|
| normal, window on screen with focus, idle (2560×1369) | 196 | 84.7% | 3.9 ms | 0.55 ms |
| background, idle (1920×1080 offscreen) | 8.1 | 7.3% | (waits) | 2.3 ms |
| background, Play mode, 1 client | 29.3 | 17.8% | (waits) | 2.3 ms |
| built client `--background` | 29 (limit 30) | — | — | — |

- The background editor uses about 12× less CPU than a normal one when idle; in Play mode the 30-frame limit keeps the game smooth for
  the tools. The GPU time of one frame in the background is higher than on screen, because at 8 frames per second the card drops
  its clocks (fewer frames, each slower); the total GPU time per second is about 5× lower.
- The self-test (`--self-test agent`) checks the limit: 16 frames in 2 s of idling at an 8 FPS limit.
- Normal mode: all new per-frame work is constant and cheap (`planFrame`: a few window flags; ImGui hooks: one
  extra observer pointer test per item, which went through the undo hook anyway; `ui::logItemText`: one
  `LogEnabled` test; `UiRecorder::beginFrame`: an empty-queue test). An A/B measurement against the state before the changes in Release
  was not done (open issues).

## 6. How it is done (stages 1–2)

- `VulkanContext::setOffscreen(on, w, h)`: an `rhi::Texture` image in the swapchain format (`ColorAttachment |
  TransferSrc | Sampled`), `beginFrame` without acquire, `endFrame` with a barrier to `TRANSFER_SRC` and a `vkQueueSubmit` without
  semaphores; `readOffscreen` copies it to RGBA8. The interface `WindowBackend::setOffscreen/readOffscreen` (WebGPU:
  "cannot do it" by default). `AppWindow::setOffscreen(on, w, h, scale)` overrides `io.DisplaySize` after
  `ImGui_ImplSDL3_NewFrame`, so ImGui lays out the UI for the background size even with a hidden window.
- `EditorApp::planFrame()` (AgentMode.cpp) before every frame: window or offscreen, blocks (dialogs, external
  programs, clipboard) and the frame limit; `waitForWork()` waits on a `condition_variable` that
  `EditorToolRegistry::setWake` wakes on every tool call to the main thread.
- `--background`: `lowerProcessPriority` (BELOW_NORMAL, `--eco`: EcoQoS), `suppressErrorDialogs` (`SetErrorMode`,
  CRT asserts to stderr: in Debug a VMA assert opened a window and hung shutdown), `ME_BACKGROUND=1`,
  `GIT_TERMINAL_PROMPT=0`, `GCM_INTERACTIVE=Never`; `AppWindowSettings::errorDialogs = false`;
  `setCrashMessageQuiet(true)`; `ImGuiConfigFlags_NoMouseCursorChange`.
- Sound: `AudioEngine::setMuted` (the miniaudio engine volume at 0, the device keeps running); the me.audio package asks
  `EditorContext::audioMuted()` every frame.
- Dialogs: `EditorContext::nativeDialogsAllowed()` / `blockedAction()`; the editor's `showOpenDialog` and the Profiler's dialog
  record, instead of opening a window, what was not opened and what to use instead (a tool with a path argument). `openUrl`,
  `revealInFileManager`, `openWithDefaultApp`, `openInScriptEditor`: `setExternalWindowsBlocked`.
- Stage 2: `FileLock` (`Library/editor.lock`, `FILE_FLAG_DELETE_ON_CLOSE` / `flock`) before opening the project;
  `McpServer::setDiscoveryFiles` writes `mcp.json` and `instances/<pid>.json` (with the project, mode, user
  directory; the file is replaced through a rename); port 0 in the background. `Engine.Tools`: `EditorInstances` (list, choice by
  project, start with waiting for the instance file, the editor log read asynchronously so a full pipe does not
  stall it), `StdioBridge` (`--project`, `editor_start` always listed), `editor start|list`.

## 7. How it is done (stages 3–4)

- `UiRecorder` (editor/src/UiRecorder.*): records one frame on request. In `beginUiFrame` (right after `NewFrame`)
  it sets the hook observer (`meImGuiSetItemObserver`, a second pair in `ImGuiHooks.cpp`, independent of undo) and turns on
  `ImGui::LogToBuffer(0)`; in `endUiFrame` (before `Render`) it turns both off and assembles the result. Without a request: zero work (one
  pointer comparison per item, as before for undo).
- Types from status flags and ImGui log decorations: `[...]` button, `[x]`/`[ ]` checkbox, `(x)` radio, `{...}` field or
  combo (value), `>...` tree node, `###...###` header, `/...\` tab; window `##Menu_*` / `##Combo_*` /
  popup / modal from the window flags. The popup's opener: `ImGuiPopupData::PopupId` (menus and context menus have the item's id,
  a combo `ImHashStr("##ComboPopup", 0, id)`).
- Labels: the visible part of the ImGui label; in the property grid (`ui::propertyRow`) the row label from the undo service
  (`ui::undoRowLabelNow()`, the table's value column) with an index `[0]`, `[1]`… for several fields in a row; then the text
  from the log; finally the hidden `##name` part. Widgets that draw text through `ImDrawList` (`ui::iconButton`, `ui::button`,
  `toolbarDropdown`, `sectionHeader`, Hierarchy rows, Project window tiles, the asset picker) write their label into the
  log through `ui::logItemText` (only active in the recording frame).
- Parent: the node/tab whose id is at the top of the id stack (ImGui pushes the id of an open node before reporting), otherwise
  the last open header in the window until a header at the same level or an item shallower in the id stack.
- Modal text: text drawn after the title bar item goes to the window (`text`).
- `editor_ui_action` (AgentInput.cpp): a queue of operations, one per frame (`AgentService::uiFrames`), recordings asynchronous. `scroll` and `drag` accept `keys` with modifiers only (Ctrl + wheel zooms the timeline, Shift + dragging bypasses snapping): that is how the shortcuts of the shared timeline are checked.
  Move, press and release in separate frames; `AppWindow::setBeforeNewFrame` reapplies the virtual mouse position
  after `ImGui_ImplSDL3_NewFrame` (with a focused window and the mouse outside it, the backend adds the global position).
  `hovered` is checked twice (`AllowOverlap` widgets get hover a frame later), and when the target did not get the mouse,
  `mouseWasOver`: the window covering it. A field's `setValue`: Ctrl+click (drag/slider then accept text), Ctrl+A,
  text, Enter. `select`: a click, a recording of the open list, a click on the option (no such option: Escape and the list of options in the error).
- The event filter `AppWindow::setUiEventFilter`: during an action real mouse movement does not reach ImGui; a user's click,
  key, wheel or text ends the action with an error and passes through. The bar "An AI assistant is using the editor"
  with a Stop button: only with the window on screen, during an action and for 3 s after it.
- During an action: a private clipboard and blocked native dialogs in normal mode too (the agent cannot handle a system
  dialog; the reply says what was not opened and what to use instead).

## 7a. How it is done (stages 5–6)

- `InputState::simulatedDevices` (bits `kSimulatedPointer`, `kSimulatedKeyboard`; size 2236 → 2240, the C# mirror
  `NativeInput.SimulatedDevices`). `ClientHost::queueSimulated` keeps a queue of steps (`Move`, `Button`, `Wheel`, `Key`,
  `Text`, `Wait`, `Release`), `update()` executes one per frame, `writeSimulated` (on every `input()`) overrides the mouse /
  key fields with simulated values; `Release` gives release edges, and a frame later hands the devices back to the player.
- Receivers: C# `Input.Update` treats `simulatedDevices != 0` like focus (the devices then have only simulated
  values), `UiWorld::processInput` reads the pointer with `focused || pointer bit`, keys with `focused || keyboard
  bit`.
- `play_pointer` / `play_run.inputs[].pointer` (editor), `ui_interact` (me.ui editor): an element's point = `Doc::origin +
  rect * Doc::scale` times `UiWorld::inputScale()`. Slider: one press, then up to two corrections when the value differs
  by more than 1% of the range (the slider handle shifts the hit). `UiWorld::signalLog` (the last 64 signals) says which
  UI events went to the game.
- Built game: `ChildProcess::start(..., onLine)`: no window (`CREATE_NO_WINDOW`), stdout/stderr line by line into a
  buffer (server: `game_log`). Client: `--background` (`prepareBackgroundProcess`: BELOW_NORMAL, `SetErrorMode`,
  `ME_BACKGROUND=1`; the window is not shown, `AppWindow::setOffscreen`, frame limit, `input.focused = 0`, no system cursor or
  IME), `--log-file`, `--automation <file>` (`runtime/client/Automation.*`: `HttpServer` on `127.0.0.1:0`, a token from
  the file, requests executed on the main thread between frames, a screenshot after the frame). Package operations:
  `ClientAutomation.h` (me.netcode); me.ui registers `ui_status`, `ui_interact`, `ui_events`.
- `AudioEngine` starts muted when `ME_BACKGROUND=1` (the editor sets muting every frame anyway). OIDC in the background logs
  the login address instead of opening a browser.
- Decision on the automation channel: it is in every client build, but without `--automation` there is no socket or thread (one
  argument comparison at startup). The engine has no separate "development build" variant today; when one exists, the channel
  should move there only (open issues).

## 7b. Editors nobody uses any more

Assistants often leave an editor running in the background and forget it. It holds the project's lock, memory and graphics memory, blocks
`engine_rebuild`, and with play mode left on it draws `activeFps` frames per second for as long as the computer runs.

**Decision**: a background editor closes itself after 10 minutes without a request, or 3 minutes after every client has gone.
Looked at and not enough on their own:

- *Telling assistants to call `editor_quit`* (tool texts, instructions, prompt): done as well, but forgetting is the problem.
- *Closing with the process that started it* (the bridge): one editor serves several sessions, `Engine.Tools editor start` ends at once, and
  a session that forgot its editor often stays open for days.
- *Closing on disconnect only*: the same open sessions; and a client without a notification stream never tells that it is gone.

How it works:

- `UnusedEditor` (no dependencies, tested) counts the seconds between frames, at most 2 per frame, so neither a long import nor a sleeping
  computer counts as time without use. `EditorApp::updateUnused` feeds it. Only `--background` with the window hidden.
- Use is `McpServer::requests()`: tool calls, documents, prompts, a new connection. Pings and list requests are not: clients send them by
  themselves. Pending calls, builds, package installation and the shader warm-up hold the clock. Play mode does not.
- Bakes run inside packages. A package tells the editor with `LongWork` (`me/editor/LongWork.h`), an object outside the package ABI's virtual
  functions; its work is also a task in `editor_state` and for `editor_wait`.
- `McpServer::everyoneLeft()`: sessions ended (DELETE; the bridge sends it when its input closes) or their event stream ended, noticed within
  20 s by the keep-alive. A session that never opened a stream counts as present, so only the longer limit applies to it.
- The limits come from the user's own settings, not from the copy in the agent's folder, and are read again while it runs.
- Unsaved changes go through the recovery copies (scene, document windows, and now scripts of the code editor and the open cells of a
  streaming map), marked `unused`. If one cannot be kept, the editor stays open. The next background editor puts them back without a
  question when no file is newer; otherwise, and in the user's editor, it is the usual question. An assistant may never see that question: a
  copy it is about is set aside (`*.unanswered.json`), not overwritten.
- `editor_quit` refuses to close the user's editor (normal mode, or a background editor on screen) without `userAsked`, `engine_rebuild` refuses
  to discard its changes, and an assistant's click on File > Exit does nothing there.

Not covered: an editor started with a window (`editor.exe` without `--background`) looks the same as the user's.

## 8. Open issues

- **WebGPU without offscreen.** `WindowBackend::setOffscreen` exists only in the Vulkan backend. A game client on WebGPU with
  `--background` (stage 6) shows the window without activation instead of drawing offscreen. Proposal: a target texture
  in `me.graphics.webgpu` analogous to Vulkan (Dawn has `wgpu::Texture` with `RenderAttachment | CopySrc`).
- **A UI screenshot with a visible window** (`editor_screenshot`, stage 3) draws one offscreen frame at the window size;
  that frame does not reach the screen (the previous one stays there). Invisible to the user at 60 FPS.
- **"Rebuild Editor from Source"** waits for every `editor.exe` to close, because the build overwrites files that the
  agent's editor also holds. That is why `engine_rebuild` (and the button in Tools → Build Tools) refuses when another
  editor is running. Proposal for later: build into a separate directory and swap after closing.
- **The agent's user directory** gets a copy of the user's `settings.json` on first start (language, code
  editor); after that they drift apart. The window layout is always separate.
- **The frame limit without focus in normal mode** (Preferences > AI Assistants > Background mode) is an option, off
  by default: normal mode unchanged.
- **The automation channel in release builds.** Without the flag nothing listens, but the code is in every client. Proposal:
  a "development build" variant in Build Settings (like `--frame-capture` / the remote profiler) with the channel only there.
- **`select` in a built client** is two endpoint calls (opening the list, then the option), because the list's rectangle is
  known only once it is open; `build_client_ui` does this itself. In the editor `ui_interact` waits for the opening within one action.
- **Game view focus in a background editor**: after `play_start` the Game tab has ImGui focus (`gameFocused_`), so the game sees
  `HasFocus = true`; real events do not arrive at the hidden window anyway. The tools do not depend on it (the simulation
  bits).
- **The client log** without `--log-file` goes to a shared `client.log` in the build folder (two clients write to one
  file: the state from before this change). Clients started from a background editor get separate files.
- **Section boundaries in the widget tree** are a heuristic (ImGui does not know where a header's content ends without `TreePush`): an item
  drawn after the window's last section at the same id stack level gets it in its path (e.g. `Inspector/Camera/Add
  Component`). Actions work (the target is unambiguous); only the description is off. Proposal: `ui::endSection()` in places
  where a header's content ends.
- **Field values** come from the text the field drew (e.g. `0.000`, `-22.9°`): formatted, not the raw number.
  Raw component values come from the scene tools (`scene_get_entity`).
- **Lists with `ImGuiListClipper`** record only visible rows (the rest is not drawn): the agent scrolls (`scroll`).
- **A combo without an ImGui label** (`BeginCombo` does not report the label) gets it from text or from the property row.
- **Floating windows covering the target**: the action clicks the window on top; the reply says so (`hovered: false`,
  `mouseWasOver`). The agent can move it (`drag` of the title bar) or close it.
- **An A/B measurement of the normal-mode frame time** (before / after these changes, Release, the same scene) was not done: it needs
  a second full build of the older version. The argument for no regression is analytical (section 5); to be confirmed
  at the next editor performance measurement.
- Out of scope: recording UI macros/tests from the user's manual actions and replaying them as regression tests;
  an editor entirely without an SDL window; controlling other programs outside the engine.

## 9. Progress

| Stage | State |
|---|---|
| 0 | done |
| 1 | done: `--background`, offscreen, frame limit (measured in Debug: 7.9 FPS idle at a limit of 8, GPU 0.8 ms/frame), BelowNormal priority, `--eco`, `--gpu`, silence, window blocks, private clipboard, `editor_window` |
| 2 | done: `editor_start` in the bridge, `Engine.Tools editor start/list`, a per-project agent user directory, automatic port, instance files, project lock with the owner's PID and MCP address |
| 3 | done: `editor_state`, `editor_ui_tree`, `editor_screenshot` (whole UI / window, offscreen), `editor_wait`, `writeTo` |
| 4 | done: `editor_ui_action` (click, doubleClick, rightClick, hover with a tooltip, drag, scroll, type, key, select, setValue), user input filter, agent bar |
| 5 | done: `InputState::simulatedDevices`, `ClientHost::queueSimulated`, `play_pointer`, the pointer in `play_run.inputs`, `ui_interact` (click, toggle, setValue with correction, setText, select, focus, navigate), an error instead of a silent push-out at 8 actions |
| 6 | done: a server without a console with a log (`game_log`), client `--background --automation --log-file`, `build_client_status/input/ui/screenshot`, `game_build(background)`, `game_stop` |
| 7 | done: `--self-test agent` in `build.bat test` (12 checks through `McpServer::handleMessage`), measurements, MCP instructions and the `work_in_background` prompt, `Engine.Tools editor show/quit`, the documentation page "Working with an AI assistant in the background" |
