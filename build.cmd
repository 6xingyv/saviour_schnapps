@echo off
setlocal
cd /d "%~dp0"
set "CMAKE_EXE="
for /f "delims=" %%i in ('where cmake.exe 2^>nul') do if not defined CMAKE_EXE set "CMAKE_EXE=%%i"
if not defined CMAKE_EXE (
    for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
    if not defined VS (
        echo Visual Studio 2022 was not found.
        exit /b 1
    )
)
if not defined CMAKE_EXE set "CMAKE_EXE=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE_EXE%" (
    echo CMake 3.24 or newer is required.
    exit /b 1
)
for %%i in ("%CMAKE_EXE%") do set "CTEST_EXE=%%~dpictest.exe"

if "%~1"=="" goto release
if /i "%~1"=="release" goto release
if /i "%~1"=="debug" goto debug
if /i "%~1"=="check" goto check
echo Usage: build.cmd [release^|debug^|check]
exit /b 2

:release
"%CMAKE_EXE%" --preset windows-x64 || exit /b 1
"%CMAKE_EXE%" --build --preset release || exit /b 1
copy /y "build\cmake\windows-x64\Release\SaviourSchnapps.asi" "build\SaviourSchnapps.asi" >nul || exit /b 1
exit /b 0

:debug
"%CMAKE_EXE%" --preset windows-x64 || exit /b 1
"%CMAKE_EXE%" --build --preset debug || exit /b 1
exit /b 0

:check
"%CMAKE_EXE%" --preset windows-x64-tests || exit /b 1
"%CMAKE_EXE%" --build --preset check || exit /b 1
"%CTEST_EXE%" --preset check || exit /b 1
copy /y "build\cmake\windows-x64-tests\Release\SaviourSchnapps.asi" "build\SaviourSchnapps.asi" >nul || exit /b 1
exit /b 0
