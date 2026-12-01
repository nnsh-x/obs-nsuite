@echo off
rem Copies the built plugin into the plugin folder of a local OBS 33 or later
rem (the layout the release zip uses):
rem   <plugins>\obs-nsuite\obs-nsuite.dll (+ .pdb)
rem   <plugins>\obs-nsuite\data\...
rem <plugins> is %ProgramData%\obs-studio\plugins, or <obs-dir>\plugins when
rem that OBS runs in portable mode. Copies in the legacy locations (the OBS
rem folder's obs-plugins\64bit and data\obs-plugins, the old bin\64bit layout)
rem are removed. Refuses while a running OBS has the plugin loaded; otherwise
rem the copy takes effect the next time OBS starts.
rem
rem Usage: install-local.bat [--obs-dir DIR] [--config CONFIG] [--uninstall]
rem   --obs-dir default: %NSUITE_OBS_DIR% if set, else C:\Program Files\obs-studio
rem   --config default: RelWithDebInfo
setlocal

set "NAME=obs-nsuite"
set "OBS_DIR=C:\Program Files\obs-studio"
if defined NSUITE_OBS_DIR set "OBS_DIR=%NSUITE_OBS_DIR%"
set "CONFIG=RelWithDebInfo"
set "UNINSTALL="
for %%I in ("%~dp0..") do set "ROOT=%%~fI"

:parse
if "%~1"=="" goto parsed
if /i "%~1"=="--uninstall" (
    set "UNINSTALL=1"
    shift
    goto parse
)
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
echo Usage: %~nx0 [--obs-dir DIR] [--config CONFIG] [--uninstall]
exit /b 1
:parsed

if not exist "%OBS_DIR%\bin\64bit\obs64.exe" (
    echo OBS not found at %OBS_DIR%
    exit /b 1
)

rem Portable mode: the same marker files OBS checks. Portable OBS ignores
rem ProgramData and loads plugins from its own plugins folder.
set "PLUGINS=%ProgramData%\obs-studio\plugins"
for %%F in (portable_mode obs_portable_mode portable_mode.txt obs_portable_mode.txt) do (
    if exist "%OBS_DIR%\%%F" set "PLUGINS=%OBS_DIR%\plugins"
)
set "TARGET=%PLUGINS%\%NAME%"

rem Legacy copies to remove.
set "LEGACY_BIN=%OBS_DIR%\obs-plugins\64bit"
set "LEGACY_DATA=%OBS_DIR%\data\obs-plugins\%NAME%"

rem A running OBS that loaded the plugin keeps the DLL open. Opening it for
rem append (writing nothing) fails in that case. A failed redirection does not
rem set ERRORLEVEL, so it must be caught with ||.
for %%D in ("%TARGET%\%NAME%.dll" "%TARGET%\bin\64bit\%NAME%.dll" "%LEGACY_BIN%\%NAME%.dll") do (
    if exist "%%~D" (
        ((call ) >>"%%~D") 2>nul || (
            echo %%~D is in use ^(OBS has %NAME% loaded^). Close OBS first.
            exit /b 1
        )
    )
)

if not defined UNINSTALL (
    if not exist "%ROOT%\build_x64\%CONFIG%\%NAME%.dll" (
        echo Build output not found: %ROOT%\build_x64\%CONFIG%\%NAME%.dll
        exit /b 1
    )
)

call :remove_all || goto failed
if defined UNINSTALL (
    echo Removed %NAME% from %PLUGINS% and the legacy locations in %OBS_DIR%
    exit /b 0
)

set "BUILD=%ROOT%\build_x64\%CONFIG%"
mkdir "%TARGET%" 2>nul
if not exist "%TARGET%\" goto failed
copy /y "%BUILD%\%NAME%.dll" "%TARGET%\" >nul || goto failed
if exist "%BUILD%\%NAME%.pdb" (
    copy /y "%BUILD%\%NAME%.pdb" "%TARGET%\" >nul || goto failed
)
xcopy "%ROOT%\data" "%TARGET%\data\" /e /i /q /y >nul || goto failed

call :warn_running
echo Installed %NAME% (%CONFIG%) into %TARGET%
exit /b 0

rem Removes the current install and every legacy copy. del and rmdir report
rem success even when they cannot delete, so each is checked afterwards.
:remove_all
if exist "%TARGET%" rmdir /s /q "%TARGET%"
if exist "%TARGET%" exit /b 1
for %%F in ("%LEGACY_BIN%\%NAME%.dll" "%LEGACY_BIN%\%NAME%.pdb") do (
    if exist "%%~F" del /q "%%~F" 2>nul
    if exist "%%~F" exit /b 1
)
if exist "%LEGACY_DATA%" rmdir /s /q "%LEGACY_DATA%"
if exist "%LEGACY_DATA%" exit /b 1
exit /b 0

:warn_running
tasklist /fi "imagename eq obs64.exe" 2>nul | find /i "obs64.exe" >nul
if not errorlevel 1 echo WARNING: OBS is running; restart it to load %NAME%.
exit /b 0

:failed
echo Failed. Check that no other program uses the files and try again.
exit /b 1
