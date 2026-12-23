@echo off
rem Builds the account service into out\ (dotnet publish). Needs the .NET 11+ SDK, no IDE.
setlocal
cd /d "%~dp0"
where dotnet >nul 2>nul || ( echo ERROR: dotnet not found. Install the .NET 11 SDK. & exit /b 1 )
dotnet publish AccountService.csproj -c Release -o out -nologo -v:minimal || ( echo ERROR: the build failed. & exit /b 1 )
echo.
echo Built: out\AccountService.dll  (run.bat starts it)
