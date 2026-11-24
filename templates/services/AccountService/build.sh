#!/bin/sh
# Builds the account service into out/ (dotnet publish), like build.bat. Run: cd out && dotnet AccountService.dll
set -e
cd "$(dirname "$0")"
dotnet publish AccountService.csproj -c Release -o out -nologo -v:minimal
echo "Built: out/AccountService.dll (development: ASPNETCORE_ENVIRONMENT=Development dotnet out/AccountService.dll)"
