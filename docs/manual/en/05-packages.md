# Packages

Multi Engine is a small **core** plus **packages**. The core only knows worlds, entities and components, events, assets, scenes, project settings and how to find, load and switch packages; everything else - networking, physics, rendering, C# scripting, the database, the editor's tools - is a package. Each package has its own page in these docs (see the [start page](../index.html#packages)) with what it needs, an example of using it, importable samples and its API.

## Switching packages on and off

Project Settings → **Packages** lists the engine's packages with a switch each; Tools → **Package Manager** shows the same packages with their details, dependencies, documentation and samples, plus packages installed into the project.

A package declares what it needs in its `package.json`, e.g. Physics needs Netcode. Switching a package on switches on what it needs; a package another one needs stays on (the Package Manager says why). Version ranges are checked when the project opens.

Each package also says **where it runs**: on the game server, the game client and/or in the editor. A game build contains only the packages of each side: the dedicated server has no renderer, the client no database, and editor-only packages (Shader Graph, Model import, Modeler, Version control) are in no build at all.

## Packages of a project

A project can have its own packages in `Packages/<id>/`: installed from git, a folder or a registry (Package Manager → **+ Add**), or simply a folder you made. The same `package.json` describes them:

```text
Packages/com.mystudio.inventory/
  package.json                 id, version, dependencies, where it runs
  Scripts/Shared|Server|Client C# compiled with the game
  Native/CMakeLists.txt        C++ built by the editor against the engine's SDK (optional)
  Plugins/windows-x64/         prebuilt native libraries (optional, instead of Native/)
  Plugins/Managed/             prebuilt C# assemblies listed in "managed" (optional)
  Documentation~/en|pl/        this package's pages (index.md first)
  Samples~/<Sample>/           examples to import (Package Manager → Samples → Import)
```

```json
{
  "id": "com.mystudio.inventory",
  "displayName": "Inventory",
  "version": "1.2.0",
  "engine": "0.4.0",
  "category": "Gameplay",
  "description": "Items, stacks and containers, replicated to their owners.",
  "dependencies": { "me.netcode": "^0.4.0", "me.database": "^0.4.0" },
  "contexts": ["server", "client", "editor"],
  "native": ["runtime"],
  "managed": ["MyStudio.Inventory"],
  "samples": [ { "displayName": "Chest", "description": "A chest players can open.", "path": "Samples~/Chest" } ]
}
```

Version ranges: `^1.2.0` (same major version), `~1.2.0` (same minor), `>=1.0.0`, `=1.2.3`, `*`.

## Adding to a compiled engine, without its source

Yes - that is what packages are for. An engine you received compiled (the editor, the executables and its **SDK**: headers, import libraries and CMake files) accepts new packages without being rebuilt:

- **C# only**: put the scripts in `Packages/<id>/Scripts/...` (they compile with the game), or ship a built assembly in `Plugins/Managed/` and list it in `"managed"`. Nothing else is needed.
- **C++**: write `Native/CMakeLists.txt` with `find_package(MultiEngine)` and `me_add_package(...)`. The editor builds it for you (Package Manager → **Build**, and by itself when the project opens with changed sources) into `Library/PackageBuilds/<id>`, and loads `<id>.dll` / `<id>.editor.dll`. A package built for the first time is loaded at once; one whose library is already in use is built next to it and loaded when the editor starts again (a loaded library is never replaced). **Tools → Build Tools** shows whether the compiler, CMake and the engine's SDK are found on this computer, builds the changed packages and, in a source checkout, rebuilds the engine itself and restarts the editor (AI assistants: `build_environment`, `packages_build`, `engine_rebuild`). Or build it yourself and ship only the libraries in `Plugins/windows-x64/` - then the package needs no compiler on the user's machine either.

```cmake
# Packages/com.mystudio.inventory/Native/CMakeLists.txt
cmake_minimum_required(VERSION 3.20)
project(Inventory CXX)
find_package(MultiEngine REQUIRED)       # the engine's SDK
me_add_package(
    TARGET inventory
    SOURCES src/InventoryPackage.cpp
    RUNTIME_FACTORY createInventoryPackage)   # reads ../package.json: name, dependencies, entry point
```

The runtime library exposes one object derived from `me::Package` (components, settings) and may derive from other packages' interfaces, e.g. `me::NetcodeHooks` to hear about server and client worlds. An editor library (`EDITOR_FACTORY`) derives from `me::editor::EditorPackage`: menus, windows, inspector widgets, scene-view drawing, settings pages, asset importers. The engine checks the package ABI version when it loads a library, so a package built for another engine version is refused with a clear message instead of crashing.

Packages build with the same compiler as the engine (on Windows: Visual Studio 2022 or its Build Tools) and the same configuration (Debug / Release).

## Documentation and samples of a package

Write `Documentation~/en/index.md` (and `pl/index.md`): a title, what the package is for, and a **Usage example** section with code. Further `.md` files become further pages; link API types as `[Text](api:TypeName)`, other packages as `[Text](package:me.physics)`. The docs site adds the package's facts (dependencies, where it runs, libraries), its samples and its C# API by itself.

A sample is a folder under `Samples~` listed in `"samples"`. Importing copies it into `Assets/Samples/<package>/<sample>`, where the user may change it; C# in its `Scripts/Shared|Server|Client` folders compiles with the game.

## Tools for AI assistants

A package's editor part can add tools that AI assistants connected to the editor through MCP use (`EditorPackage::registerTools`). A package's and the game's C# does it with the `[EditorTool]` attribute. Details and examples: [AI assistants (MCP)](ai-assistants.md).
