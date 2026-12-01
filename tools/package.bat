@echo off
rem Packs the built plugin into the release zip, in the OBS 33 plugin layout:
rem   obs-nsuite\obs-nsuite.dll
rem   obs-nsuite\data\...
rem   obs-nsuite\INSTALL.txt   (tools\package\INSTALL.txt)
rem   obs-nsuite\LICENSE
rem   obs-nsuite\THIRD-PARTY-NOTICES.txt   (tools\package\THIRD-PARTY-NOTICES.txt)
rem and the debug symbols into a separate zip, uploaded with the release.
rem Output: build_x64\package\obs-nsuite-<version>-windows-x64.zip
rem (and ...-pdb.zip); <version> comes from buildspec.json.
rem
rem Usage: package.bat [--config CONFIG]   (default RelWithDebInfo)
setlocal

set "NAME=obs-nsuite"
set "CONFIG=RelWithDebInfo"
rem Before the argument loop: shift also shifts %0, so %~dp0 changes after it.
set "HERE=%~dp0"
for %%I in ("%~dp0..") do set "ROOT=%%~fI"

:parse
if "%~1"=="" goto parsed
if /i "%~1"=="--config" (
    set "CONFIG=%~2"
    shift
    shift
    goto parse
)
echo Unknown argument: %~1
echo Usage: %~nx0 [--config CONFIG]
exit /b 1
:parsed

set "VERSION="
for /f "usebackq delims=" %%V in (`cmake -P "%HERE%package\print-version.cmake"`) do set "VERSION=%%V"
if not defined VERSION (
    echo Cannot read the version from buildspec.json ^(is cmake on PATH?^)
    exit /b 1
)

set "BUILD=%ROOT%\build_x64\%CONFIG%"
if not exist "%BUILD%\%NAME%.dll" (
    echo Build output not found: %BUILD%\%NAME%.dll
    exit /b 1
)

set "OUT=%ROOT%\build_x64\package"
set "STAGE=%OUT%\stage"
set "ZIP=%OUT%\%NAME%-%VERSION%-windows-x64.zip"
set "PDB_ZIP=%OUT%\%NAME%-%VERSION%-windows-x64-pdb.zip"

rem rmdir and del report success even when they cannot delete; check after.
if exist "%STAGE%" rmdir /s /q "%STAGE%"
if exist "%STAGE%" goto failed
for %%F in ("%ZIP%" "%PDB_ZIP%") do (
    if exist "%%~F" del /q "%%~F" 2>nul
    if exist "%%~F" goto failed
)

mkdir "%STAGE%\%NAME%" 2>nul
if not exist "%STAGE%\%NAME%\" goto failed
copy /y "%BUILD%\%NAME%.dll" "%STAGE%\%NAME%\" >nul || goto failed
xcopy "%ROOT%\data" "%STAGE%\%NAME%\data\" /e /i /q /y >nul || goto failed
copy /y "%HERE%package\INSTALL.txt" "%STAGE%\%NAME%\" >nul || goto failed
copy /y "%ROOT%\LICENSE" "%STAGE%\%NAME%\" >nul || goto failed
copy /y "%HERE%package\THIRD-PARTY-NOTICES.txt" "%STAGE%\%NAME%\" >nul || goto failed

rem Windows tar (bsdtar) writes a zip when the name ends in .zip (-a).
tar -a -c -f "%ZIP%" -C "%STAGE%" "%NAME%" || goto failed
if exist "%BUILD%\%NAME%.pdb" (
    tar -a -c -f "%PDB_ZIP%" -C "%BUILD%" "%NAME%.pdb" || goto failed
)

echo Created %ZIP%
if exist "%PDB_ZIP%" echo Created %PDB_ZIP%
exit /b 0

:failed
echo Failed.
exit /b 1
