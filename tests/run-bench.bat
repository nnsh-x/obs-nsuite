@echo off
rem Benchmarks NSuite Blur against Composite Blur (if installed) in headless
rem libobs + D3D11. Close OBS first so it does not compete for the GPU.
rem Usage: run-bench.bat [--obs-dir DIR] [--config CONFIG]
rem   --obs-dir: OBS install holding obs-composite-blur
rem              (default: %NSUITE_OBS_DIR% if set, else C:\Program Files\obs-studio)
setlocal

rem Before the argument loop: shift also shifts %0, so %~dp0 changes after it.
set "HERE=%~dp0"
set "CONFIG=RelWithDebInfo"
set "OBS_DIR=C:\Program Files\obs-studio"
if defined NSUITE_OBS_DIR set "OBS_DIR=%NSUITE_OBS_DIR%"

:parse
if "%~1"=="" goto parsed
if /i "%~1"=="--obs-dir" (
    set "OBS_DIR=%~2"
    shift
    shift
    goto parse
)
if /i "%~1"=="--config" (
    set "CONFIG=%~2"
    shift
    shift
    goto parse
)
echo Unknown argument: %~1
exit /b 1
:parsed

call "%HERE%gpu-env.bat" || exit /b 1

set "EXE=%ROOT%\build_x64\%CONFIG%\blur-bench.exe"
set "PLUGIN=%ROOT%\build_x64\%CONFIG%\obs-nsuite.dll"
set "DATA=%ROOT%\data"
set "CB_DLL=%OBS_DIR%\obs-plugins\64bit\obs-composite-blur.dll"
set "CB_DATA=%OBS_DIR%\data\obs-plugins\obs-composite-blur"

pushd "%RUNTIME%"
if exist "%CB_DLL%" (
    "%EXE%" "%PLUGIN:\=/%" "%DATA:\=/%" "%CB_DLL:\=/%" "%CB_DATA:\=/%"
) else (
    echo Composite Blur not found at %CB_DLL%; measuring NSuite only.
    "%EXE%" "%PLUGIN:\=/%" "%DATA:\=/%"
)
set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
