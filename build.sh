#!/usr/bin/env bash
# ===========================================================================
#  Multi Engine - build on Linux and macOS (the counterpart of build.bat; no IDE needed)
#
#    ./build.sh                     engine + editor + tests (Release)
#    ./build.sh debug               the same in Debug (a several times slower editor: to debug the engine)
#    ./build.sh test                build and run the engine tests (C++ and C#; the C# database tests
#                                   also run on PostgreSQL / MySQL when ME_TEST_POSTGRES / ME_TEST_MYSQL are set).
#                                   Tests run in Debug by default (the engine's assertions on): ./build.sh release test
#    ./build.sh runtime             only the game executables (GameServer + GameClient)
#    ./build.sh server              only the dedicated server and the rendezvous service (no graphics libraries needed)
#    ./build.sh editor [args]       build and start the editor
#    ./build.sh clean               remove build/linux-* (build/macos-*) and bin/
#    ./build.sh web [test]          the engine for the browser (Emscripten 6.0.2, emsdk_env first; .NET's tools: dotnet
#                                   workload install wasm-tools): build/web/module, what a game's web build takes
#                                   (docs/design/web-builds.md), and build/web/bin/me_web_probe.html; "web test" also builds
#                                   the engine tests and runs them in Node.js
#    ./build.sh web-threads [test]  the same with threads, in build/web-threads: for sites that allow them
#
#  Output: build/linux-<config>/bin (build/macos-<config>/bin on a Mac). The Windows editor uses
#  "./build.sh release runtime" (or "server") through WSL to make Linux game builds.
#
#  Needs: CMake 3.20+, a C++20 compiler (g++ 13+ / clang 17+), ninja; for the client and the
#  editor also the X11/Wayland development packages, e.g. on Ubuntu:
#    sudo apt install build-essential cmake ninja-build libx11-dev libxext-dev libxrandr-dev \
#         libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev libwayland-dev wayland-protocols libxkbcommon-dev libegl-dev
#  macOS (Apple Silicon, macOS 14+): the Xcode command line tools (xcode-select --install) and
#    brew install cmake ninja
#  Vulkan comes from MoltenVK, which the build downloads and puts next to the executables.
#  The editor and C# need the .NET 11+ SDK (dotnet).
#  Extra CMake options: ME_CMAKE_ARGS="-DSOME_OPTION=ON" ./build.sh
#
#  Steps whose inputs did not change are skipped: the C# build and the documentation site when no file under their
#  folders is newer than their stamp (bin/.stamps), the CMake configuration when the build folder was configured with
#  the same options (cmake --build configures again by itself when a CMakeLists.txt changes).
#    ./build.sh force               runs every step anyway (also: ./build.sh release force, ...)
# ===========================================================================
set -euo pipefail
cd "$(dirname "$0")"

CONFIG=
ACTION=build
TARGETS=()
GRAPHICS=ON
TESTS=ON
EDITOR_ARGS=()
FORCE=0
WEB=0
while [ $# -gt 0 ]; do
    case "$1" in
        release|Release) CONFIG=Release ;;
        debug|Debug) CONFIG=Debug ;;
        test) ACTION=test ;;
        clean) ACTION=clean ;;
        web) WEB=1 ;;
        web-threads) WEB=1; WEBTHREADS=ON ;;
        force) FORCE=1 ;;
        runtime) TARGETS=(GameServer GameClient); TESTS=OFF ;;
        server) TARGETS=(GameServer MultiEngineRendezvous); GRAPHICS=OFF; TESTS=OFF ;;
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
if [ "$(uname -s)" = Darwin ]; then OS=macos; else OS=linux; fi
BUILDDIR="build/$OS-$LOWER"

