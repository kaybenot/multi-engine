# AI assistants (MCP)

The editor has a built-in **MCP** (Model Context Protocol) server. With it an AI assistant, such as Claude Code, Claude Desktop, Cursor or VS Code, connects to the open editor and works with the engine the way you do. It can look at and change the scene, add components, write and compile C# scripts, start play mode and check what happens on the server, take a picture of the scene view, build the game and read the documentation.

The server runs from the moment the editor starts, also with no project open (the assistant can open one), and listens on this computer only: `http://127.0.0.1:47100/mcp`.

## Connecting

**Window → AI Assistants (MCP)**, tab **Connect**, has ready commands and configurations to copy.

**Claude Code** (once, in any folder):

```text
claude mcp add --transport http multi-engine http://127.0.0.1:47100/mcp
```

The **Write .mcp.json into the project** button saves this configuration in the game project. Claude Code started in the game's folder then finds the editor by itself.

**Claude Desktop** and other programs that start a server themselves (stdio): in `claude_desktop_config.json` (Settings → Developer → Edit Config):

```json
{
  "mcpServers": {
    "multi-engine": {
      "command": "D:\\multi-engine\\bin\\tools\\Engine.Tools.exe",
      "args": ["mcp"]
    }
  }
}
```

`Engine.Tools mcp` is a bridge: it forwards messages to the running editor (it finds the port in `%APPDATA%\MultiEngine\Editor\mcp.json`). While the editor is closed it answers "the editor is not running" and announces the tools once the editor starts, so Claude Desktop needs no restart.

**Cursor** (`.cursor/mcp.json`) and **VS Code** (`.vscode/mcp.json`) connect over HTTP. Their configurations are in the Connect tab too.

## What the assistant can do

The assistant gets the list of tools with their descriptions. The editor's tools:

