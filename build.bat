@echo off
rem ===========================================================================
rem  Multi Engine - budowanie silnika i edytora ze zrodel, bez IDE
rem
rem    build.bat                  silnik C# + C++ (Release): edytor, GameServer, GameClient, testy
rem    build.bat debug            to samo w Debug (kilka razy wolniejszy edytor: do debugowania silnika)
rem    build.bat test             buduje i uruchamia testy silnika (C++ i C#, kod z tutoriali, undo w oknach edytora; testy bazy danych C#
rem                               ida tez na PostgreSQL / MySQL, gdy ustawione sa ME_TEST_POSTGRES / ME_TEST_MYSQL).
rem                               Testy ida domyslnie w Debug (asercje silnika wlaczone): build.bat release test - w Release
rem    build.bat editor [args]    buduje i uruchamia edytor (np. --project D:\Gry\MojaGra)
rem
rem  Release jest domyslny, zeby edytor uruchamiany na co dzien byl tym szybkim; edytor Debug ma "[Debug]" w tytule okna.
rem    build.bat clean            usuwa build\ i bin\
rem    build.bat web              proba renderera w przegladarce (Emscripten, WebGPU przegladarki): build\web\me_web_probe.html;
rem                               wymaga emsdk (zmienna EMSDK albo emcc w PATH) i shaderow .wgsl z wczesniejszego builda
rem                               (packages\me.graphics.webgpu\web\CMakeLists.txt)
rem
rem  Po kazdym budowaniu w build\<Config>\sdk powstaje SDK silnika (cmake --install): naglowki,
rem  biblioteki i find_package(MultiEngine) - z niego edytor buduje package C++ projektow, a autorzy
rem  package moga budowac swoje biblioteki bez zrodel silnika (scripts\build-package.bat).
rem
rem  Przy kazdym budowaniu powstaje tez dokumentacja API: bin\docs\index.html
rem
rem  Gry (projekty) nie sa czescia silnika: ich skrypty i buildy robi edytor.
rem
rem  Wymaga: .NET 8+ SDK, CMake 3.20+, kompilator MSVC (Visual Studio 2022
rem  albo darmowe "Build Tools for Visual Studio 2022" z komponentem C++).
rem  Ninja jest uzywany jesli jest dostepny (VS Build Tools go zawiera).
rem ===========================================================================
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "CONFIG="
set "ACTION=build"
set "EDITORARGS="
:args
if "%~1"=="" goto args_done
if /i "%~1"=="release" ( set "CONFIG=Release" & shift & goto args )
if /i "%~1"=="debug"   ( set "CONFIG=Debug"   & shift & goto args )
if /i "%~1"=="test"    ( set "ACTION=test"    & shift & goto args )
if /i "%~1"=="clean"   ( set "ACTION=clean"   & shift & goto args )
if /i "%~1"=="web"     ( set "ACTION=web"     & shift & goto args )
if /i "%~1"=="editor"  ( set "ACTION=editor"  & shift & goto collect_editor )
echo Nieznany argument: %~1
exit /b 2
:collect_editor
if "%~1"=="" goto args_done
set "EDITORARGS=!EDITORARGS! %1"
shift
goto collect_editor
:args_done
rem No configuration given: Release, except for the tests (Debug: the engine's assertions are on).
if not defined CONFIG (
    if /i "%ACTION%"=="test" ( set "CONFIG=Debug" ) else ( set "CONFIG=Release" )
)

if /i "%ACTION%"=="clean" (
    if exist build rmdir /s /q build
    if exist bin rmdir /s /q bin
    echo Wyczyszczono.
    exit /b 0
)

rem The web probe needs no C# and no MSVC compiler, only CMake and Ninja (found below with MSVC).
if /i "%ACTION%"=="web" goto msvc

rem ---------------------------------------------------------------- C#
echo.
echo === [1/3] C# silnika (dotnet build, %CONFIG%) ===
where dotnet >nul 2>nul || ( echo BLAD: nie znaleziono dotnet w PATH. Zainstaluj .NET 8 SDK. & exit /b 1 )
dotnet build managed\MultiEngine.sln -c %CONFIG% -nologo -v:minimal || ( echo BLAD: kompilacja C# silnika nie powiodla sie. & exit /b 1 )
rem Documentation site (bin\docs) from the /// comments of Engine.Managed + docs\manual. Not fatal.
dotnet bin\tools\Engine.Tools.dll docs || echo UWAGA: nie udalo sie wygenerowac dokumentacji ^(bin\docs^).

rem ---------------------------------------------------------------- MSVC
:msvc
echo.
echo === [2/3] Srodowisko MSVC ===
where cl >nul 2>nul && goto have_msvc
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo BLAD: nie znaleziono Visual Studio / Build Tools ^(vswhere.exe^). & exit /b 1 )
set "VSDIR="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR ( echo BLAD: Visual Studio jest, ale bez narzedzi C++ ^(komponent "MSVC x64/x86 build tools"^). & exit /b 1 )
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || ( echo BLAD: vcvars64.bat & exit /b 1 )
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
where cmake >nul 2>nul || ( echo BLAD: nie znaleziono cmake. & exit /b 1 )
set "BUILDDIR=build\%CONFIG%"
set "GEN="
where ninja >nul 2>nul && set "GEN=-G Ninja"
cmake --version | findstr /b "cmake"
cmake -S . -B "%BUILDDIR%" %GEN% -DCMAKE_BUILD_TYPE=%CONFIG% >nul || (
    echo Konfiguracja nieudana - czyszcze %BUILDDIR% i probuje jeszcze raz z pelnym logiem:
    rmdir /s /q "%BUILDDIR%" 2>nul
    cmake -S . -B "%BUILDDIR%" %GEN% -DCMAKE_BUILD_TYPE=%CONFIG% || ( echo BLAD: konfiguracja CMake. & exit /b 1 )
)
cmake --build "%BUILDDIR%" --config %CONFIG% || ( echo BLAD: kompilacja C++. & exit /b 1 )

rem With Ninja binaries land in build\<Config>\bin, with the VS generator in build\<Config>\bin\<Config>.
set "BIN=%BUILDDIR%\bin"
if exist "%BIN%\%CONFIG%\editor.exe" set "BIN=%BIN%\%CONFIG%"
rem The SDK: what package authors (and the editor, for project packages with C++) build against.
cmake --install "%BUILDDIR%" --prefix "%BUILDDIR%\sdk" --config %CONFIG% >nul || ( echo BLAD: instalacja SDK ^(%BUILDDIR%\sdk^). & exit /b 1 )
echo.
echo Gotowe: %BIN%  ^(SDK: %BUILDDIR%\sdk^)

if /i "%ACTION%"=="test" (
    echo.
    echo === Testy ===
    rem a package built outside the engine, against the SDK (tests\sdk_project)
    set "SDKPROJ=%CD%\%BUILDDIR%\sdk-test"
    if exist "!SDKPROJ!" rmdir /s /q "!SDKPROJ!"
    xcopy /e /i /q tests\sdk_project "!SDKPROJ!" >nul
    call scripts\build-package.bat "!SDKPROJ!\Packages\com.example.hello\Native" "!SDKPROJ!\Library\PackageBuilds\com.example.hello\obj" "!SDKPROJ!\Library\PackageBuilds\com.example.hello" %CONFIG% "%CD%\%BUILDDIR%\sdk\cmake" >"%BUILDDIR%\sdk-test.log" 2>&1 || ( type "%BUILDDIR%\sdk-test.log" & echo BLAD: package z SDK. & exit /b 1 )
    "%BIN%\engine_tests.exe" --sdk-project "!SDKPROJ!" || exit /b 1
    rem accounts with .NET: package me.auth's C# behind the netcode (play mode, dev accounts, bans)
    "%BIN%\managed_auth_tests.exe" || exit /b 1
    rem the editor's tool registry and MCP server (AI assistants)
    "%BIN%\editor_tools_tests.exe" || exit /b 1
    rem undo / redo of every window: the editor opens a new project in %TEMP%, changes a value in each window and
    rem checks Ctrl+Z / Ctrl+Y. It needs a GPU and a desktop: ME_TEST_SKIP_EDITOR=1 skips it.
    if not "%ME_TEST_SKIP_EDITOR%"=="1" (
        start "" /wait "%BIN%\editor.exe" --self-test undo --report "%CD%\%BUILDDIR%\undo-selftest.json"
        if errorlevel 1 ( echo BLAD: undo w oknach edytora, raport: %BUILDDIR%\undo-selftest.json & exit /b 1 )
        echo Undo w oknach edytora: OK
        rem the agent mode: the editor in the background ^(no window^) driven through MCP ^(docs\design\agent-mode.md^)
        start "" /wait "%BIN%\editor.exe" --self-test agent --report "%CD%\%BUILDDIR%\agent-selftest.json"
        if errorlevel 1 ( echo BLAD: tryb agenta w tle, raport: %BUILDDIR%\agent-selftest.json & exit /b 1 )
        echo Tryb agenta w tle: OK
    )
    rem Frame Debugger coverage: every pass, resource and pipeline of every effect readable by the debugger
    rem ^(names, labels, no native commands, GPU times^), pass groups and the tree, and the stress test of the
    rem window's operations ^(replays, previews, pixel history, limits, many captures; --stress-full: every
    rem command^). Needs a GPU: ME_TEST_SKIP_GPU=1 skips it.
    if not "%ME_TEST_SKIP_GPU%"=="1" (
        "%BIN%\frame_capture_tests.exe" --stress || ( echo BLAD: pokrycie Frame Debuggera ^(frame_capture_tests^) & exit /b 1 )
    )
    rem shader warm-up and the pipeline cache ^(docs\design\pipeline-cache.md^): the cache file always; with a GPU the cache
    rem between runs and the coverage test: after the warm-up no pipeline is made while render_bench's scenes are drawn
    "%BIN%\pipeline_cache_tests.exe" || ( echo BLAD: rozgrzewanie shaderow ^(pipeline_cache_tests^) & exit /b 1 )
    rem skeletal animation: pose math, .skel / .anim / skinned .mesh files
    "%BIN%\animation_tests.exe" || exit /b 1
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
    echo === Testy C# ^(baza danych, prefs, konta^) ===
    dotnet bin\tests\Engine.Managed.Tests.dll || exit /b 1
    echo.
    echo === Usluga kont ^(templates\services\AccountService^) ===
    dotnet build tests\AccountService.Tests -c %CONFIG% -nologo -v:minimal || exit /b 1
    dotnet bin\tests\AccountService\AccountService.Tests.dll || exit /b 1
    echo.
    echo === Kod z tutoriali ^(docs\tutorials^) jako projekt gry ===
    dotnet build tests\TutorialSnippets -c %CONFIG% -nologo -v:minimal || exit /b 1
    dotnet bin\tests\TutorialSnippets\TutorialSnippets.dll "%CD%" || exit /b 1
)
if /i "%ACTION%"=="editor" (
    echo.
    echo === Edytor ===
    start "Multi Engine Editor" "%BIN%\editor.exe" !EDITORARGS!
)
exit /b 0

rem ---------------------------------------------------------------- web probe (Emscripten)
:web
echo.
echo === Proba w przegladarce (Emscripten) ===
if defined EMSDK if exist "%EMSDK%\emsdk_env.bat" call "%EMSDK%\emsdk_env.bat" >nul 2>nul
where emcc >nul 2>nul || ( echo BLAD: nie znaleziono Emscriptena: ustaw EMSDK na folder emsdk ^(np. set EMSDK=D:\Apps\emsdk^) albo dodaj emcc do PATH. & exit /b 1 )
if not exist "build\%CONFIG%\shaders\*.wgsl" ( echo BLAD: brak shaderow .wgsl w build\%CONFIG%\shaders: najpierw build.bat %CONFIG%. & exit /b 1 )
call emcmake cmake -S packages\me.graphics.webgpu\web -B build\web -G Ninja -DCMAKE_BUILD_TYPE=Release "-DME_SHADER_DIR=%CD%\build\%CONFIG%\shaders" || exit /b 1
cmake --build build\web || exit /b 1
echo.
echo Gotowe: build\web\me_web_probe.html  (serwer http w tym folderze, np. py -m http.server -d build\web, i przegladarka z WebGPU)
exit /b 0
