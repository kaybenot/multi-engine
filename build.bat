@echo off
rem ===========================================================================
rem  Multi Engine - builds the engine and the editor from source, without an IDE
rem
rem    build.bat                  C# + C++ engine (Release): editor, GameServer, GameClient, tests
rem    build.bat debug            the same in Debug (a several times slower editor: for debugging the engine)
rem    build.bat test             builds and runs the engine tests (C++ and C#, the tutorials' code, undo in the editor's
rem                               windows; the C# database tests also run on PostgreSQL / MySQL when ME_TEST_POSTGRES /
rem                               ME_TEST_MYSQL are set). Tests run in Debug by default (the engine's assertions are on):
rem                               build.bat release test - in Release
rem    build.bat editor [args]    builds and starts the editor (e.g. --project D:\Games\MyGame)
rem
rem  Release is the default so that the editor used every day is the fast one; a Debug editor has "[Debug]" in its title.
rem    build.bat clean            deletes build\ and bin\
rem    build.bat web [test]       the engine for the browser (Emscripten 6.0.2: the EMSDK variable or emcc in PATH):
rem                               build\web\bin with MultiEngineWeb.o, what a game's web build links (docs\design\web-builds.md),
rem                               and me_web_probe.html; "web test" also builds the engine tests and runs them in Node.js
rem
rem  Every build installs the engine's SDK into build\<Config>\sdk (cmake --install): headers, libraries and
rem  find_package(MultiEngine). The editor builds projects' C++ packages against it, and package authors can build
rem  their libraries without the engine's sources (scripts\build-package.bat).
rem
rem  Every build also generates the API documentation: bin\docs\index.html
rem
rem  Steps whose inputs did not change are skipped: the C# build and the documentation site when no file under their
rem  folders is newer than their stamp (bin\.stamps), the CMake configuration when build\<Config> is already configured
rem  (cmake --build configures again by itself when a CMakeLists.txt changes).
rem    build.bat force            runs every step anyway (also: build.bat release force, build.bat force test, ...)
rem
rem  Games (projects) are not part of the engine: the editor builds their scripts and game builds.
rem
rem  Needs: .NET 11+ SDK, CMake 3.20+, the MSVC compiler (Visual Studio 2026, or the free "Build Tools for
rem  Visual Studio 2026" with the C++ component; Visual Studio 2022 works too, without the WebGPU backend).
rem  Ninja is used when available (the VS Build Tools include it).
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "CONFIG="
set "ACTION=build"
set "FORCE=0"
set "WEB=0"
set "WEBTEST=0"
set "EDITORARGS="
:args
if "%~1"=="" goto args_done
if /i "%~1"=="release" ( set "CONFIG=Release" & shift & goto args )
if /i "%~1"=="debug"   ( set "CONFIG=Debug"   & shift & goto args )
if /i "%~1"=="test"    ( set "ACTION=test"    & shift & goto args )
if /i "%~1"=="clean"   ( set "ACTION=clean"   & shift & goto args )
if /i "%~1"=="web"     ( set "WEB=1"          & shift & goto args )
if /i "%~1"=="force"   ( set "FORCE=1"        & shift & goto args )
if /i "%~1"=="editor"  ( set "ACTION=editor"  & shift & goto collect_editor )
echo Unknown argument: %~1
exit /b 2
:collect_editor
if "%~1"=="" goto args_done
set "EDITORARGS=!EDITORARGS! %1"
shift
goto collect_editor
:args_done
rem "web" / "web test": the browser build (its tests with "test")
if "%WEB%"=="1" (
    if /i "%ACTION%"=="test" set "WEBTEST=1"
    set "ACTION=web"
)
rem No configuration given: Release, except for the tests (Debug: the engine's assertions are on).
if not defined CONFIG (
    if /i "%ACTION%"=="test" ( set "CONFIG=Debug" ) else ( set "CONFIG=Release" )
)

if /i "%ACTION%"=="clean" (
    if exist build rmdir /s /q build
    if exist bin rmdir /s /q bin
    echo Cleaned.
    exit /b 0
)

rem The browser build needs no C# and no MSVC compiler, only CMake and Ninja (found below with MSVC).
if /i "%ACTION%"=="web" goto msvc

rem ---------------------------------------------------------------- C#
echo.
echo === [1/3] Engine C# (dotnet build, %CONFIG%) ===
where dotnet >nul 2>nul || ( echo ERROR: dotnet not found in PATH. Install the .NET 11 SDK. & exit /b 1 )
if not exist bin\.stamps mkdir bin\.stamps
rem What the C# build reads (bin\ and obj\ folders are skipped) and what it must have produced.
set "CS_INPUTS=managed;packages\*\Managed;packages\Directory.Build.props"
set "CS_OUTPUTS=bin\managed\Engine.Managed.dll;bin\tools\Engine.Tools.dll"
call :changed bin\.stamps\managed %CONFIG% "%CS_INPUTS%" "%CS_OUTPUTS%"
if %errorlevel% equ 3 (
    echo C# is up to date ^(bin\.stamps\managed^), skipped.
) else (
    rem The stamp gets the time before the build: a file saved while it runs is seen by the next build.
    >bin\.stamps\managed.new echo %CONFIG%
    dotnet build managed\MultiEngine.sln -c %CONFIG% -nologo -v:minimal || ( echo ERROR: compiling the engine's C# failed. & exit /b 1 )
    move /y bin\.stamps\managed.new bin\.stamps\managed >nul
)
rem Documentation site (bin\docs) from the /// comments of Engine.Managed + docs\manual and the packages' manuals. Not fatal.
call :changed bin\.stamps\docs docs "%CS_INPUTS%;docs;packages\*\Documentation~;packages\*\package.json;README.md" "bin\docs\index.html"
if %errorlevel% equ 3 (
    echo Documentation is up to date ^(bin\.stamps\docs^), skipped.
) else (
    >bin\.stamps\docs.new echo docs
    dotnet bin\tools\Engine.Tools.dll docs && move /y bin\.stamps\docs.new bin\.stamps\docs >nul || echo WARNING: could not generate the documentation ^(bin\docs^).
)

rem ---------------------------------------------------------------- MSVC
:msvc
echo.
echo === [2/3] MSVC environment ===
where cl >nul 2>nul && goto have_msvc
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo ERROR: Visual Studio / Build Tools not found ^(vswhere.exe^). & exit /b 1 )
set "VSDIR="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR ( echo ERROR: Visual Studio is installed, but without the C++ tools ^(the "MSVC x64/x86 build tools" component^). & exit /b 1 )
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || ( echo ERROR: vcvars64.bat & exit /b 1 )
:have_msvc
where cl
rem An RC variable left over in the environment breaks CMake's resource-compiler detection.
set "RC="
rem vcvars sets Platform=x64, which breaks "dotnet build" of a .sln started later (e.g. by the editor).
set "Platform="
rem Prefer the CMake/Ninja bundled with Visual Studio (always new enough for its MSVC).
if defined VSINSTALLDIR if exist "%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" (
    set "PATH=%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;!PATH!"
)

rem ---------------------------------------------------------------- C++
echo.
if /i "%ACTION%"=="web" goto web
echo === [3/3] C++ (CMake, %CONFIG%) ===
where cmake >nul 2>nul || ( echo ERROR: cmake not found. & exit /b 1 )
set "BUILDDIR=build\%CONFIG%"
set "GEN="
where ninja >nul 2>nul && set "GEN=-G Ninja"
cmake --version | findstr /b "cmake"
rem Configured already: cmake --build runs the configuration again when a CMakeLists.txt or .cmake file changed.
if exist "%BUILDDIR%\CMakeCache.txt" if "%FORCE%"=="0" goto configured
cmake -S . -B "%BUILDDIR%" %GEN% -DCMAKE_BUILD_TYPE=%CONFIG% >nul || (
    echo Configuration failed - cleaning %BUILDDIR% and trying again with the full log:
    rmdir /s /q "%BUILDDIR%" 2>nul
    cmake -S . -B "%BUILDDIR%" %GEN% -DCMAKE_BUILD_TYPE=%CONFIG% || ( echo ERROR: CMake configuration. & exit /b 1 )
)
:configured
cmake --build "%BUILDDIR%" --config %CONFIG% || ( echo ERROR: compiling C++. & exit /b 1 )

rem With Ninja binaries land in build\<Config>\bin, with the VS generator in build\<Config>\bin\<Config>.
set "BIN=%BUILDDIR%\bin"
if exist "%BIN%\%CONFIG%\editor.exe" set "BIN=%BIN%\%CONFIG%"
rem The SDK: what package authors (and the editor, for project packages with C++) build against.
cmake --install "%BUILDDIR%" --prefix "%BUILDDIR%\sdk" --config %CONFIG% >nul || ( echo ERROR: installing the SDK ^(%BUILDDIR%\sdk^). & exit /b 1 )
echo.
echo Done: %BIN%  ^(SDK: %BUILDDIR%\sdk^)

if /i "%ACTION%"=="test" (
    echo.
    echo === Tests ===
    rem a package built outside the engine, against the SDK (tests\sdk_project)
    set "SDKPROJ=%CD%\%BUILDDIR%\sdk-test"
    if exist "!SDKPROJ!" rmdir /s /q "!SDKPROJ!"
    xcopy /e /i /q tests\sdk_project "!SDKPROJ!" >nul
    call scripts\build-package.bat "!SDKPROJ!\Packages\com.example.hello\Native" "!SDKPROJ!\Library\PackageBuilds\com.example.hello\obj" "!SDKPROJ!\Library\PackageBuilds\com.example.hello" %CONFIG% "%CD%\%BUILDDIR%\sdk\cmake" >"%BUILDDIR%\sdk-test.log" 2>&1 || ( type "%BUILDDIR%\sdk-test.log" & echo ERROR: package built against the SDK. & exit /b 1 )
    "%BIN%\engine_tests.exe" --sdk-project "!SDKPROJ!" || exit /b 1
    rem content packages ^(.mepak^) and the virtual file system of game builds
    "%BIN%\content_package_tests.exe" || exit /b 1
    rem prefab instances and nested prefabs
    "%BIN%\prefab_tests.exe" || exit /b 1
    rem the package registry and signed packages
    "%BIN%\package_registry_tests.exe" || exit /b 1
    rem accounts with .NET: package me.auth's C# behind the netcode (play mode, dev accounts, bans)
    "%BIN%\managed_auth_tests.exe" || exit /b 1
    rem the editor's tool registry and MCP server (AI assistants)
    "%BIN%\editor_tools_tests.exe" || exit /b 1
    rem undo / redo of every window: the editor opens a new project in %TEMP%, changes a value in each window and
    rem checks Ctrl+Z / Ctrl+Y. It needs a GPU and a desktop: ME_TEST_SKIP_EDITOR=1 skips it.
    if not "%ME_TEST_SKIP_EDITOR%"=="1" (
        start "" /wait "%BIN%\editor.exe" --self-test undo --report "%CD%\%BUILDDIR%\undo-selftest.json"
        if errorlevel 1 ( echo ERROR: undo in the editor's windows, report: %BUILDDIR%\undo-selftest.json & exit /b 1 )
        echo Undo in the editor's windows: OK
        rem the agent mode: the editor in the background ^(no window^) driven through MCP ^(docs\design\agent-mode.md^)
        start "" /wait "%BIN%\editor.exe" --self-test agent --report "%CD%\%BUILDDIR%\agent-selftest.json"
        if errorlevel 1 ( echo ERROR: background agent mode, report: %BUILDDIR%\agent-selftest.json & exit /b 1 )
        echo Background agent mode: OK
    )
    rem Frame Debugger coverage: every pass, resource and pipeline of every effect readable by the debugger
    rem ^(names, labels, no native commands, GPU times^), pass groups and the tree, and the stress test of the
    rem window's operations ^(replays, previews, pixel history, limits, many captures; --stress-full: every
    rem command^). Needs a GPU: ME_TEST_SKIP_GPU=1 skips it.
    if not "%ME_TEST_SKIP_GPU%"=="1" (
        "%BIN%\frame_capture_tests.exe" --stress || ( echo ERROR: Frame Debugger coverage ^(frame_capture_tests^) & exit /b 1 )
    )
    rem shader warm-up and the pipeline cache ^(docs\design\pipeline-cache.md^): the cache file always; with a GPU the cache
    rem between runs and the coverage test: after the warm-up no pipeline is made while render_bench's scenes are drawn
    "%BIN%\pipeline_cache_tests.exe" || ( echo ERROR: shader warm-up ^(pipeline_cache_tests^) & exit /b 1 )
    rem physics: bodies, surfaces, collision events, queries
    "%BIN%\physics_tests.exe" || exit /b 1
    "%BIN%\path_joint_tests.exe" || exit /b 1
    rem skeletal animation: pose math, .skel / .anim / skinned .mesh files
    "%BIN%\animation_tests.exe" || exit /b 1
    rem vehicles: driving, suspension, prediction over a simulated network
    "%BIN%\vehicle_tests.exe" || exit /b 1
    rem audio: event files, the panner, the engine mixing real .wav files (no sound card needed), Steam Audio
    "%BIN%\audio_tests.exe" || exit /b 1
    rem an audio effect of a project package ^(me.audio's sample Custom Effect^), built against the SDK and played through
    set "AUDIOPROJ=%CD%\%BUILDDIR%\audio-sample-test"
    if exist "!AUDIOPROJ!" rmdir /s /q "!AUDIOPROJ!"
    xcopy /e /i /q "packages\me.audio\Samples~\CustomEffect" "!AUDIOPROJ!" >nul
    call scripts\build-package.bat "!AUDIOPROJ!\Packages\com.example.audiogain\Native" "!AUDIOPROJ!\Library\PackageBuilds\com.example.audiogain\obj" "!AUDIOPROJ!\Library\PackageBuilds\com.example.audiogain" %CONFIG% "%CD%\%BUILDDIR%\sdk\cmake" >"%BUILDDIR%\audio-sample-test.log" 2>&1 || ( type "%BUILDDIR%\audio-sample-test.log" & echo BLAD: przykladowy pakiet z efektem audio. & exit /b 1 )
    "%BIN%\audio_tests.exe" --sample-package "!AUDIOPROJ!" || exit /b 1
    "%BIN%\steamaudio_tests.exe" || exit /b 1
    rem instruments ^(me.audio.music^): notes to the sample, tuning, voices, the sampler, SFZ import
    "%BIN%\music_tests.exe" || exit /b 1
    rem game UI: the document format, layout, styles, input, bindings (no window needed)
    "%BIN%\ui_tests.exe" || exit /b 1
    rem charts of the game UI: every kind drawn and rasterized on the CPU (image test)
    "%BIN%\chart_tests.exe" || exit /b 1
    rem water: the wave spectrum, determinism, height queries (the server's simulation)
    "%BIN%\water_tests.exe" || exit /b 1
    rem the deferred render path: settings, lighting paths, G-buffer packing ^(no GPU needed^)
    "%BIN%\deferred_tests.exe" || exit /b 1
    rem terrain: data and files, queries, the material's rules, volumes (embankment slopes), brushes
    "%BIN%\terrain_tests.exe" || exit /b 1
    rem terrain graphs: every node, determinism (any number of threads), no seams between neighbors, the cache
    "%BIN%\terrain_graph_tests.exe" || exit /b 1
    rem modeler: shapes, editing operations, booleans, .polymesh files, imported triangles to polygons
    "%BIN%\modeler_tests.exe" || exit /b 1
    rem navigation: baking (floor, ramp, stairs, wall, water), incremental bakes, files, queries, agents, determinism
    "%BIN%\navigation_tests.exe" || exit /b 1
    rem fast networked interactions: clock, input stream, prediction, actions, groups, judging, projectiles (scenarios)
    "%BIN%\realtime_tests.exe" || exit /b 1
    echo.
    echo === C# tests ^(database, prefs, accounts^) ===
    dotnet bin\tests\Engine.Managed.Tests.dll || exit /b 1
    echo.
    echo === Account service ^(templates\services\AccountService^) ===
    dotnet build tests\AccountService.Tests -c %CONFIG% -nologo -v:minimal || exit /b 1
    dotnet bin\tests\AccountService\AccountService.Tests.dll || exit /b 1
    echo.
    echo === The tutorials' code ^(docs\tutorials^) as a game project ===
    dotnet build tests\TutorialSnippets -c %CONFIG% -nologo -v:minimal || exit /b 1
    dotnet bin\tests\TutorialSnippets\TutorialSnippets.dll "%CD%" || exit /b 1
)
if /i "%ACTION%"=="editor" (
    echo.
    echo === Editor ===
    start "Multi Engine Editor" "%BIN%\editor.exe" !EDITORARGS!
)
exit /b 0

rem ---------------------------------------------------------------- the engine for the browser (Emscripten)
:web
echo.
echo === C++ for the browser (Emscripten) ===
if defined EMSDK if exist "%EMSDK%\emsdk_env.bat" call "%EMSDK%\emsdk_env.bat" >nul 2>nul
where emcc >nul 2>nul || ( echo ERROR: Emscripten not found: set EMSDK to the emsdk folder ^(e.g. set EMSDK=D:\Apps\emsdk^) or add emcc to PATH. & exit /b 1 )
set "WEBTESTS=OFF"
if /i "%WEBTEST%"=="1" set "WEBTESTS=ON"
call emcmake cmake -S . -B build\web -G Ninja -DCMAKE_BUILD_TYPE=Release -DME_BUILD_TESTS=%WEBTESTS% || exit /b 1
if "%WEBTESTS%"=="ON" ( cmake --build build\web || exit /b 1 ) else ( cmake --build build\web --target MultiEngineWeb me_web_probe || exit /b 1 )
echo.
echo Done: build\web\bin (MultiEngineWeb.o for game builds; me_web_probe.html: serve the folder over http and open it in a browser with WebGPU)
if "%WEBTESTS%"=="ON" ( ctest --test-dir build\web --output-on-failure || exit /b 1 )
exit /b 0

rem ---------------------------------------------------------------- helpers
rem call :changed <stamp> <tag> "<inputs>" "<outputs>": errorlevel 3 when the step can be skipped, anything else when it must run
rem (scripts\changed.ps1). Always 0 with "force" or when PowerShell is missing.
:changed
if "%FORCE%"=="1" exit /b 0
where powershell >nul 2>nul || exit /b 0
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\changed.ps1" -Stamp "%~1" -Tag "%~2" -Inputs "%~3" -Outputs "%~4"
exit /b %errorlevel%
