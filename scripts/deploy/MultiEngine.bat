@echo off
rem Multi Engine - starts the editor from this package (arguments go to the editor, e.g. --project D:\Games\MyGame).
setlocal
cd /d "%~dp0"

rem The editor compiles games' C# scripts with "dotnet build", so it needs the .NET SDK (not just the runtime), 11 or newer.
set "HAVE_SDK="
for /f "tokens=1 delims=." %%v in ('dotnet --list-sdks 2^>nul') do if %%v GEQ 11 set "HAVE_SDK=1"
if not defined HAVE_SDK (
    echo Multi Engine needs the .NET SDK, version 11 or newer ^(not just the runtime^).
    echo Opening the download page: https://dotnet.microsoft.com/download/dotnet/11.0
    echo After installing it, run MultiEngine.bat again.
    start "" "https://dotnet.microsoft.com/download/dotnet/11.0"
    pause
    exit /b 1
)

start "Multi Engine" "%~dp0bin\editor.exe" %*
