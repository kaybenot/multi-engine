@echo off
rem Starts the account service from out\ (build.bat first).
rem   run.bat          development: http://localhost:5080, mails into out\mail-outbox, a new signing key in out\keys
rem   run.bat prod     production: needs ACCOUNTS_SIGNING_KEY (or out\keys\signing.pem) and HTTPS in front
setlocal
cd /d "%~dp0out" || ( echo ERROR: no out\ folder: run build.bat first. & exit /b 1 )
set "ASPNETCORE_ENVIRONMENT=Development"
if /i "%~1"=="prod" set "ASPNETCORE_ENVIRONMENT=Production"
dotnet AccountService.dll
