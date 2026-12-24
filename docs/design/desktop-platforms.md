# Desktop platforms: the editor and games on Windows, Linux and macOS

Design note and work log (ROADMAP item 2). Building instructions: [AGENTS.md](../../AGENTS.md#building-and-testing).

## 1. The decision

The engine, its editor and game builds work on all three desktop systems:

| | Windows x64 | Linux x64 | macOS (Apple Silicon) |
|---|---|---|---|
| Graphics | Vulkan (+ WebGPU / Dawn) | Vulkan | Vulkan through MoltenVK (over Metal) |
| Build | `build.bat` (MSVC) | `./build.sh` (GCC 13+ / Clang 17+) | `./build.sh` (Apple clang from Xcode) |
| CI | `build.bat test` | `./build.sh test` + the server alone | `./build.sh test` |
| Release archive | `.zip` | `.tar.gz` | `.tar.gz` (not signed, see §5) |
| Status | main platform | main platform | **experimental**: built and tested in CI, never run by the team on a Mac |

Windows and Linux are the main platforms. macOS is built and tested by CI on GitHub's Apple Silicon runners; what
CI cannot see (rendering on a real screen, the editor's windows, Cmd shortcuts, HiDPI) is fixed when users report it
or when the team gets a Mac (a used Mac mini, or a rented one such as AWS EC2 Mac or MacinCloud before a release).

## 2. Approaches considered for macOS graphics

1. **MoltenVK (chosen).** The Vulkan backend runs as it is; MoltenVK translates Vulkan to Metal and SPIR-V to MSL. One
   prebuilt `libMoltenVK.dylib` (Khronos release, Apache-2.0) goes next to the executables, so neither developers nor
   players install a Vulkan SDK. The engine needs from it: Vulkan 1.3 with dynamic rendering and synchronization2
   (MoltenVK 1.4 has them), `VK_KHR_portability_subset` enabled, and the portability enumeration flag when a Vulkan
   loader sits in between.
2. **WebGPU through Dawn on Metal.** The WebGPU backend exists and Dawn has a native Metal backend, but there is no
   prebuilt Dawn for macOS (the Windows build uses Google's prebuilt release); building Dawn from source adds a long
   build, and WebGPU has only the Compat tier. Kept as a later option.
3. **A Metal backend of the RHI.** The best result, but months of work for a platform nobody on the team can test.

## 3. Design

- **Vulkan comes from SDL.** `AppWindow` creates the window with `SDL_WINDOW_VULKAN`, so SDL loads the Vulkan library;
  `VulkanContext` takes `vkGetInstanceProcAddr` from SDL (`SDL_Vulkan_GetVkGetInstanceProcAddr`) and gives it to volk,
  and `bindVulkan()` in other libraries uses the same pointer. The surface and the instance therefore always come from
  one library. On macOS `AppWindow` points SDL at `libMoltenVK.dylib` next to the executable (`SDL_HINT_VULKAN_LIBRARY`);
  `ME_VULKAN_LIBRARY=<path>` picks another one, e.g. a Vulkan SDK's `libvulkan.1.dylib` for the validation layers.
- **Libraries next to the executables** as on the other systems: `@loader_path` rpaths on macOS (`$ORIGIN` on Linux,
  `ME_RPATH` in `CMakeLists.txt` and `cmake/Packages.cmake`), `lib<name>.dylib` package libraries (already in
  `Package.cpp`), `macos-arm64` as the platform name of package plugins and release archives.
- **The oldest macOS is 14** (`CMAKE_OSX_DEPLOYMENT_TARGET`): `std::format` with floating point numbers needs 13.3 in
  Apple's libc++.
- **Game builds on a Mac** copy `libMoltenVK.dylib` with me.graphics and the versioned dylibs (`libSDL3.0.dylib`).
  A macOS game is built by an editor running on a Mac; there is no cross-compiling to macOS (Apple's linker and SDK
  only run there).
- **The system's trash**: `moveToTrash` (the editor) moves to the Trash on macOS (`NSFileManager`, through the
  Objective-C runtime's C functions: the editor has no Objective-C++ file) and to the freedesktop.org home trash on
  Linux (`~/.local/share/Trash`, with `.trashinfo` so file managers can restore it; `gio trash` for other drives).
  Before, Linux and macOS deleted permanently.
- **UI fonts**: Segoe UI and Consolas on Windows, San Francisco and Menlo on macOS. Linux distributions keep their fonts
  in different folders (or have none), so DejaVu Sans and DejaVu Sans Mono are compiled into `me.graphics`
  (`me/render/Fonts.h`) and used wherever the system's fonts are missing. `font_tests` checks that they have every
  character of the UI's translations: a language they do not cover needs another font. The editor's user can choose
  other fonts (Preferences > Appearance; `editor/src/FontFiles.h` lists the installed ones).
- **`build.sh` builds on macOS too** (`build/macos-<config>`); it needs the Xcode command line tools and
  `brew install cmake ninja`.
- **The hub** (multi-engine-hub) is an application bundle on macOS, keeps its data in
  `~/Library/Application Support/MultiEngine`, and installs the `macos-arm64` archive of a release.

## 4. CI and releases

- `ci.yml`: the Linux job builds the engine with the editor and tests in Debug and runs them (`./build.sh test` with
  `ME_TEST_SKIP_GPU` / `ME_TEST_SKIP_EDITOR`, like Windows); the server-only Linux job stays (what a server machine
  builds, without graphics libraries). The macOS job (`macos-26`, Apple Silicon) does the same as the Linux one.
  `scripts/ci/verify-test-log.sh` checks the log the way the Windows job's PowerShell does.
- `release.yml`: a `macos` job builds `MultiEngine-<version>-macos-arm64.tar.gz`; `engine-release.json` lists it
  with the others (the manifest is per platform already, so older hubs simply do not offer it on a Mac).
- The CI structure as a whole (which jobs on which events, caching) is still to be designed. Sanitizers run on
  Linux ([sanitizers.md](sanitizers.md)).

## 5. Signing

Nothing is signed with an Apple Developer ID (99 USD a year) yet. Binaries are signed ad hoc (Apple's linker does it
on Apple Silicon). What that means:

- An engine installed by the hub runs: the hub downloads with libcurl, which sets no quarantine attribute.
- The hub itself, downloaded from a browser, is quarantined: the first start is right-click > Open.
- A release archive unpacked by hand needs `xattr -dr com.apple.quarantine <folder>` first.
- A game exported on a Mac and sent to players has the same problem; signing and notarizing builds is future work
  (an option in Project Settings > Player once there is a Developer ID).

## 6. Stages

1. macOS in CMake, the Vulkan loading through SDL, `build.sh` on macOS, CI jobs for Linux and macOS.
2. Fix what Apple clang and libc++ reject (CI), and what the Linux tests find.
3. The trash on Linux and macOS, the slang compiler's libraries in Linux / macOS installs.
4. macOS release archives and the hub on macOS.
5. Later, with a Mac: the editor by hand (Cmd shortcuts, HiDPI, file dialogs), rendering, performance, signing.

## 7. What changed during implementation

- Found on the way: the installed `bin/slang/slangc` of the Linux release could not start, because its libraries
  (`../lib`) were not installed; they now go to `bin/lib`.
- The first Linux and macOS CI runs found portability bugs that Windows never showed:
  - a MIDI reader computed a track's end before reading its length (C++ leaves the order of evaluation open; MSVC
    and GCC differ);
  - `float` `std::from_chars` exists in Apple's libc++ only from macOS 26 (`std::strtof` now), and libc++ has no
    `clock_cast` / `zoned_time` (file times are formatted by hand);
  - `pthread_t` is a pointer on macOS (`pthread_threadid_np` for the profiler's thread ids), and Clang's function
    names (`(anonymous namespace)::foo`) broke the profiler's zone name parser;
  - assimp's bundled zlib defines `fdopen` away, which the macOS SDK rejects: macOS uses the system zlib.
- Floating point: Clang contracts `a * b + c` into a fused multiply-add by default, which on ARM64 changed
  simulation results (a server on Windows and a predicting client on a Mac must compute the same). The engine, and
  packages built against the SDK, compile with `-ffp-contract=off` with GCC and Clang.
- The standard random distributions are implementation-defined: libc++ gives other numbers than libstdc++ and MSVC.
  The test demo maps `mt19937`'s output itself, so the replication fingerprint is the same on every platform. Game
  code that must agree between platforms should do the same.
- .NET 8 allocated in one query the zero-allocation test checks; newer versions do not. The engine is on .NET 11 now.
- Known: the pipeline cache GPU test fails one check on Mesa's lavapipe (software Vulkan); CI does not run GPU tests.
