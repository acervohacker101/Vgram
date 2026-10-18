@echo OFF
setlocal enabledelayedexpansion
rem Vgram auto-update publisher (win64).
rem
rem Packs out\Release\{Vgram.exe, Updater.exe, modules\x64\d3d\d3dcompiler_47.dll}
rem into a signed v2 update envelope (td-update-win-x64-<AppVersion>) with
rem Packer.exe, writes the "current6" / "current" feed files the client reads
rem (HttpChecker: <prefix>/current6, see core/update_checker.cpp) and lists
rem what to upload to the update host (the prefix in storage/localstorage.cpp).
rem
rem Usage: vgram_publish.bat [-dry] [-version <AppVersion>] [-out <dir>]
rem   -dry      only print the Packer command and the feed, run nothing
rem   -version  pack with another AppVersion (local update tests: pack the
rem             current binaries as a higher version so a running build
rem             accepts them)
rem   -out      output folder (default out\Release\deploy\updates)
rem
rem Environment overrides:
rem   VGRAM_UPDATE_KEY     Ed25519 private key PEM (default
rem                        D:\TBuild\VgramPrivate\update-key.pem, outside the repo)
rem   VGRAM_UPDATE_KEY_ID  its id in Resources\update\manifest.min.json
rem                        (default vg-rl-2026a)
rem   VGRAM_RELEASE_PATH   folder with the Release binaries (default out\Release)
rem
rem The private key never leaves the machine: Packer.exe reads it, signs
rem in-process and verifies the finished file with the client code.

set "FullScriptPath=%~dp0"
set "FullExecPath=%cd%"
set "HomePath=%FullScriptPath%.."
set "RootPath=%HomePath%\.."
set "KeysLoc=%HomePath%\Resources\update"
set "Platform=x64"
set "BuildTarget=win64"
set "BinaryName=Vgram"

if "%VGRAM_RELEASE_PATH%" equ "" set "VGRAM_RELEASE_PATH=%RootPath%\out\Release"
if "%VGRAM_UPDATE_KEY%" equ "" set "VGRAM_UPDATE_KEY=D:\TBuild\VgramPrivate\update-key.pem"
if "%VGRAM_UPDATE_KEY_ID%" equ "" set "VGRAM_UPDATE_KEY_ID=vg-rl-2026a"
set "ReleasePath=%VGRAM_RELEASE_PATH%"

FOR /F "tokens=1,2* delims= " %%i in (%FullScriptPath%version) do set "%%i=%%j"

set "Dry=0"
set "PackVersion=%AppVersion%"
set "OutDir=%ReleasePath%\deploy\updates"
:parseargs
if "%~1" equ "" goto argsdone
if /i "%~1" equ "-dry" set "Dry=1"
if /i "%~1" equ "-version" (
  set "PackVersion=%~2"
  shift
)
if /i "%~1" equ "-out" (
  set "OutDir=%~2"
  shift
)
shift
goto parseargs
:argsdone

if "%BetaChannel%" equ "1" (
  set "Channel=beta"
  set "NameSuffix=-beta"
) else (
  set "Channel=stable"
  set "NameSuffix="
)
set "UpdateFile=td-update-win-%Platform%-%PackVersion%%NameSuffix%"

echo.
echo Vgram update %AppVersionStr% (AppVersion %AppVersion%, channel %Channel%)
if not "%PackVersion%" equ "%AppVersion%" echo   packing as AppVersion %PackVersion% (override)
echo   Release:  %ReleasePath%
echo   Keys:     %KeysLoc%
echo   Key id:   %VGRAM_UPDATE_KEY_ID%
echo   Key file: %VGRAM_UPDATE_KEY%
echo   Output:   %OutDir%
echo.

set "PackerCmd="%ReleasePath%\Packer.exe" -version %PackVersion% -path %BinaryName%.exe -path Updater.exe -path "modules\%Platform%\d3d\d3dcompiler_47.dll" -target %BuildTarget% -channel %Channel% -keys-loc "%KeysLoc%" -local-key "%VGRAM_UPDATE_KEY%" -local-key-id %VGRAM_UPDATE_KEY_ID%"