| Area | Tools |
|---|---|
| Project | `project_info` (start here), `engine_updates` (releases of the engine newer than this one: what changed in each, what the newest needs, how to update; `project_info` has `engineUpdate` when there is one, so the assistant can tell you when an update is worth it - it never updates by itself), `project_list_recent`, `project_open`, `project_create` (a new project from the template, like File → New Project, with [starting settings](editor.md) that fit the kind of game, optionally with a git repository), `engine_features` (what the engine can do and what of it this project uses, [below](#what-the-engine-can-do)), `packages_list`, `packages_set_enabled`, `packages_import_sample` (a package sample into `Assets/Samples`), `packages_build` (C++ of the project's packages: waits and returns the compiler's errors), `build_environment` (is the compiler there, the editor's own build: Debug or Release, the last engine rebuild), `engine_rebuild` (after a change of the engine: the editor closes, the engine is built and the editor comes back with the project; `project_info` then says how the build went), `map_cells` (cells of an open-world map: adding a scene, editing, building HLODs), `scene_convert_to_foliage` (entities with the same model as foliage), `project_settings_get` / `_set` |
| Scene | `scene_list_entities`, `scene_get_entity`, `scene_create_entity`, `scene_update_entity`, `scene_create_entities` / `scene_update_entities` (many at once), `scene_delete_entities`, `scene_duplicate_entity` (also many copies), `scene_select`, `scene_save`, `scene_open`, `scene_new`, `scene_undo`, `components_list`, `prefab_create`, `prefab_update_instances` |
| Files and assets | `assets_list`, `assets_refresh`, `files_list`, `files_search` (text in files), `file_read`, `file_write`, `file_edit` (only the changed parts), `file_delete` (to the recycle bin), `file_move` (asset ids are kept) |
| C# scripts | `scripts_create` (from the templates), `csharp_check` (errors and the engine's rules in a second, without building), `csharp_outline` (types and members with line numbers), `csharp_find` (where something is declared and used), `scripts_build` (waits and returns the errors with file and line), `api_overview` (a map of the API of the project's packages, one line per type), `csharp_api_search` (a type with its members and examples, or a search; only the project's packages, the others on request and marked) |
| Play mode | `play_run` (runs play mode for a while and reports errors, log and what changed; with `inputs` it plays the player from a timed sequence), `play_input` (presses, holds or releases an input action or sets an axis for a chosen client), `play_start` (with `latencyMs`, `jitterMs`, `lossPercent`: the simulated network), `play_stop`, `play_status`, `play_control` (pause, step, speed, the simulated network, which world is shown, `instance`: which map instance `server` is); the world `server` / `client0` in the scene tools |
| View and diagnostics | `view_screenshot` (PNG of the Scene or Game view), `view_camera`, `console_read` |
| The editor as data | `editor_state` (windows, dialogs with their text and buttons, tasks, new errors), `editor_ui_tree` (a window's widgets with paths), `editor_ui_action` (click, type, keys, choose, set a value — with a virtual mouse and keyboard, without the window's focus), `editor_wait`, `editor_screenshot`, `editor_window` ([Working with an AI assistant in the background](ai-in-background.md)) |
| Input in play mode | `play_pointer` (the mouse in the Game view), `ui_interact` (an element of the game's UI by name), `pointer` steps in `play_run.inputs` |
| Build | `game_build` (optionally starting the server and clients, `background`: without windows), `game_stop`, `game_log`, `build_client_status` / `_input` / `_ui` / `_screenshot` (clients of the built game started in the background) |
| Server | `list_instances`, `transfer_player`, `create_instance`, `close_instance`: the map instances of play mode, or of a dedicated server the Instances window is connected to ([Servers](08-editor.md#servers-maps-and-instances)) |
| Accounts | `list_sessions`, `ban_account`, `unban_account`, `list_bans`: who plays as which account and the bans of the same server (package me.auth) |
| Documentation | `docs_list`, `docs_read` (this manual and the package pages); the same pages are MCP resources too (`multi-engine://docs/...`) |

Packages add their own tools with a prefix: `git_*` (status, diff, history, commit, push, pull), `db_*` (tables, rows, read-only queries, SQL commands), `physics_*` (collider and body sized from the model in one call), `profiler_record` (a few seconds of recording as a summary), `shadergraph_*` and `material_create`, `model_import` (scale and size of a model), `modeler_*` (graybox shapes, editing their faces, booleans, editable copies of imported models). A switched-off package takes its tools with it, and the assistant is told that the list changed.

## Fewer tokens, fewer mistakes

The tools are made so that an assistant needs few calls and reads little:

- **Results are compact JSON** (no indentation; lists of objects one per line), build messages without the project's folder, repeated log lines collapsed.
- **Look before reading**: `csharp_outline` shows a file's members with their lines, `csharp_find` the declaration and uses of a type or member, `files_search` any text. The assistant then reads only the lines it needs (`file_read` with `startLine` / `maxLines`).
- **Change only what changes**: `file_edit` replaces exact pieces of text (all or nothing) instead of sending the whole file again.
- **Check without building**: `csharp_check` asks the code editor's C# language server (Roslyn) for the compiler's errors and the engine's rules (ME...) of every script in about a second. `scripts_build` is only needed to load the code.
- **Many at once**: `scene_create_entities`, `scene_update_entities` and `scene_duplicate_entity` with `positions` change many entities in one call and one undo step; one wrong value changes nothing.
- **Test in one call**: `play_run` starts play mode (building the scripts if needed), runs it for some seconds or until a condition (a log line, a component appearing, the first error) and answers with the errors, warnings, the last log lines, the entity counts of every world and the server components that appeared or disappeared.
- **Playing the player**: `play_input` presses, holds and releases input actions (`Player/Jump` or just `Jump`) or sets an axis / stick value for a chosen client, as if the player did it (the Game view needs no focus). `play_run` with a list of `inputs` (`at` in seconds + the same fields) plays a whole scenario, e.g. walking to a door and holding Interact, and releases everything at the end. The engine merges this input with the devices in `ClientHost::simulateAction` (`InputState.simulated`), so game code cannot tell it from a keyboard.
- **The project explains itself**: new projects contain `AGENTS.md` (the engine's rules, the folders, how to use the tools, how the game starts and saves for its game type, the settings it started with) and `CLAUDE.md` (which includes it for Claude Code). Assistants read them when they start, so they ask and search less. For an older project: **Write AGENTS.md and CLAUDE.md** in the Connect tab. Add your own notes about the game in the "This project" section.
- **AGENTS.md keeps itself up to date**: the part between the markers `<!-- multi-engine:generated:begin -->` and `<!-- multi-engine:generated:end -->` is written by the editor when the project opens, when packages change and when the game type changes: the engine's version, the game type and start mode, the enabled packages (what they are for and the ids of their documentation pages), where the API map is and how to look up the API without the editor, and the rule: do not guess the engine's API, check it before using it. Everything outside the markers stays as it is. An older file without the markers gets the section at its end, nothing is removed, and the file is written only when something changed.
- **The API map as a file**: `Library/AI/api-overview.md` is the same as `api_overview`: one line per public type of the packages the project uses, grouped by package and namespace (a few thousand tokens). The editor refreshes it when the project opens, when packages change and after an engine update. `Library/` is not in git.
- **Ready-made prompts**: the server offers MCP prompts, which Claude Code shows as commands: `/mcp__multi-engine__new_feature` (a feature from plan to test), `fix_errors`, `review_scene`, `test_play`. They are Markdown files in `templates/prompts` of the engine: add your own the same way (a `---` header with `title:`, `description:` and `arg name: description (required)` lines, then the text with `{{name}}`).

Every scene change made by a tool is one undo step named after the tool (Ctrl+Z in the editor, or `scene_undo`); files written, edited, moved or deleted by `file_write`, `file_edit`, `file_move` and `file_delete` are undo steps of the Project window (Ctrl+Z there, or `scene_undo` with `history` "files"; a deleted file waits in the project's trash until the project closes). The status bar briefly shows "AI: tool_name" while an assistant uses something. Clicking it opens the AI window.

## What the engine can do

An assistant uses what it knows of. `engine_features` lists the engine's features with what each is for, when it makes sense and roughly what it costs, and their state in the open project:

- **on** or **off**, worked out from the settings, the scenes and prefabs, the volume profiles scenes use and the C# scripts. When something is set up but a setting stands against it, `why` names the setting.
- **unavailable**: something is missing on this computer. `needs` says what: the libraries of a graphics card maker that nobody downloaded, a graphics card with ray tracing.
- **playerCanChoose**: whether the game's C# offers it to the player, for a graphics menu.

With `ids` it also gives the settings with their values, the parameters of volume effects, the components, the C# and the documentation pages. The assistant is told to look at the list when it sets up how a game looks or performs, and that it may leave out what the game does not need. You can ask for it too: *"Look at engine_features and tell me what would suit this game."*

Settings of a quality level are changed by its name: `project_settings_set` with section `Rendering` and `{"qualityLevels": {"High": {"antiAliasing": "msaa4"}}}` (`"*"`: every level) keeps the other levels and settings.

## Working in the background

The assistant can work while you do something else: the bridge's tool `editor_start` (`Engine.Tools mcp`) starts an editor without a window, without taking the focus and without sound; the assistant reads the editor's state and UI as data and uses it with a virtual mouse. An editor the assistant forgets closes itself. If you have the project open, the assistant works in your editor instead, and leaves it open. Details, taking the editor over and the limits: [Working with an AI assistant in the background](ai-in-background.md).

## Without the editor

An assistant can read the engine's API and documentation also while the editor is not running, e.g. in a compiled engine without its sources. `Engine.Tools` (in the engine's `bin/tools`) reads the XML documentation files next to the assemblies (`bin/managed`) and the Markdown pages. The editor's MCP tools run the same commands, so the answers are the same:

```text
dotnet <engine>/bin/tools/Engine.Tools.dll api World                  a type with its members and examples
dotnet <engine>/bin/tools/Engine.Tools.dll api "save slot"            members matching the words (--all: disabled packages too)
dotnet <engine>/bin/tools/Engine.Tools.dll api-overview [me.physics]  the API map (all, or a package / namespace)
dotnet <engine>/bin/tools/Engine.Tools.dll docs list                  the documentation pages (--language pl)
dotnet <engine>/bin/tools/Engine.Tools.dll docs read manual/02-scripting
```

Run in the project folder they take its packages (`ProjectSettings/Packages.json`) and the engine folder from `Library/Engine.props` (`MultiEngineDir`, written by the editor). Without a project (or with `--project`, `--engine`) they work on the given folders. The project's `AGENTS.md` has these instructions in its generated section.

## Safety and control

- The server accepts connections from this computer only (127.0.0.1). It also refuses web pages that try to reach it from a browser (it checks the `Origin` and `Host` headers).
- **Read-only** in the AI window: the assistant sees everything but only gets tools that change nothing.
- **Tools** tab: every tool can be switched off. Tools are marked *[read]*, *[changes]* or *[changes/deletes]*. MCP clients (e.g. Claude Code) ask before using tools that change things.
- **Activity** tab: every call with its time, client, arguments, duration and result. **Clients** shows the connected programs.
- `file_write` and `file_delete` work only inside the project folder, never in `Library/`, `Builds/` or `.git/`. Deleting moves to the recycle bin.
- The settings (enabled, port, read-only, switched-off tools) are the user's editor settings, not the project's.

## Tools of your own package (C++)

A package adds tools in its editor part, in `EditorPackage::registerTools`. It does not need the MCP server for that: the tool registry (`me/editor/EditorTools.h`) knows nothing about MCP, and the package depends on no other package. The tools go away when the project switches the package off.

```cpp
void registerTools(ToolRegistry& tools) override {
    tools.add({
        .name = "inventory_give",
        .title = "Give item",
        .description = "Gives an item to a player's inventory in play mode (server). Returns the new stack size.",
        .input = ToolSchema()
                     .integer("player", "Entity id of the player", true)
                     .string("item", "Item id, e.g. 'potion_small'", true)
                     .integer("count", "How many (default 1)"),
        .handler = [this](const ToolArgs& args, ToolCall&) {
            if (!context_->playSession()) throw ToolError("Start play mode first (play_start).");
            int stack = give(args.integer("player"), args.string("item"), args.integer("count", 1));
            return ToolResult::json({{"stack", stack}});
        },
    });
}
```

- Handlers run on the editor's main thread, between frames, so they can use everything in `EditorContext`. Slow work (network, database, git) sets `.thread = ToolThread::Worker`.
- A tool that needs a few frames or waits for something (a build, a recording) calls `call.defer()` and answers later with `reply.finish(...)`. Set `timeoutSeconds` then.
- `readOnly = true` for tools that change nothing, `destructive = true` for tools that delete or overwrite work.
- Write the description for an AI that does not know the engine: what it does, units, what it returns, when to use it. Report errors with `ToolError("what is wrong and how to fix it")`.

## Tools in C# (the game and C# packages)

A public static method with `[EditorTool]` in the game's scripts or in a package's assembly becomes a tool after every script build:

```csharp
using MultiEngine;
using MultiEngine.Editor;

public static class DebugTools
{
    [EditorTool("game_spawn_wave", "Spawns a wave of goblins around the player start (play mode).", World = ToolWorld.Server)]
    public static string SpawnWave([ToolParameter("How many goblins")] int count = 5)
    {
        var waves = CurrentWorld.Service<WaveState>();
        waves.Spawn(count);
        return $"Spawned {count} goblins.";
    }
}
```

The parameters become the tool's arguments. Supported types are `string`, numbers, `bool`, enums, `EntityId`, `Vector3` (`[x, y, z]`) and arrays of these. Parameters with a default value are optional. `World = ToolWorld.Server` runs the method in the play mode server world (`CurrentWorld` works there), `ToolWorld.Client` in a client world. A returned `string` reaches the assistant as text, any other object as JSON. An exception becomes an error with its message.

## Troubleshooting

- **Port in use**: the editor takes the next free one and says so in the console. You can set the port in the AI window. The configurations in the Connect tab use the current port.
- **Claude Code does not see the tools**: `/mcp` in Claude Code shows the connection state. The editor has to be running.
- **No game tools from `[EditorTool]`**: the scripts have to compile (`scripts_build` shows the errors).
- **`csharp_check` / `csharp_outline` / `csharp_find` answer "not running"**: they use the code editor's C# language server, which has to be on (Edit → Preferences) and built (`build.bat`). It needs a few seconds after a project opens.
- AI window → **Activity** shows what the assistant called and what came back.
