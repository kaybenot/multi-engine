# Build speed: precompiled headers, lighter JSON headers, skipping unchanged steps

Design note and work log. Building instructions: [AGENTS.md](../../AGENTS.md#building-and-testing).

## 1. The question

Does every build compile everything again, and can local builds be faster without splitting the repository?

## 2. What the investigation showed

- **Incremental builds already work.** Ninja recompiles only what an edit touches. Over the last 150 commits (each commit's
  changed files against today's include graph), the median commit recompiles 23 of the 482 `.cpp` files. A quarter of the
  commits recompile more than 100, because a few headers are included almost everywhere: `ComponentRegistry.h` reaches
  240 files, `AssetDatabase.h` 219.
- **Every file parses large headers.** There were no precompiled headers. nlohmann/json (about 25,000 lines) reached 245 of
  the 482 files through the core's and netcode's headers, even though 81 of those files never touch JSON. `imgui.h`
  reaches 141.
- **Fixed costs on every `build.bat` run, even with nothing to do:** `dotnet build` of the whole C# solution, generating
  the whole documentation site, and `cmake -S . -B ...` configuring again. Measured on Linux (4 cores) with nothing
  changed: `dotnet build` 2.5 s, the documentation 5 s, the configuration 0.2 s, the dependency and style checks 0.2 s,
  `cmake --install` of the SDK 0.03 s. Windows is usually slower on the same steps.

## 3. What changed

1. **Precompiled header** `cmake/Precompiled.h`: the standard library headers the engine uses most, plus nlohmann/json.
   `me_warnings()` adds it to every engine target (each target compiles its own copy with its own flags). Only headers
   that do not change while working on the engine go there, never the engine's own headers: editing one of them would
   recompile everything.
   - Compiled with `/Yl-` on MSVC. Without it every object names a `__@@_PchSym_...` symbol, which CMake exports from the
     engine's DLLs as `__`; `me.physics.dll` (with Jolt's precompiled header inside) and `me.editor.dll` then did not link.
   - Option `ME_PRECOMPILED_HEADERS`. Default: **on for local MSVC builds**, off for GCC and Clang (see the
     measurements), off with a compiler cache as the launcher (`CMAKE_CXX_COMPILER_LAUNCHER`, the CI jobs: sccache cannot
     cache MSVC's precompiled headers, and a build without them checks that every file names the includes it needs).
2. **Lighter JSON headers.** `ProjectSettings.h`, `MapInstance.h`, `ClientAutomation.h` and the editor's
   `EditorContext.h` include `<nlohmann/json_fwd.hpp>`. `ProjectSettings` defines its special members and `section()` in
   the `.cpp`, `IInstanceHost::requestSave` has its default body in `MapInstance.cpp`, and `ClientHost.h` declares
   `CellStreamer` instead of including `CellStreamer.h` (whose `MapCells.h` includes the full json). Files that build or
   read JSON include `<nlohmann/json.hpp>` themselves. Full json now reaches 203 files instead of 245.
3. **Skipping unchanged steps** in `build.bat` and `build.sh`:
   - the C# build and the documentation site run only when a file under their inputs is newer than their stamp in
     `bin/.stamps` (`scripts/changed.ps1` on Windows, `find -newer` on Linux). A stamp holds the configuration, so Debug
     after Release builds the C# again. It gets the time from before the step, so a file saved during a build is seen
     by the next one;
   - the CMake configuration runs only when the build folder has none yet (`build.sh`: or other options);
     `cmake --build` configures again by itself when a `CMakeLists.txt` changes;
   - `build.bat force` / `./build.sh force` runs every step.

## 4. Measurements (Linux container, 4 cores, GCC 13, server build with tests, cold, no compiler cache)

| Build | Release | Debug |
|---|---|---|
| without precompiled headers | 4:10 | 3:11 |
| a precompiled header per target | 5:07 | |
| one precompiled header shared by all targets (`REUSE_FROM`) | 4:23 | 3:08 |

With GCC a single file compiles 15–30% faster with the precompiled header when measured alone (`-ftime-report`: parsing
drops from about 2.3–2.9 s to 1.0–1.4 s in Debug). The whole parallel build does not get faster, and the per-target
copies (about 40 targets, 8 s each in Release) make it slower. That is why the default is off for GCC and Clang. The
shared variant is also not used for MSVC: targets with other flags (`me.physics` gets Jolt's CPU options) can't reuse
one header.

MSVC was not measured here (no Windows machine in the container). Its front end is slower at parsing the standard
library, and precompiled headers are its usual remedy, so the default is on there. To compare on a Windows machine (in a Developer Command Prompt): time a clean `build.bat`, then
`cmake -S . -B build\NoPch -G Ninja -DCMAKE_BUILD_TYPE=Release -DME_PRECOMPILED_HEADERS=OFF` and
`cmake --build build\NoPch`. If MSVC shows no gain either, switch the default off.

With nothing changed, a `./build.sh` run now skips the C# build and the documentation site (about 8 s on Linux before)
and the configuration: an empty `./build.sh release server` takes 0.03 s.

## 5. Not done (possible next steps)

- Fewer files depending on the hub headers (`ComponentRegistry.h`, `AssetDatabase.h`, `EditorApp.h`, `ClientHost.h`,
  `MapInstance.h`): that is where most of the recompilation after a typical commit comes from.
- `RenderingSettings.h`, `RendererFeature.h`, `MapCells.h`, `ServerHost.h` and the editor's `Undo.h` / `EditorTools.h`
  still include the full json, because they hold JSON values by value. Moving those out costs more than it saves.
- Building only some packages (an option with a list of packages) for work on one area.
- Linux CI keeps ccache without precompiled headers: they did not shorten a GCC build.

## 6. Pull request checks

Measured on eleven runs of 2026-12-23: a run took 21 to 40 minutes, the two with a warm compiler cache 12 and 14.

- **The compiler caches did not survive.** GitHub keeps 10 GB per repository. Every run saved about 2.5 GB of compiler
  caches, and `build/<config>/_deps` (sources, prebuilt libraries and their objects) took another 1 GB per platform and
  was stored again whenever any package's `CMakeLists.txt` changed. Two runs filled the space: runs on `main` often
  found no cache at all, and pull requests start from `main`'s.
- **Caching the downloads did not pay.** Configuring took 35 s with `_deps` restored and 50 s without on Linux, and
  storing it took up to 50 s on Windows.
- **Tests ran one after another:** 5 to 10 minutes on a 4-core machine, most of it in a few long ones (undo in the
  editor's windows, the terrain, the tutorials' code).

What changed:

1. `.github/actions/compiler-cache` with `scripts/ci/compiler_cache.py`: `main` saves the whole cache, without what its
   last build did not use. A pull request starts from it and saves only the files `main` does not have, which its next
   run gets on top.
2. `_deps` is not cached.
3. Assimp goes through the compiler cache on Linux and macOS (about 45 s per job; with MSVC its `/Zi` prevents it).
4. `build.bat test` and `./build.sh test` run `engine_tests` and then everything else with `ctest`, several at a time.
   The sanitizer jobs run their tests the same way. Tests that `build.bat test` had left out (soft bodies, WebSocket,
   fonts, `render_tests` without a GPU...) are included now.
5. CI's Debug builds on Windows, Linux and macOS use `ME_FAST_DEBUG` (an environment variable or a CMake option): light
   optimization of Jolt, the core, physics, soft bodies, terrain and audio, with the assertions, the checked iterators and the
   debug runtime of a Debug build. `softbody_tests` took 5 to 8 minutes in CI and `terrain_tests` 3.5 to 4.5, so running
   tests side by side alone gained nothing; with it, all tests after `engine_tests` took 2 minutes on Windows and macOS
   and 5 on Linux (the editor's undo test on a software renderer). Optimizing everything was tried and made compiling
   from nothing about half as long again. It is off by default: a debugger shows less. With MSVC it drops `/RTC1`, which
   does not go with optimization; the address sanitizer job looks for such errors.
6. The web job does not link the benchmarks into WebAssembly.

Skipping the build for pull requests that change only documentation was considered: one of the last sixty was of that
kind, and the documentation's code is compiled by the tests, so it would save nothing in practice.
