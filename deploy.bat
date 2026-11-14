@echo off
rem ===========================================================================
rem  Multi Engine - paczka silnika do udostepnienia (Windows x64)
rem
rem    deploy.bat                 build.bat release + paczka w dist\ (folder i .zip)
rem    deploy.bat nobuild         bez budowania: pakuje to, co jest w build\Release
rem    deploy.bat nozip           bez .zip (sam folder, np. do szybkiego sprawdzenia)
rem
rem  Wynik: dist\MultiEngine-<wersja>-<commit>-windows-x64\ oraz ten sam folder w .zip.
rem  To zainstalowany silnik (cmake --install, zob. cmake\Sdk.cmake): edytor, GameServer,
rem  GameClient, biblioteki pakietow, C#, shadery, kompilator shaderow, szablony, dokumentacja
rem  i SDK do pakietow C++. Bez zrodel. Edytor sam wykrywa, ze dziala z takiej kopii
rem  (installedEngineDir() w editor\include\me\editor\Platform.h), wiec folder mozna
rem  rozpakowac gdziekolwiek. Odbiorca potrzebuje tylko .NET 8 SDK i karty z Vulkanem 1.3
rem  (szczegoly w scripts\deploy\PIERWSZE-KROKI.txt, ktory trafia do paczki).
rem ===========================================================================
setlocal EnableDelayedExpansion
cd /d "%~dp0"

set "BUILD=1"
set "ZIP=1"
:args
if "%~1"=="" goto args_done
if /i "%~1"=="nobuild" ( set "BUILD=0" & shift & goto args )
if /i "%~1"=="nozip"   ( set "ZIP=0"   & shift & goto args )
echo Nieznany argument: %~1
exit /b 2
:args_done

rem ---------------------------------------------------------------- wersja
set "VERSION="
for /f "tokens=3" %%v in ('findstr /b /c:"project(MultiEngine VERSION" CMakeLists.txt') do set "VERSION=%%v"
if not defined VERSION set "VERSION=0.0.0"
set "COMMIT="
for /f %%c in ('git rev-parse --short HEAD 2^>nul') do set "COMMIT=-%%c"
git diff --quiet HEAD 2>nul || if defined COMMIT set "COMMIT=!COMMIT!-zmiany"
set "NAME=MultiEngine-%VERSION%%COMMIT%-windows-x64"
set "OUT=%CD%\dist\%NAME%"
echo Paczka: %NAME%

rem ---------------------------------------------------------------- build
if "%BUILD%"=="1" (
    echo.
    echo === [1/4] build.bat release ===
    call "%~dp0build.bat" release || ( echo BLAD: budowanie silnika nie powiodlo sie. & exit /b 1 )
)
if not exist "build\Release\bin\editor.exe" ( echo BLAD: brak build\Release\bin\editor.exe - uruchom deploy.bat bez "nobuild". & exit /b 1 )
if not exist "bin\managed\Engine.Managed.dll" ( echo BLAD: brak bin\managed\Engine.Managed.dll - uruchom deploy.bat bez "nobuild". & exit /b 1 )

rem ---------------------------------------------------------------- Visual Studio: cmake i biblioteki uruchomieniowe MSVC
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if defined VSDIR if exist "%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" set "PATH=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%"
where cmake >nul 2>nul || ( echo BLAD: nie znaleziono cmake. & exit /b 1 )

rem ---------------------------------------------------------------- instalacja
echo.
echo === [2/4] Instalacja silnika do dist\%NAME% ===
if exist "%OUT%" rmdir /s /q "%OUT%"
if exist "%OUT%" ( echo BLAD: nie moge usunac %OUT% - czy edytor z paczki jest uruchomiony? & exit /b 1 )
cmake --install build\Release --prefix "%OUT%" --config Release >"build\Release\deploy-install.log" 2>&1 || (
    type "build\Release\deploy-install.log"
    echo BLAD: cmake --install.
    exit /b 1
)
for %%f in (cmake\MultiEngineConfig.cmake bin\editor.exe bin\GameServer.exe bin\GameClient.exe bin\managed\Engine.Managed.dll bin\slang\slangc.exe templates\project) do (
    if not exist "%OUT%\%%f" ( echo BLAD: w paczce brakuje %%f & exit /b 1 )
)
if not exist "%OUT%\bin\shaders\*.spv" ( echo BLAD: w paczce brakuje skompilowanych shaderow ^(bin\shaders^). & exit /b 1 )

rem ---------------------------------------------------------------- biblioteki MSVC obok exe (na komputerach bez Visual C++ Redistributable)
echo.
echo === [3/4] Biblioteki uruchomieniowe MSVC i pliki startowe ===
set "CRT="
if defined VSDIR for /f "delims=" %%d in ('dir /b /ad /o-n "%VSDIR%\VC\Redist\MSVC" 2^>nul') do (
    if not defined CRT for /d %%c in ("%VSDIR%\VC\Redist\MSVC\%%d\x64\Microsoft.VC*.CRT") do set "CRT=%%c"
)
if defined CRT (
    copy /y "!CRT!\*.dll" "%OUT%\bin\" >nul && echo MSVC: !CRT!
) else (
    echo UWAGA: nie znaleziono bibliotek MSVC ^(VC\Redist^) - odbiorca musi miec zainstalowany Visual C++ Redistributable x64.
)
copy /y "scripts\deploy\MultiEngine.bat" "%OUT%\" >nul || exit /b 1
copy /y "scripts\deploy\PIERWSZE-KROKI.txt" "%OUT%\" >nul || exit /b 1
>"%OUT%\VERSION.txt" (
    echo Multi Engine %VERSION%%COMMIT%
    echo Zbudowano: %DATE% %TIME%
)

rem ---------------------------------------------------------------- zip
if "%ZIP%"=="1" (
    echo.
    echo === [4/4] Archiwum .zip ===
    if exist "dist\%NAME%.zip" del /q "dist\%NAME%.zip"
    rem The tar of Windows (bsdtar) writes zip; a GNU tar earlier in PATH (Git Bash) would write a plain tar.
    "%SystemRoot%\System32\tar.exe" -a -c -f "dist\%NAME%.zip" -C dist "%NAME%" || ( echo BLAD: tworzenie dist\%NAME%.zip. & exit /b 1 )
    for %%z in ("dist\%NAME%.zip") do set /a "ZIPMB=%%~zz / 1048576"
    echo Gotowe: dist\%NAME%.zip ^(!ZIPMB! MB^)
) else (
    echo.
    echo Gotowe: dist\%NAME%
)
echo Odbiorca: rozpakuj, uruchom MultiEngine.bat ^(wymagania w PIERWSZE-KROKI.txt^).
exit /b 0
