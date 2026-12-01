@echo off
rem Runs the GPU test (real filter in headless libobs + D3D11 vs. CPU reference),
rem then once per broken-data variant to check that Redact Blur fails closed
rem (opaque black, never the source). The test makes the broken copies of the
rem plugin data under build_x64\gpu-test-broken-data.
rem Usage: run-gpu-test.bat [CONFIG]   (default RelWithDebInfo)
setlocal

set "CONFIG=%~1"
if "%CONFIG%"=="" set "CONFIG=RelWithDebInfo"
call "%~dp0gpu-env.bat" || exit /b 1

set "EXE=%ROOT%\build_x64\%CONFIG%\blur-gpu-test.exe"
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
popd
exit /b %RC%
