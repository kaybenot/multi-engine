#!/usr/bin/env bash
# ===========================================================================
#  Multi Engine - build on Linux (the counterpart of build.bat; no IDE needed)
#
#    ./build.sh                     engine + editor + tests (Release)
#    ./build.sh debug               the same in Debug (a several times slower editor: to debug the engine)
#    ./build.sh test                build and run the engine tests (C++ and C#; the C# database tests
#                                   also run on PostgreSQL / MySQL when ME_TEST_POSTGRES / ME_TEST_MYSQL are set).
#                                   Tests run in Debug by default (the engine's assertions on): ./build.sh release test
#    ./build.sh runtime             only the game executables (GameServer + GameClient)
#    ./build.sh server              only the dedicated server (no graphics libraries needed)
#    ./build.sh editor [args]       build and start the editor
#    ./build.sh clean               remove build/linux-* and bin/
#
#  Output: build/linux-<config>/bin. The Windows editor uses "./build.sh release runtime"
#  (or "server") through WSL to make Linux game builds.
#
#  Needs: CMake 3.20+, a C++20 compiler (g++ 13+ / clang 17+), ninja; for the client and the
#  editor also the X11/Wayland development packages, e.g. on Ubuntu:
#    sudo apt install build-essential cmake ninja-build libx11-dev libxext-dev libxrandr-dev \
#         libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev libwayland-dev wayland-protocols libxkbcommon-dev libegl-dev
#  The editor and C# need the .NET 8+ SDK (dotnet).
#  Extra CMake options: ME_CMAKE_ARGS="-DSOME_OPTION=ON" ./build.sh
# ===========================================================================
set -euo pipefail
cd "$(dirname "$0")"

CONFIG=
ACTION=build
TARGETS=()
GRAPHICS=ON
TESTS=ON
EDITOR_ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        release|Release) CONFIG=Release ;;
        debug|Debug) CONFIG=Debug ;;
        test) ACTION=test ;;
        clean) ACTION=clean ;;
        runtime) TARGETS=(GameServer GameClient); TESTS=OFF ;;
        server) TARGETS=(GameServer); GRAPHICS=OFF; TESTS=OFF ;;
        editor) ACTION=editor; shift; EDITOR_ARGS=("$@"); break ;;
        *) echo "Unknown argument: $1"; exit 2 ;;
    esac
    shift
done

# No configuration given: Release, except for the tests (Debug: the engine's assertions are on).
if [ -z "$CONFIG" ]; then
    if [ "$ACTION" = test ]; then CONFIG=Debug; else CONFIG=Release; fi
fi
LOWER=$(echo "$CONFIG" | tr '[:upper:]' '[:lower:]')
BUILDDIR="build/linux-$LOWER"

if [ "$ACTION" = clean ]; then
    rm -rf build/linux-* bin
    echo "Cleaned."
    exit 0
fi

need() { command -v "$1" >/dev/null 2>&1 || { echo "ERROR: $1 not found. $2"; exit 1; }; }
need cmake "Install CMake 3.20 or newer."
need ninja "Install ninja (ninja-build)."

# C# engine assemblies (editor + game builds need them; the runtime alone does not)
if [ ${#TARGETS[@]} -eq 0 ]; then
    if command -v dotnet >/dev/null 2>&1; then
        echo "=== C# (dotnet build, $CONFIG) ==="
        dotnet build managed/MultiEngine.sln -c "$CONFIG" -nologo -v:minimal
        # documentation site (bin/docs) from the /// comments of Engine.Managed + docs/manual
        dotnet bin/tools/Engine.Tools.dll docs || echo "WARNING: the documentation (bin/docs) could not be generated."
    else
        echo "WARNING: dotnet not found - C# assemblies not built (the editor needs them)."
    fi
fi

echo "=== C++ (CMake, $CONFIG, graphics $GRAPHICS) ==="
# shellcheck disable=SC2086
cmake -S . -B "$BUILDDIR" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIG" -DME_BUILD_GRAPHICS="$GRAPHICS" -DME_BUILD_TESTS="$TESTS" ${ME_CMAKE_ARGS:-}
if [ ${#TARGETS[@]} -gt 0 ]; then
    cmake --build "$BUILDDIR" --target "${TARGETS[@]}"
else
    cmake --build "$BUILDDIR"
fi
# The SDK: what package authors (and the editor, for project packages with C++) build against.
if [ ${#TARGETS[@]} -eq 0 ]; then
    cmake --install "$BUILDDIR" --prefix "$BUILDDIR/sdk" > /dev/null
fi
echo "Done: $BUILDDIR/bin (SDK: $BUILDDIR/sdk)"

if [ "$ACTION" = test ]; then
    echo "=== Tests ==="
    # a package built outside the engine, against the SDK (tests/sdk_project)
    SDKPROJ="$PWD/$BUILDDIR/sdk-test"
    rm -rf "$SDKPROJ" && cp -r tests/sdk_project "$SDKPROJ"
    bash ./scripts/build-package.sh "$SDKPROJ/Packages/com.example.hello/Native" "$SDKPROJ/Library/PackageBuilds/com.example.hello/obj" \
        "$SDKPROJ/Library/PackageBuilds/com.example.hello" "$CONFIG" "$PWD/$BUILDDIR/sdk/cmake" > "$BUILDDIR/sdk-test.log" 2>&1 \
        || { cat "$BUILDDIR/sdk-test.log"; echo "ERROR: package built against the SDK"; exit 1; }
    "$BUILDDIR/bin/engine_tests" --sdk-project "$SDKPROJ"
<<<<<<< HEAD
    # content packages (.mepak) and the virtual file system of game builds
    "$BUILDDIR/bin/content_package_tests"
=======
    "$BUILDDIR/bin/prefab_tests"
>>>>>>> origin/main
    # accounts with .NET: package me.auth's C# behind the netcode
    if [ -x "$BUILDDIR/bin/managed_auth_tests" ]; then "$BUILDDIR/bin/managed_auth_tests"; fi
    # the editor's tool registry and MCP server (only where the editor is built)
    if [ -x "$BUILDDIR/bin/editor_tools_tests" ]; then "$BUILDDIR/bin/editor_tools_tests"; fi
    # shader warm-up and the pipeline cache (docs/design/pipeline-cache.md): ME_TEST_SKIP_GPU=1 keeps the GPU part out
    if [ -x "$BUILDDIR/bin/pipeline_cache_tests" ]; then "$BUILDDIR/bin/pipeline_cache_tests"; fi
    for t in animation_tests audio_tests steamaudio_tests ui_tests chart_tests water_tests terrain_tests terrain_graph_tests modeler_tests navigation_tests; do
        if [ -x "$BUILDDIR/bin/$t" ]; then "$BUILDDIR/bin/$t"; fi
    done
    if [ -f bin/tests/Engine.Managed.Tests.dll ]; then
        echo "=== C# tests (database, prefs, accounts) ==="
        dotnet bin/tests/Engine.Managed.Tests.dll
    fi
    echo "=== The account service template (templates/services/AccountService) ==="
    dotnet build tests/AccountService.Tests -c "$CONFIG" -nologo -v:minimal
    dotnet bin/tests/AccountService/AccountService.Tests.dll
    echo "=== The tutorials' code (docs/tutorials) as a game project ==="
    dotnet build tests/TutorialSnippets -c "$CONFIG" -nologo -v:minimal
    dotnet bin/tests/TutorialSnippets/TutorialSnippets.dll "$PWD"
fi
if [ "$ACTION" = editor ]; then
    "$BUILDDIR/bin/editor" "${EDITOR_ARGS[@]}" &
fi
