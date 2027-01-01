# Introduction

> **New to the engine?** Start with the [tutorials](start.md): in five short parts you build a small multiplayer game, from an empty project to a build.

The Multi Engine documentation has these parts:

- **[Tutorials](start.md)**: your first game, step by step. The best place to begin.
- **The manual** (this section): how to write a game. Start with [C# scripting](scripting.md), then [input and cameras](input-and-cameras.md) (input actions, cameras as entities, the Scene and Game views), the [code editor](code-editor.md), [saving data](data.md) (database, player settings), [single- and multiplayer games](single-and-multiplayer.md) (the local server, a start menu, pause, saved games in slots), [a game server in Docker](server-in-docker.md) (hosting it on Linux), [from a click to a point in the world](click-to-world.md) (cursor → camera ray → a point on the navigation mesh → a unit's destination), [the editor](editor.md) (hierarchy folders, typed asset fields, the project's layout, themes, editor extensions in C#) and [supported hardware and graphics tiers](graphics-hardware.md) (Vulkan and WebGPU, the Full and Compat tiers, testing) and [shadows and global illumination](shadows-and-gi.md) (cascades, contact shadows, light from probes, costs, common problems), [loading screens and heavy work](loading-screens.md) (the game's own loading screen, work in pieces, moving a player behind it, loading ahead), [the engine's logo in your game](engine-logo.md) (what the license asks for: the start screen, or the logo in the menu), [giving the game to players](giving-the-game-to-players.md) (what is in a build, what a player's computer needs, when the game does not start), [decals](decals.md) (dirt, cracks and marks on surfaces), [upscaling and frame generation](upscaling.md) (DLSS, FSR, XeSS) and [finding performance and rendering problems](performance.md) (the in-game statistics and overlay, the Profiler, the Frame Debugger, making a renderer feature readable in it) and [What the source, the target and a watcher see](source-target-watcher.md) (fast interactions over the network: who saw what and when, who judges).
- **[Packages](../index.html#packages)**: the engine is a small core plus packages (networking, physics, rendering, the database, editor tools...). Every package has its own pages: what it does, what it needs, a usage example, samples to import and its API. [How packages work](packages.md), including adding your own to a compiled engine.
- **[The API reference](../api/index.html)**: every type and member of the engine's C# API, with descriptions, parameters and examples. It is generated from the `///` comments of the engine's code by every build (`build.bat`), so it always matches the version you use.
- **[AI assistants (MCP)](ai-assistants.md)**: Claude, Cursor or VS Code connected to the editor work on the scene, scripts and play mode through the tools of the editor and the packages. [Working with an AI assistant in the background](ai-in-background.md): an editor without a window, focus or sound while you do something else.
- **[The analyzer rules](rules.md)**: mistakes the engine finds while you type (ME001…ME110), and why they are mistakes.

The full tour of the engine (building, the editor, networking, physics, packages) is the [engine guide](engine.md).

## Help while you type

In the engine's code editor (and in VS Code, Rider or Visual Studio):

| You want | Do |
|---|---|
| to see what a function does | hover the name: description, parameters, example |
| the full documentation page | **F1** on the name (engine type → these docs, .NET type → Microsoft Learn, C# keyword → the language reference) |
| completion | type, or **Ctrl+Space** |
| the parameters of a call | type `(`, or **Ctrl+Shift+Space** |
| to go to the definition | **F12** or Ctrl+click (works for the engine's code too) |
| to fix an error | **Ctrl+.** on the squiggle (e.g. a missing `using`) |

On the documentation pages **Ctrl+K** or `/` opens the search: type part of a name, e.g. `world get` or `sync`.

## Reading the API pages

A type's page starts with its declaration (as in code), its description and examples. Components get a **Replication** table: which fields reach clients, and how. Then come the member tables (constructors, properties, fields, methods) and each member's details: signature, parameters, return value, exceptions, remarks, examples. The **source** link opens the engine file at the declaration.

Types in the *Engine internals* group serve the engine itself (the C++ ↔ C# bridge, hot reload). Games don't use them.
