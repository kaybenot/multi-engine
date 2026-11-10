@echo off
rem ===========================================================================
rem  Multi Engine - builds the native (C++) code of one package against the engine's SDK.
rem  The editor runs it for project packages with a Native\ folder (Package Manager > Build).
rem
rem    build-package.bat <source> <build> <output> <Debug|Release> <sdk cmake folder>
rem
rem    <source>   folder with the package's CMakeLists.txt (Packages\<id>\Native)
rem    <build>    CMake build folder (Library\PackageBuilds\<id>\obj)
rem    <output>   where the libraries go (Library\PackageBuilds\<id>)
rem    <config>   the configuration of the engine (Debug / Release): they must match
rem    <sdk>      folder of MultiEngineConfig.cmake
rem
rem  Needs the same compiler as the engine (MSVC: Visual Studio 2022 or its Build Tools).
rem ===========================================================================
setlocal EnableDelayedExpansion
set "SRC=%~1"
set "BLD=%~2"
set "OUT=%~3"
set "CONFIG=%~4"
set "SDK=%~5"
if "%SDK%"=="" ( echo usage: build-package.bat source build output config sdk & exit /b 2 )

where cl >nul 2>nul && goto have_msvc
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo ERROR: Visual Studio / Build Tools not found ^(vswhere.exe^). & exit /b 1 )
set "VSDIR="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR ( echo ERROR: Visual Studio has no C++ tools ^("MSVC x64/x86 build tools"^). & exit /b 1 )
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || ( echo ERROR: vcvars64.bat & exit /b 1 )
:have_msvc
set "RC="
set "Platform="
if defined VSINSTALLDIR if exist "%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" (
    set "PATH=%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;!PATH!"
)
set "GEN="
where ninja >nul 2>nul && set "GEN=-G Ninja"
cmake -S "%SRC%" -B "%BLD%" %GEN% -DCMAKE_BUILD_TYPE=%CONFIG% "-DMultiEngine_DIR=%SDK%" "-DME_BIN_DIR=%OUT%" "-DME_LIB_DIR=%BLD%\lib" || exit /b 1
cmake --build "%BLD%" --config %CONFIG% || exit /b 1
exit /b 0
