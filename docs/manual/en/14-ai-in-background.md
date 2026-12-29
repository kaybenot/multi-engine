# Working with an AI assistant in the background

An AI assistant (Claude Code, Claude Desktop, Cursor…) can work on the project and test it while you do something else on the computer, even play a full-screen game. The assistant's editor then runs **in the background**: no window, no focus taken, no sound, a limited frame rate and a lower process priority. The assistant does not look at your desktop or move your mouse: it gets the editor's state and UI as data (JSON) and clicks and types through the editor's virtual mouse and keyboard. It takes screenshots only when the look itself matters.

Technical notes: `docs/design/agent-mode.md` in the engine repository.

## Starting it

The simplest way is the MCP bridge (`Engine.Tools mcp`, set up as described in [AI assistants (MCP)](ai-assistants.md)). When no editor runs, the bridge still answers and offers the tool **`editor_start`** with a project folder: it starts an editor in the background, waits until the project is open and connects the session to it. An editor that already has the project open (yours, for example) is used as it is instead of starting a second one.

From the command line:

```text
dotnet <engine>/bin/tools/Engine.Tools.dll editor start --project D:\Games\MyGame   editor in the background, prints its PID and MCP address
dotnet <engine>/bin/tools/Engine.Tools.dll editor list                             the running editors
dotnet <engine>/bin/tools/Engine.Tools.dll editor show --project D:\Games\MyGame    the editor's window on screen, in front
dotnet <engine>/bin/tools/Engine.Tools.dll editor quit --project D:\Games\MyGame    closes it (--discard: without saving; --user-asked: also one on your screen)
```

or directly: `editor.exe --project <folder> --background [--background-size 1920x1080] [--background-fps 30:8] [--background-quit 10:3] [--eco] [--gpu=integrated]`.

The bridge picks the editor by project (`Engine.Tools mcp --project <folder>`, or the project of `editor_start`); without a project it talks to your editor, and when there is none, to the newest running one.

## What happens to an editor in the background

| | |
|---|---|
| Window | hidden; it never takes the focus. A full-screen game stays in front. |
| Drawing | offscreen, at a fixed size (1920×1080 by default), so screenshots and every tool work |
| Frames | 30 per second while something happens (play mode, builds, tool calls), 8 while idle; change it in **Window → AI Assistants → Background mode** or with `--background-fps` |
| CPU | below-normal priority, inherited by script builds, shader compiles and game processes; `--eco` adds Windows 11's efficiency mode (EcoQoS: slower, but almost unnoticeable for you) |
| Graphics card | `--gpu=integrated` draws on the graphics built into the CPU when the computer has two |
| Sound | off (play mode and previews); the assistant can turn it on (`editor_window muted = false`) |
| Windows of the OS | none: native file dialogs, the browser, Explorer and the external code editor do not open — the assistant is told what was skipped and which tool to use instead; no error message boxes (a crash report goes only to a file) |
| Clipboard | the editor in the background has a clipboard of its own: the assistant's copy and paste never overwrite yours |
| Settings | a settings and window-layout folder of its own per project (`%APPDATA%\MultiEngine\Editor\agent\...`); your layout and preferences stay untouched |

**One editor per project**: an open project is locked (`Library/editor.lock`). A second editor is told who has it open (process id, whether it runs in the background, its MCP address) — two editors never write to the same project at once.

## When the assistant forgets it

An editor in the background closes itself when nobody uses it any more:

- after **10 minutes** without a tool call from an assistant, or
- **3 minutes** after the last assistant disconnected (its program was closed, or its session ended).

Change both times in your own editor under **Window → AI Assistants → Background mode**; 0 means never. For one editor: `--background-quit 60:5` (`editor start --quit-after 60:5`).

- **Play mode does not keep it open**: a game that was left running is what costs the most. A running tool call, a build, a bake (lightmaps, light probes, reflection probes, navigation, acoustics) and the installation of a package do.
- **Unsaved changes are kept**, not saved: the files stay as they are. The next editor in the background that opens the project has the changes back, still unsaved, and tells the assistant (`restoredUnsaved` in `project_info`). When you open the project yourself, or a file changed meanwhile, the editor asks. An editor whose changes cannot be kept (a new graph without a file yet) stays open.
- **Your own editor never closes itself**, and neither does an assistant's editor while its window is on screen. An assistant can work in the editor you have open, but it can close it only when it states that you asked for it.

The engine cannot tell an editor that an assistant started as an ordinary window from yours: such an editor stays open.

## What the assistant can do

| Goal | Tools |
|---|---|
| see the editor's state | `editor_state`: windows and tabs, open dialogs with their text and buttons (e.g. "Unsaved changes"), running tasks with progress, the last warnings and errors, new errors since the previous call |
| see a window's UI | `editor_ui_tree`: buttons, fields with their values, check boxes, combos, tree nodes, tabs, menus — each with a path (`Inspector/Transform/Position[1]`), type, rectangle and state |
| click and type | `editor_ui_action`: `click`, `doubleClick`, `rightClick`, `hover` (with the tooltip), `drag`, `scroll`, `type`, `key` (`Ctrl+S`), `select` (a combo's option or a menu item), `setValue`; answers what changed (value, windows opened or closed, a dialog's question, new errors) |
| wait | `editor_wait`: until tasks are done, a dialog appears or closes, a log line shows up, N frames passed |
| judge the look | `editor_screenshot` (the whole UI or one window), `view_screenshot` (Scene / Game view) |
| the editor's window | `editor_window`: status, show (without taking the focus), hide, frame limits, sound |
| test the game in the editor | `play_run` (a scenario of actions and mouse steps), `play_input`, `play_pointer` (the mouse in the Game view: clicks into the world, drags, the wheel), `ui_interact` (a button, toggle, slider, text field or dropdown of the game's UI by name) |
| test the built game | `game_build` with `run` and `background`: the server without a console window, the clients hidden and silent; `build_client_status`, `build_client_input`, `build_client_ui`, `build_client_screenshot`, `game_log`, `game_stop` |

Simulated input in play mode takes the player's path: input actions, `Input.MousePosition` in C# and the game's UI (the events `UiClicked`, `UiValueChanged`, `on` actions) see it without the window's focus. Tools with `writeTo` also write their result as JSON into `Library/Automation/` of the project — for reports and before / after comparisons.

## Taking the editor over

- `Engine.Tools editor show --project <folder>` (or asking the assistant for `editor_window show`) brings the editor's window up. From then on you can use it as usual.
- While the window is visible and the assistant clicks, a bar **"An AI assistant is using the editor"** with a **Stop** button is at the top. Your own click or key in the editor's window always wins: the assistant's action ends with the error "the user is using the editor", and the mouse and keyboard are yours.
- `Engine.Tools editor quit` closes the assistant's editor (scene changes are saved; `--discard` drops them).

## Limits

- The widget tree covers what is drawn: a tab behind another one has no widgets (`editor_focus_window` brings it to the front), long lists show only their visible rows (the assistant scrolls).
- Field values are the text a field shows (e.g. `-22.9°`); exact numbers come from the scene tools.
- A built client draws offscreen only with Vulkan graphics; with WebGPU its window shows without taking the focus.
- After a change of the engine the assistant calls `engine_rebuild`: the editor closes, `build.bat` runs (in the editor's own configuration unless another is asked for) and the editor starts again with the project, in the background as before. `project_info` of the editor that came back has `engineRebuild`: whether the build passed, and the compiler's errors when it did not (then it is the previous build that runs). It is refused while another editor of the same engine runs: the build overwrites files that editor keeps open.
