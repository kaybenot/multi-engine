# Code editor

The engine's editor has a built-in C# code editor. It opens `.cs` files on double-click in the Project panel, from the console (double-click an error) and after creating a script. It is fast and enough for most work on a game. For big changes you can open the file in VS Code at any time (the button on the editor's bar, or Edit → Preferences → Code editor), and completion and the analyzer work the same there.

## What it does

- **Completion** for the whole project: the engine's types and methods, your components and systems (also across projects: code in `Game.Shared` is visible in `Game.Server` right away, without building), keywords, overrides (`override` + space), the engine's templates (`component`, `serversystem`, `handler`, `query`, …).
- **Hover**: signature, the documentation's description, parameters, return value, example, and what the engine makes of the thing (a component and which fields are replicated, a message and its direction, a system and where it runs).
- **Parameter hints** for calls, `new` and attributes, with the current parameter's description.
- **Live errors**: the C# compiler, the engine's rules ([analyzer rules](rules.md)) and the .NET analyzers. Red squiggles are errors, yellow ones warnings, blue dots suggestions. Hover a squiggle for the message; F8 goes to the next problem.
- **Quick fixes** (Ctrl+.): add a missing `using`, fix a misspelled name, make a component `partial`.
- **Navigation**: go to definition (also into the engine's sources), find usages, rename across the project, highlight every occurrence of the name under the caret.
- **Formatting** of the document by the project's `.editorconfig`.

## Shortcuts

| Shortcut | Action |
|---|---|
| Ctrl+S / Ctrl+Shift+S | save / save all |
| Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z) | undo / redo |
| Ctrl+X / Ctrl+C / Ctrl+V | cut / copy / paste (without a selection: the whole line) |
| Ctrl+A | select all |
| Ctrl+D | duplicate the line (or the selection) |
| Shift+arrows, Ctrl+Shift+arrows | select by characters / words |
| double / triple click | select a word / a line |
| Alt+↑ / Alt+↓ | move the line |
| Ctrl+Shift+K | delete the line |
| Ctrl+/ | comment / uncomment |
| Tab / Shift+Tab | indent / unindent (also selections) |
| Ctrl+F / Ctrl+H | find / replace (F3, Shift+F3: next, previous) |
| Ctrl+G | go to line |
| Ctrl+Space | completion |
| Ctrl+Shift+Space | parameter hints |
| F12 / Ctrl+click | go to definition |
| Shift+F12 | find all usages |
| F2 | rename (across the project) |
| Ctrl+. | quick fixes |
| F1 | documentation of the name under the caret |
| F8 / Shift+F8 | next / previous problem |
| Ctrl+Shift+F | format the document |
| Ctrl+W | close the tab |
| Ctrl+Tab | next tab |
| Ctrl+mouse wheel | zoom the text |

## How it works

Completion and analysis come from the **engine's language server** (`bin/tools/Engine.Tools.dll lsp`). The editor starts it in the background when a project opens, so the project is already loaded when you open the first file. The server uses Roslyn, the very compiler that builds the scripts (from the installed .NET SDK), and loads the `Game.*` projects exactly as `dotnet build` sees them: with NuGet packages, settings and `.editorconfig` files. The code editor's bar shows the server's state. If the server cannot start, the bar says "C# server error" after a few tries; hover over it to see why (the Console has it too).

The server speaks the standard LSP protocol, so other editors can use it too (Neovim, Helix, Sublime): the command is `dotnet <engine>/bin/tools/Engine.Tools.dll lsp`, the root folder is the game project's folder.

**VS Code, Rider and Visual Studio** use their own C# servers, but the engine's rules work there just the same, because they are an analyzer included in every game project (`Engine.Generators.dll`). So do the descriptions in completion, as the engine ships its documentation file `Engine.Managed.xml`.

## The linter on the command line

The errors and warnings the editor shows, for the whole project (e.g. in CI):

```text
dotnet <engine>/bin/tools/Engine.Tools.dll lint D:\Games\MyGame
dotnet <engine>/bin/tools/Engine.Tools.dll lint D:\Games\MyGame --warnaserror
```

Exit code 1 means errors (or warnings, with `--warnaserror`).

## Rule settings

Change the severity of any rule (the engine's, the compiler's, .NET's) in an `.editorconfig` file in the project's folder or in `Scripts/`:

```text
[*.cs]
dotnet_diagnostic.ME107.severity = none       # fields in systems are intended here
dotnet_diagnostic.CA1822.severity = none
```