set "Missing=0"
for %%f in ("%KeysLoc%\root-public.pem" "%KeysLoc%\manifest.min.json" "%KeysLoc%\manifest.sig") do (
  if not exist "%%~f" (
    echo Missing %%~f
    set "Missing=1"
  )
)
for %%f in ("%BinaryName%.exe" "Updater.exe" "Packer.exe" "modules\%Platform%\d3d\d3dcompiler_47.dll") do (
  if not exist "%ReleasePath%\%%~f" (
    echo Missing %ReleasePath%\%%~f
    set "Missing=1"
  )
)
if not exist "%VGRAM_UPDATE_KEY%" (
  echo Missing private key %VGRAM_UPDATE_KEY%
  set "Missing=1"
)

if %Dry% equ 1 (
  echo [dry] cd /d "%ReleasePath%"
  echo [dry] %PackerCmd%
  echo [dry] move %UpdateFile% to "%OutDir%\"
  echo [dry] feed "%OutDir%\current6" and "%OutDir%\current":
  echo {"win64":{"%Channel%":{"released":"%PackVersion%","testing":"%PackVersion%","link":"/%UpdateFile%"}}}
  if %Missing% equ 1 echo [dry] NOTE: inputs above are missing, the real run would fail.
  cd "%FullExecPath%"
  exit /b 0
)
if %Missing% equ 1 goto error

if not exist "%OutDir%" mkdir "%OutDir%" || goto error

cd /d "%ReleasePath%" || goto error
if exist "%UpdateFile%" del /Q "%UpdateFile%"
echo %PackerCmd%
call %PackerCmd% || goto error
if not exist "%UpdateFile%" (
  echo Packer did not produce %UpdateFile%
  goto error
)
move /Y "%UpdateFile%" "%OutDir%\" >nul || goto error

rem The feed: Platform::AutoUpdateKey() is "win64" on 64-bit Windows, the
rem checker reads <platform>.<stable|beta>.<released|testing> and appends
rem "link" to the prefix (ParseCommonMap / HttpChecker::parseResponse).
rem AutoUpdateVersion() is 6 on Windows, so the request is /current6; a
rem plain /current copy is kept for older Updater versions and manual checks.
set "Feed={"win64":{"%Channel%":{"released":"%PackVersion%","testing":"%PackVersion%","link":"/%UpdateFile%"}}}"
rem (set /p returns errorlevel 1 on the empty nul input, so check the file.)
<nul set /p "=%Feed%" > "%OutDir%\current6"
if not exist "%OutDir%\current6" goto error
copy /Y "%OutDir%\current6" "%OutDir%\current" >nul || goto error

certutil -hashfile "%OutDir%\%UpdateFile%" SHA256 | findstr /v "hash" > "%OutDir%\%UpdateFile%.sha256"

echo.
echo Written to %OutDir%:
dir /b "%OutDir%"
echo.
echo Upload these to the update host, at the prefix root (see kVgramUpdatePrefix
echo in Telegram\SourceFiles\storage\localstorage.cpp):
echo   current6
echo   current
echo   %UpdateFile%
echo.
echo GitHub Releases (fixed tag "updates", prefix .../releases/download/updates/):
echo   gh release create updates --title "Vgram updates feed" --notes "auto-update feed" 2^>nul
echo   gh release upload updates "%OutDir%\current6" "%OutDir%\current" "%OutDir%\%UpdateFile%" --clobber
echo.
echo Local test server: python -m http.server 8000 --directory "%OutDir%"
echo   and write http://127.0.0.1:8000/ into ^<workdir^>\tdata\prefix
cd "%FullExecPath%"
exit /b 0

:error
echo.
echo vgram_publish.bat FAILED
cd "%FullExecPath%"
exit /b 1
