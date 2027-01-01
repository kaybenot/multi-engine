@echo off
rem ===========================================================================
rem  Multi Engine - a package of the engine to share (Windows x64)
rem
rem    deploy.bat                 build.bat release + a package in dist\ (folder and .zip)
rem    deploy.bat nobuild         no build: packages what is in build\Release
rem    deploy.bat nozip           no .zip (the folder alone, e.g. for a quick check)
rem
rem  Result: dist\MultiEngine-<version>-<commit>-windows-x64\ and the same folder as a .zip.
rem  It is the installed engine (cmake --install, see cmake\Sdk.cmake): the editor, GameServer,
rem  GameClient, package libraries, C#, shaders, the shader compiler, templates, documentation
rem  and the SDK for C++ packages. No sources. The editor detects that it runs from such a copy
rem  (installedEngineDir() in editor\include\me\editor\Platform.h), so the folder can be
rem  unpacked anywhere. The recipient needs only the .NET 11 SDK and a GPU with Vulkan 1.1+
rem  (details in scripts\deploy\FIRST-STEPS.txt, which goes into the package).
rem ===========================================================================
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "BUILD=1"
set "ZIP=1"
:args
if "%~1"=="" goto args_done
if /i "%~1"=="nobuild" ( set "BUILD=0" & shift & goto args )
if /i "%~1"=="nozip"   ( set "ZIP=0"   & shift & goto args )
echo Unknown argument: %~1
exit /b 2
:args_done

rem ---------------------------------------------------------------- version
set "VERSION="
for /f "tokens=3" %%v in ('findstr /b /c:"project(MultiEngine VERSION" CMakeLists.txt') do set "VERSION=%%v"
if not defined VERSION set "VERSION=0.0.0"
set "COMMIT="
for /f %%c in ('git rev-parse --short HEAD 2^>nul') do set "COMMIT=-%%c"
git diff --quiet HEAD 2>nul || if defined COMMIT set "COMMIT=!COMMIT!-dirty"
set "NAME=MultiEngine-%VERSION%%COMMIT%-windows-x64"
set "OUT=%CD%\dist\%NAME%"
echo Package: %NAME%

rem ---------------------------------------------------------------- build
if "%BUILD%"=="1" (
    echo.
    echo === [1/4] build.bat release ===
    call "%~dp0build.bat" release || ( echo ERROR: building the engine failed. & exit /b 1 )
)
if not exist "build\Release\bin\editor.exe" ( echo ERROR: build\Release\bin\editor.exe is missing - run deploy.bat without "nobuild". & exit /b 1 )
if not exist "bin\managed\Engine.Managed.dll" ( echo ERROR: bin\managed\Engine.Managed.dll is missing - run deploy.bat without "nobuild". & exit /b 1 )

rem ---------------------------------------------------------------- Visual Studio: cmake and the MSVC runtime libraries
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if defined VSDIR if exist "%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" set "PATH=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%"
where cmake >nul 2>nul || ( echo ERROR: cmake not found. & exit /b 1 )

rem ---------------------------------------------------------------- install
echo.
echo === [2/4] Installing the engine into dist\%NAME% ===
if exist "%OUT%" rmdir /s /q "%OUT%"
if exist "%OUT%" ( echo ERROR: cannot delete %OUT% - is the editor from the package running? & exit /b 1 )
cmake --install build\Release --prefix "%OUT%" --config Release >"build\Release\deploy-install.log" 2>&1 || (
    type "build\Release\deploy-install.log"
    echo ERROR: cmake --install.
    exit /b 1
)
for %%f in (cmake\MultiEngineConfig.cmake bin\editor.exe bin\GameServer.exe bin\GameClient.exe bin\managed\Engine.Managed.dll bin\slang\slangc.exe templates\project) do (
    if not exist "%OUT%\%%f" ( echo ERROR: the package is missing %%f & exit /b 1 )
)
if exist "%OUT%\bin\me.graphics.webgpu.dll" if not exist "%OUT%\bin\webgpu_dawn.dll" ( echo ERROR: the package is missing bin\webgpu_dawn.dll & exit /b 1 )
if not exist "%OUT%\bin\shaders\*.spv" ( echo ERROR: the package is missing the compiled shaders ^(bin\shaders^). & exit /b 1 )

rem ---------------------------------------------------------------- MSVC libraries next to the exe (for computers without the Visual C++ Redistributable)
echo.
echo === [3/4] MSVC runtime libraries and start files ===
set "CRT="
if defined VSDIR for /f "delims=" %%d in ('dir /b /ad /o-n "%VSDIR%\VC\Redist\MSVC" 2^>nul') do (
    if not defined CRT for /d %%c in ("%VSDIR%\VC\Redist\MSVC\%%d\x64\Microsoft.VC*.CRT") do set "CRT=%%c"
)
if defined CRT (
    copy /y "!CRT!\*.dll" "%OUT%\bin\" >nul && echo MSVC: !CRT!
) else (
    echo WARNING: MSVC libraries not found ^(VC\Redist^) - the recipient needs the Visual C++ Redistributable x64 installed.
)
copy /y "scripts\deploy\MultiEngine.bat" "%OUT%\" >nul || exit /b 1
copy /y "scripts\deploy\FIRST-STEPS.txt" "%OUT%\" >nul || exit /b 1
>"%OUT%\VERSION.txt" (
    echo Multi Engine %VERSION%%COMMIT%
    echo Built: %DATE% %TIME%
)

rem ---------------------------------------------------------------- zip
if "%ZIP%"=="1" (
    echo.
    echo === [4/4] .zip archive ===
    if exist "dist\%NAME%.zip" del /q "dist\%NAME%.zip"
    rem The tar of Windows (bsdtar) writes zip; a GNU tar earlier in PATH (Git Bash) would write a plain tar.
    "%SystemRoot%\System32\tar.exe" -a -c -f "dist\%NAME%.zip" -C dist "%NAME%" || ( echo ERROR: creating dist\%NAME%.zip. & exit /b 1 )
    for %%z in ("dist\%NAME%.zip") do set /a "ZIPMB=%%~zz / 1048576"
    echo Done: dist\%NAME%.zip ^(!ZIPMB! MB^)
) else (
    echo.
    echo Done: dist\%NAME%
)
echo Recipient: unpack, run MultiEngine.bat ^(requirements in FIRST-STEPS.txt^).
exit /b 0
