# AI assistants (MCP)

The editor has a built-in **MCP** (Model Context Protocol) server. With it an AI assistant, such as Claude Code, Claude Desktop, Cursor or VS Code, connects to the open editor and works with the engine the way you do. It can look at and change the scene, add components, write and compile C# scripts, start play mode and check what happens on the server, take a picture of the scene view, build the game and read the documentation.

The server runs from the moment the editor starts, also in the project hub (the assistant can open a project), and listens on this computer only: `http://127.0.0.1:47100/mcp`.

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
| Project | `project_info` (start here), `project_list_recent`, `project_open`, `packages_list`, `packages_set_enabled`, `project_settings_get` / `_set` |
| Scene | `scene_list_entities`, `scene_get_entity`, `scene_create_entity`, `scene_update_entity`, `scene_delete_entities`, `scene_duplicate_entity`, `scene_select`, `scene_save`, `scene_open`, `scene_new`, `scene_undo`, `components_list`, `prefab_create` |
| Files and assets | `assets_list`, `assets_refresh`, `files_list`, `file_read`, `file_write`, `file_delete` (to the recycle bin), `file_move` (asset ids are kept) |
| C# scripts | `scripts_create` (from the templates), `scripts_build` (waits and returns the errors with file and line), `csharp_api_search` (the engine's API reference) |
| Play mode | `play_start`, `play_stop`, `play_status`, `play_control` (pause, step, speed, which world is shown); the world `server` / `client0` in the scene tools |
| View and diagnostics | `view_screenshot` (PNG of the scene view), `view_camera`, `console_read` |
| Build | `game_build` (optionally starting the server and clients), `game_stop` |
| Documentation | `docs_list`, `docs_read` (this manual and the package pages); the same pages are MCP resources too (`multi-engine://docs/...`) |

Packages add their own tools with a prefix: `git_*` (status, diff, history, commit, push, pull), `db_*` (tables, rows, read-only queries, SQL commands), `physics_*` (collider and body sized from the model in one call), `profiler_record` (a few seconds of recording as a summary), `shadergraph_*` and `material_create`, `model_import` (scale and size of a model). A switched-off package takes its tools with it, and the assistant is told that the list changed.

Every scene change made by a tool is one undo step (Ctrl+Z in the editor, or `scene_undo`). The status bar briefly shows "AI: tool_name" while an assistant uses something. Clicking it opens the AI window.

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
- AI window → **Activity** shows what the assistant called and what came back.
