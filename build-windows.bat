@echo off
rem Builds WorldThing on Windows with MSVC + Ninja.
rem Needs: Visual Studio 2022 (Build Tools) with the C++ workload, the Vulkan SDK, the .NET 10 SDK, CMake and Ninja.
rem Usage: build-windows.bat [Debug|RelWithDebInfo|Release]   (default RelWithDebInfo)
setlocal
set CONFIG=%~1
if "%CONFIG%"=="" set CONFIG=RelWithDebInfo

for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VSDIR=%%i
if not defined VSDIR (echo Visual Studio C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

if not defined VULKAN_SDK (
    for /d %%d in ("C:\VulkanSDK\*") do set VULKAN_SDK=%%d
)
if not defined VULKAN_SDK (echo Vulkan SDK not found & exit /b 1)

where ninja >nul 2>&1 || for /d %%d in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\Ninja-build.Ninja*") do set "PATH=%%d;%PATH%"

set BUILD_DIR=build
if /i not "%CONFIG%"=="Debug" set BUILD_DIR=build-rel
cmake -S "%~dp0." -B "%~dp0%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=%CONFIG% || exit /b 1
cmake --build "%~dp0%BUILD_DIR%" || exit /b 1
echo.
echo Built %~dp0%BUILD_DIR%\WorldThing.exe
