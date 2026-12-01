@echo off
rem Shared setup for the headless libobs programs (GPU test, benchmark).
rem CALL this from a script that already did SETLOCAL. Sets:
rem   ROOT     repo root
rem   RUNTIME  OBS runtime dir (obs.dll, libobs-d3d11.dll); run programs from here
rem   PATH     prepended with RUNTIME and obs-deps\bin
rem Exits with ERRORLEVEL 1 if something is missing.
rem
rem libobs looks for its data at ..\..\data\libobs relative to the working
rem directory. The D3D11 renderer is not built by the template; build it once:
rem   cmake --build .deps\obs-studio-<ver>\build_x64 --target libobs-d3d11 --config Release

for %%I in ("%~dp0..") do set "ROOT=%%~fI"

set "OBS_SRC="
for /d %%D in ("%ROOT%\.deps\obs-studio-*") do set "OBS_SRC=%%~fD"
set "DEPS="
for /d %%D in ("%ROOT%\.deps\obs-deps-*-x64") do (
    echo %%~nxD| findstr /i "qt6" >nul || set "DEPS=%%~fD"
)
if not defined OBS_SRC (
    echo OBS sources not found in %ROOT%\.deps. Run "cmake --preset windows-x64" first.
    exit /b 1
)
if not defined DEPS (
    echo obs-deps not found in %ROOT%\.deps. Run "cmake --preset windows-x64" first.
    exit /b 1
)

set "RUNTIME=%OBS_SRC%\build_x64\rundir\Release\bin\64bit"
if not exist "%RUNTIME%\libobs-d3d11.dll" (
    echo libobs-d3d11.dll missing in %RUNTIME%. Build target libobs-d3d11 first ^(see header^).
    exit /b 1
)

set "PATH=%RUNTIME%;%DEPS%\bin;%PATH%"
exit /b 0
