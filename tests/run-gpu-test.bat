@echo off
rem Runs the GPU tests in headless libobs + D3D11:
rem - blur: real filter vs. CPU reference, then once per broken-data variant to
rem   check that Redact Blur fails closed (opaque black, never the source). The
rem   test makes the broken copies of the plugin data under
rem   build_x64\gpu-test-broken-data.
rem - spout: the test acts as a Spout sender (and starts spout-test-sender.exe
rem   as one in another process); checks what Spout Capture shows.
rem Usage: run-gpu-test.bat [CONFIG]   (default RelWithDebInfo)
setlocal

set "CONFIG=%~1"
if "%CONFIG%"=="" set "CONFIG=RelWithDebInfo"
call "%~dp0gpu-env.bat" || exit /b 1

set "EXE=%ROOT%\build_x64\%CONFIG%\blur-gpu-test.exe"
set "SPOUT_EXE=%ROOT%\build_x64\%CONFIG%\spout-gpu-test.exe"
set "SPOUT_SENDER=%ROOT%\build_x64\%CONFIG%\spout-test-sender.exe"
set "PLUGIN=%ROOT%\build_x64\%CONFIG%\obs-nsuite.dll"
set "DATA=%ROOT%\data"
set "BROKEN=%ROOT%\build_x64\gpu-test-broken-data"

pushd "%RUNTIME%"
"%EXE%" "%PLUGIN:\=/%" "%DATA:\=/%"
set "RC=%ERRORLEVEL%"
for %%V in (missing-pull-push no-fill-technique no-effect-version) do (
    "%EXE%" "%PLUGIN:\=/%" "%DATA:\=/%" --fail-closed %%V "%BROKEN:\=/%"
    if errorlevel 1 set "RC=1"
)
"%SPOUT_EXE%" "%PLUGIN:\=/%" "%DATA:\=/%" "%SPOUT_SENDER%"
if errorlevel 1 set "RC=1"
popd
exit /b %RC%