# changed <stamp> <tag> <outputs> -- <inputs...>: true when the step must run - no stamp, another tag in it (Debug
# after Release), a missing output (';'-separated), or a file under the inputs newer than the stamp (bin/ and obj/
# folders skipped). The counterpart of scripts/changed.ps1.
changed() {
    local stamp="$1" tag="$2" outputs="$3"
    shift 4
    [ "$FORCE" = 1 ] && return 0
    [ -f "$stamp" ] || return 0
    [ "$(cat "$stamp")" = "$tag" ] || return 0
    local o
    IFS=';' read -ra outs <<< "$outputs"
    for o in "${outs[@]}"; do [ -e "$o" ] || return 0; done
    local existing=()
    for o in "$@"; do [ -e "$o" ] && existing+=("$o"); done
    [ ${#existing[@]} -eq 0 ] && return 1
    [ -n "$(find "${existing[@]}" \( -name bin -o -name obj \) -prune -o -newer "$stamp" -print -quit)" ]
}

# The browser: its own build folder (Emscripten), no editor and no server
if [ "$WEB" = 1 ]; then
    command -v emcmake >/dev/null 2>&1 || { echo "ERROR: Emscripten not found: install emsdk 6.0.2 and run 'source <emsdk>/emsdk_env.sh' first."; exit 1; }
    WEBTHREADS="${WEBTHREADS:-OFF}"
    WEBDIR=build/web; [ "$WEBTHREADS" = ON ] && WEBDIR=build/web-threads
    WEBTESTS=OFF
    [ "$ACTION" = test ] && WEBTESTS=ON
    echo "=== C++ for the browser (Emscripten, Release, tests $WEBTESTS, threads $WEBTHREADS) ==="
    emcmake cmake -S . -B $WEBDIR -G Ninja -DCMAKE_BUILD_TYPE=Release -DME_BUILD_TESTS=$WEBTESTS -DME_WEB_THREADS=$WEBTHREADS ${ME_CMAKE_ARGS:-}
    if [ "$WEBTESTS" = ON ]; then cmake --build $WEBDIR; else cmake --build $WEBDIR --target MultiEngineWeb me_web_probe me_pack_game; fi
    # .NET's runtime and the engine in one module (runtime/web): the same for every game
    if command -v dotnet >/dev/null 2>&1 && [[ "$(dotnet workload list)" == *wasm-tools* ]]; then
        # the engine's C# that is there, whatever its configuration: the module takes only its signatures
        CS_INPUTS=(managed packages/*/Managed packages/Directory.Build.props)
        CS_TAG=$(cat bin/.stamps/managed 2>/dev/null || echo Release)
        if changed bin/.stamps/managed "$CS_TAG" "bin/managed/Engine.Managed.dll" -- "${CS_INPUTS[@]}"; then
            mkdir -p bin/.stamps
            echo "$CS_TAG" > bin/.stamps/managed.new
            dotnet build managed/MultiEngine.sln -c "$CS_TAG" -nologo -v:minimal
            mv bin/.stamps/managed.new bin/.stamps/managed
        fi
        dotnet publish runtime/web/WebModule.csproj -c Release -nologo -v:minimal --artifacts-path $WEBDIR/module-build -o $WEBDIR/module-build/out \
            -p:MeWeb="$PWD/$WEBDIR/bin" -p:MeModule="$PWD/$WEBDIR/module" $([ "$WEBTHREADS" = ON ] && echo -p:MeThreads=true)
        echo "Done: $WEBDIR/module (the engine for game builds), $WEBDIR/bin/me_web_probe.html (serve the folder over http)"
    else
        echo "WARNING: no .NET SDK with the wasm-tools workload (dotnet workload install wasm-tools): $WEBDIR/module, what game builds need, was not made."
    fi
    if [ "$WEBTESTS" = ON ]; then
        echo "=== Tests (Node.js) ==="
        ctest --test-dir $WEBDIR --output-on-failure -j "$(getconf _NPROCESSORS_ONLN)"
    fi
    exit 0
fi

if [ "$ACTION" = clean ]; then
    rm -rf "build/$OS-"* bin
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
        mkdir -p bin/.stamps
        CS_INPUTS=(managed packages/*/Managed packages/Directory.Build.props)
        if changed bin/.stamps/managed "$CONFIG" "bin/managed/Engine.Managed.dll;bin/tools/Engine.Tools.dll" -- "${CS_INPUTS[@]}"; then
            # the stamp gets the time before the build: a file saved while it runs is seen by the next build
            echo "$CONFIG" > bin/.stamps/managed.new
            dotnet build managed/MultiEngine.sln -c "$CONFIG" -nologo -v:minimal
            mv bin/.stamps/managed.new bin/.stamps/managed
        else
            echo "C# is up to date (bin/.stamps/managed), skipped."
        fi
        # documentation site (bin/docs) from the /// comments of Engine.Managed + docs/manual and the packages' manuals
        if changed bin/.stamps/docs docs "bin/docs/index.html" -- "${CS_INPUTS[@]}" docs packages/*/Documentation~ packages/*/package.json README.md; then
            echo docs > bin/.stamps/docs.new
            if dotnet bin/tools/Engine.Tools.dll docs; then mv bin/.stamps/docs.new bin/.stamps/docs
            else echo "WARNING: the documentation (bin/docs) could not be generated."; fi
        else
            echo "Documentation is up to date (bin/.stamps/docs), skipped."
        fi
    else
        echo "WARNING: dotnet not found - C# assemblies not built (the editor needs them)."
    fi
fi

echo "=== C++ (CMake, $CONFIG, graphics $GRAPHICS) ==="
# shellcheck disable=SC2086
# Configured already with the same options: cmake --build configures again by itself when a CMakeLists.txt changed.
CONFIGURE_ARGS="-G Ninja -DCMAKE_BUILD_TYPE=$CONFIG -DME_BUILD_GRAPHICS=$GRAPHICS -DME_BUILD_TESTS=$TESTS ${ME_CMAKE_ARGS:-}"
if [ "$FORCE" = 1 ] || [ ! -f "$BUILDDIR/CMakeCache.txt" ] || [ "$(cat "$BUILDDIR/.configure-args" 2>/dev/null)" != "$CONFIGURE_ARGS" ]; then
    # shellcheck disable=SC2086
    cmake -S . -B "$BUILDDIR" $CONFIGURE_ARGS
    echo "$CONFIGURE_ARGS" > "$BUILDDIR/.configure-args"
fi
# ME_BUILD_KEEP_GOING=1: compile everything that can be compiled after an error, so one run shows every error (CI)
BUILD_ARGS=()
if [ "${ME_BUILD_KEEP_GOING:-}" = 1 ]; then BUILD_ARGS=(-- -k 0); fi
if [ ${#TARGETS[@]} -gt 0 ]; then
    cmake --build "$BUILDDIR" --target "${TARGETS[@]}" ${BUILD_ARGS[@]+"${BUILD_ARGS[@]}"}
else
    cmake --build "$BUILDDIR" ${BUILD_ARGS[@]+"${BUILD_ARGS[@]}"}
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
    # an audio effect of a project package (me.audio's sample Custom Effect), built against the SDK and played through
    if [ -x "$BUILDDIR/bin/audio_tests" ]; then
        AUDIOPROJ="$PWD/$BUILDDIR/audio-sample-test"
        rm -rf "$AUDIOPROJ" && cp -r "packages/me.audio/Samples~/CustomEffect" "$AUDIOPROJ"
        bash ./scripts/build-package.sh "$AUDIOPROJ/Packages/com.example.audiogain/Native" "$AUDIOPROJ/Library/PackageBuilds/com.example.audiogain/obj" \
            "$AUDIOPROJ/Library/PackageBuilds/com.example.audiogain" "$CONFIG" "$PWD/$BUILDDIR/sdk/cmake" > "$BUILDDIR/audio-sample-test.log" 2>&1 \
            || { cat "$BUILDDIR/audio-sample-test.log"; echo "ERROR: the sample package with an audio effect"; exit 1; }
        "$BUILDDIR/bin/audio_tests" --sample-package "$AUDIOPROJ"
    fi
    # Frame Debugger coverage (needs a GPU: ME_TEST_SKIP_GPU=1 skips it)
    if [ -x "$BUILDDIR/bin/frame_capture_tests" ] && [ "${ME_TEST_SKIP_GPU:-}" != 1 ]; then
        "$BUILDDIR/bin/frame_capture_tests" --stress || { echo "ERROR: Frame Debugger coverage (frame_capture_tests)"; exit 1; }
    fi
    # the account service template (templates/services/AccountService) and the tutorials' code (docs/tutorials)
    dotnet build tests/AccountService.Tests -c "$CONFIG" -nologo -v:minimal
    dotnet build tests/TutorialSnippets -c "$CONFIG" -nologo -v:minimal
    # Everything else, several at a time (what they are: the add_test calls in tests/ and packages/*/CMakeLists.txt; the
    # output of a test is shown when it fails, all of it is in Testing/Temporary/LastTest.log of the build folder).
    # Left out: engine_tests (above), the shader graph tests (minutes in slangc) and webgpu_tests (a GPU).
    # The editor's self-tests need a GPU and a desktop (an X server or Wayland; Xvfb with Mesa's lavapipe works):
    # ME_TEST_SKIP_EDITOR=1 skips them.
    SKIP_TESTS="engine_tests|shadergraph_tests|vfx_graph_tests|webgpu_tests"
    [ "${ME_TEST_SKIP_EDITOR:-}" != 1 ] || SKIP_TESTS="$SKIP_TESTS|editor_undo_selftest|editor_agent_selftest"
    ctest --test-dir "$BUILDDIR" --output-on-failure --timeout 1200 -j "$(getconf _NPROCESSORS_ONLN)" -E "^($SKIP_TESTS)$"
    echo "=== All tests passed ==="
fi
if [ "$ACTION" = editor ]; then
    "$BUILDDIR/bin/editor" ${EDITOR_ARGS[@]+"${EDITOR_ARGS[@]}"} &
fi
