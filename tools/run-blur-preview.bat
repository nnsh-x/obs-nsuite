@echo off
rem Builds a side-by-side comparison of the masking fill modes (CPU reference).
rem Usage: run-blur-preview.bat [--input IMAGE --rect X Y W H] [--zoom N] [--radii LIST] [--out DIR]
rem   default --out: build_x64\preview. Without --input a synthetic scene is used.
setlocal

for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "CONFIG=RelWithDebInfo"
set "EXE=%ROOT%\build_x64\%CONFIG%\blur-preview.exe"

set "QT="
for /d %%D in ("%ROOT%\.deps\obs-deps-qt6-*") do set "QT=%%~fD"
if not defined QT (
    echo Qt not found in %ROOT%\.deps. Run "cmake --preset windows-x64" first.
    exit /b 1
)
if not exist "%EXE%" (
    echo %EXE% not found. Build first: cmake --build build_x64 --config %CONFIG%
    exit /b 1
)

set "PATH=%QT%\bin;%PATH%"
set "QT_PLUGIN_PATH=%QT%\plugins"

set "HAS_OUT="
for %%A in (%*) do if /i "%%~A"=="--out" set "HAS_OUT=1"
if defined HAS_OUT (
    "%EXE%" %*
) else (
    "%EXE%" --out "%ROOT%\build_x64\preview" %*
)
exit /b %ERRORLEVEL%
