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
  Documentation~/en/           this package's pages (index.md first)
  Samples~/<Sample>/           examples to import (Package Manager → Samples → Import)
  features.json                what it can do, for AI assistants (optional)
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

### What an AI assistant learns about it

The tool `engine_features` ([AI assistants](ai-assistants.md)) shows a package by the first sentence of its description, on or off. A package with more to choose from describes it in `features.json`:

```json
{
  "features": [
    {
      "id": "chests",
      "name": "Chests",
      "area": "Gameplay",
      "what": "Containers players open, with a list of what is in them.",
      "when": "Games with loot.",
      "cost": "None until opened.",
      "components": ["Chest"],
      "code": ["Chests.Open"],
      "docs": ["packages/com.mystudio.inventory/index"]
    }
  ],
  "notFeatures": ["ChestState"]
}
```

`what`, `when` and `cost` are short sentences: an assistant reads all of them at once. The other keys say how the editor finds out whether a project uses the feature:

| Key | |
|---|---|
| `on` | settings and the values with which it is on: `{"Player.hdr": true}`, one of several `{"quality.antiAliasing": ["msaa2", "msaa4"]}`, any other `{"Player.frameRateLimit": {"not": 0}}`. `quality.` is the project's default quality level |
| `components` | engine components in scenes and prefabs, without `MultiEngine.`; `PointLight.cookie`: with that field set |
| `effects` | volume effects: `ssgi`; `fog.volumetric`: with that switch on |
| `code`, `files` | C# that uses it; the ends of file names in `Assets/` |
| `playerOption` | C# with which a graphics menu offers it |
| `choice` | a setting whose value is always shown |
| `settings`, `docs` | all there is to set, and the pages to read |
| `gpu`, `upscaler` | `rayTracing` or `surfaceCache`: what the graphics card must have; the id of an upscaler |

In the engine's own packages a test (`editor_tools_tests`) checks these files: a new setting of Player or Rendering, a new volume effect or a new component of a package with a `features.json` belongs to a feature, or into `notFeatures` when it is none.

### What it adds to a game build

An assembly of the package can put files next to a built game: its [ManagedPackage](api:ManagedPackage) answers the request `build.side`, which comes once for the server and once for the client (also for packages that do nothing on that side):

```csharp
public override string? HandleRequest(string json)   // {"op":"build.side","side":"client","platform":"Windows"}
{
    if ((string?)JsonNode.Parse(json)?["op"] != "build.side") return null;
    return """{ "build.side": true, "ok": true, "files": [ { "from": "D:/SDK/vendor.dll", "to": "vendor.dll" } ] }""";
}
```

The answer always has `"build.side": true`. `"ok": false` with an `"error"` stops the build, `"warnings"` are shown, and `"sections"` replaces settings sections in that side's copy (to leave out paths and keys).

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

## The package registry

The engine has a free, public **package registry**: a list of packages that live in their own GitHub repositories
([multi-engine-packages](https://github.com/kaybenot/multi-engine-packages), with a [page](https://kaybenot.github.io/multi-engine-packages/)
that lists them). Package Manager → **Registry** shows it; pick a package, a version (the newest one for your engine is
chosen) and **Install**. The editor downloads the version's archive from the package repository's Releases, compares its
SHA-256 with the registry, checks the publisher's signature and only then puts it into `Packages/<id>/`. An installed
package shows **Update to x.y.z** when a newer version for your engine appears. The hub's **Packages** page shows the
same list. A project can name another registry (a JSON file anywhere: the field at the top of the Registry list).

AI assistants use `packages_registry` (the list) and `packages_install` (install or update).

### Signed packages

A publisher signs every file of a package with a key of their own (`signature.json` next to `package.json`). The
registry lists each package's public key and checks every new release; the editor checks the files again when it
installs a package and before it loads its native libraries:

- A package whose files differ from the signature (changed, added or removed) never loads its C++ libraries.
- A package installed signed from the registry remembers its key: an update signed with another key is refused.
- Project Settings → Packages → **Only signed packages may load C++ code** extends that to every project package.

### Revoked keys

When a publisher's secret key leaks, the registry **revokes** it: from then on nothing signed with that key is trusted,
whichever package it is and whoever signed it.

- The Package Manager installs no package signed with a revoked key, and shows the date and the reason.
- An installed package signed with it no longer loads its C++ libraries, and the console says so. Its C# scripts still
  compile with your game, so that the project keeps opening: update or remove the package.
- When the author has released a version with a new key, **Update** takes the new key over. (Without a revoked key,
  another key is refused.)

The editor reads the list from the project's registry when a project with signed packages opens, and when the Package
Manager loads the registry. It keeps a copy, so revoked keys stay revoked offline. Games you have built are not
affected.

If you checked the files yourself and want to keep an installed package, make it your own: delete its `signature.json` and
its `"publicKey"` in `ProjectSettings/Packages.json`.

Installing from the registry adds `Packages/.gitattributes` to the project, if there is none: it keeps git from changing
line endings, which would break the signatures on the next computer. Commit it with the packages.

The Package Manager shows each project package's signature. Signing covers the files of a package, not what its code
does: install packages you trust.

### Publishing a package

1. Put the package at the root of a public GitHub repository, with a license and `Documentation~/en/index.md`
   (`templates/package` in the engine is a starting point, with a release workflow).
2. Make a key once: `me-package keygen my.key` (`me-package` is in the engine's `bin` folder). Keep the secret key
   private (a repository secret); the public key goes into the registry.
3. For every version: `me-package sign <folder> my.key`, `me-package pack <folder> <output folder> --url <release download URL>`
   and attach the `.tar.gz` to a GitHub Release (the template's workflow does both on a `v*` tag). The key and the output
   folder belong outside the package; `.git`, `.github`, `.gitignore`, `.gitattributes` and `*.key` are never packed.
4. Open a pull request in the registry that adds the package (or a version) to `index.json`; its check downloads the
   archive and verifies the hash and the signature. `me-package check-index index.json` runs the same rules locally.

If your secret key leaks, have it revoked at once: the registry's
[README](https://github.com/kaybenot/multi-engine-packages#a-leaked-or-lost-key) lists the steps. `me-package verify <folder> --index index.json`
says whether a package is signed with a revoked key.

## Documentation and samples of a package

Write `Documentation~/en/index.md`: a title, what the package is for, and a **Usage example** section with code. Further `.md` files become further pages; link API types as `[Text](api:TypeName)`, other packages as `[Text](package:me.physics)`. The docs site adds the package's facts (dependencies, where it runs, libraries), its samples and its C# API by itself.

A sample is a folder under `Samples~` listed in `"samples"`. Importing copies it into `Assets/Samples/<package>/<sample>`, where the user may change it; C# in its `Scripts/Shared|Server|Client` folders compiles with the game.

Importing also makes the project ready for it:

- the package itself and the packages in the sample's `"packages": ["me.actions", ...]` are switched on (name what the sample uses besides the package's own dependencies: without it, its scripts would stop the whole game from compiling),
- `ProjectSettings/<Section>.json` in the sample's folder is added to the project's settings: only what is missing, by name in lists (input actions, tags, ...); values the project has stay,
- `Packages/` and `Audio/` in the sample's folder go to the project's own.

## Tools for AI assistants

A package's editor part can add tools that AI assistants connected to the editor through MCP use (`EditorPackage::registerTools`). A package's and the game's C# does it with the `[EditorTool]` attribute. Details and examples: [AI assistants (MCP)](ai-assistants.md).
