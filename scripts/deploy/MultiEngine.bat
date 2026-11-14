@echo off
rem Multi Engine - uruchamia edytor z tej paczki (argumenty ida do edytora, np. --project D:\Gry\MojaGra).
setlocal
cd /d "%~dp0"

rem Edytor kompiluje skrypty C# gier przez "dotnet build", wiec potrzebny jest .NET SDK (nie sam runtime), 8 lub nowszy.
set "HAVE_SDK="
for /f "tokens=1 delims=." %%v in ('dotnet --list-sdks 2^>nul') do if %%v GEQ 8 set "HAVE_SDK=1"
if not defined HAVE_SDK (
    echo Multi Engine potrzebuje .NET SDK w wersji 8 lub nowszej ^(nie samego runtime^).
    echo Otwieram strone pobierania: https://dotnet.microsoft.com/download/dotnet/8.0
    echo Po instalacji uruchom MultiEngine.bat jeszcze raz.
    start "" "https://dotnet.microsoft.com/download/dotnet/8.0"
    pause
    exit /b 1
)

start "Multi Engine" "%~dp0bin\editor.exe" %*
