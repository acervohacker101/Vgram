@echo OFF
setlocal enabledelayedexpansion
rem Vgram release packager for Windows x64.
rem Builds out\Release\Vgram.exe (+ Updater.exe, Packer.exe), the Inno Setup
rem installer from setup.iss and a portable zip, into out\Release\deploy\<ver>.
rem
rem Usage: vgram_release.bat [-nobuild] [-nosetup] [-nozip]
rem
rem Requirements: the out\ folder already configured with CMake
rem (DESKTOP_APP_DISABLE_AUTOUPDATE=OFF, TDESKTOP_BUILD_PACKER=ON), Inno Setup 6
rem (https://jrsoftware.org/isdl.php) for the installer, 7-Zip (optional, falls
rem back to PowerShell Compress-Archive) for the portable zip.
rem Overrides: VGRAM_CMAKE (cmake.exe), VGRAM_ISCC (ISCC.exe), VGRAM_7Z (7z.exe),
rem VGRAM_MPCOUNT (parallel cl.exe per project, default 2: 4 x Release cl.exe
rem exhaust 16 GB of RAM with "C1060 out of heap space").

set "FullScriptPath=%~dp0"
set "FullExecPath=%cd%"
for %%i in ("%FullScriptPath%..\..") do set "RootPath=%%~fi"
set "SolutionPath=%RootPath%\out"
set "ReleasePath=%SolutionPath%\Release"
set "BinaryName=Vgram"
set "BuildTarget=win64"
set "Platform=x64"

set "DoBuild=1"
set "DoSetup=1"
set "DoZip=1"
:parseargs
if "%~1" equ "" goto argsdone
if /i "%~1" equ "-nobuild" set "DoBuild=0"
if /i "%~1" equ "-nosetup" set "DoSetup=0"
if /i "%~1" equ "-nozip" set "DoZip=0"
shift
goto parseargs
:argsdone

if "%VGRAM_CMAKE%" equ "" (
  set "VGRAM_CMAKE=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
)
if not exist "%VGRAM_CMAKE%" (
  where cmake.exe >nul 2>nul && set "VGRAM_CMAKE=cmake.exe"
)

FOR /F "tokens=1,2* delims= " %%i in (%FullScriptPath%version) do set "%%i=%%j"
if "%BetaChannel%" equ "1" (
  set "AppVersionStrFull=%AppVersionStr%.beta"
  set "ArtifactSuffix=-beta"
) else (
  set "AppVersionStrFull=%AppVersionStr%"
  set "ArtifactSuffix="
)

set "DeployPath=%ReleasePath%\deploy\%AppVersionStrMajor%\%AppVersionStrFull%"
set "SetupBase=vgram-setup-win-x64-%AppVersionStr%%ArtifactSuffix%"
set "SetupFile=%SetupBase%.exe"
set "PortableFile=vgram-portable-win-x64-%AppVersionStr%%ArtifactSuffix%.zip"

echo.
echo Vgram %AppVersionStrFull% (%BuildTarget%)
echo   Release: %ReleasePath%
echo   Deploy:  %DeployPath%
echo.

if "%VGRAM_MPCOUNT%" equ "" set "VGRAM_MPCOUNT=2"

if %DoBuild% equ 1 (
  echo Building Release with CL_MPCount=%VGRAM_MPCOUNT%...
  "%VGRAM_CMAKE%" --build "%SolutionPath%" --config Release --target Telegram -- -m:1 -v:m -p:CL_MPCount=%VGRAM_MPCOUNT% || goto error
)

for %%f in ("%BinaryName%.exe" "Updater.exe" "Packer.exe" "modules\%Platform%\d3d\d3dcompiler_47.dll") do (
  if not exist "%ReleasePath%\%%~f" (
    echo Missing %ReleasePath%\%%~f
    goto error
  )
)

if not exist "%DeployPath%" mkdir "%DeployPath%" || goto error
copy /Y "%ReleasePath%\%BinaryName%.exe" "%DeployPath%\" >nul || goto error
copy /Y "%ReleasePath%\Updater.exe" "%DeployPath%\" >nul || goto error
copy /Y "%ReleasePath%\Packer.exe" "%DeployPath%\" >nul || goto error
if exist "%ReleasePath%\%BinaryName%.pdb" copy /Y "%ReleasePath%\%BinaryName%.pdb" "%DeployPath%\" >nul

if %DoSetup% equ 1 call :setup || goto error
if %DoZip% equ 1 call :portable || goto error

echo.
echo Done. Artifacts in %DeployPath%:
dir /b "%DeployPath%"
cd "%FullExecPath%"
exit /b 0

:setup
set "Iscc=%VGRAM_ISCC%"
if "%Iscc%" equ "" (
  for %%p in (
    "%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe"
    "%ProgramFiles%\Inno Setup 6\ISCC.exe"
    "%LocalAppData%\Programs\Inno Setup 6\ISCC.exe"
  ) do if "!Iscc!" equ "" if exist "%%~p" set "Iscc=%%~p"
)
if "%Iscc%" equ "" (
  where iscc.exe >nul 2>nul && set "Iscc=iscc.exe"
)
if "%Iscc%" equ "" (
  echo.
  echo WARNING: Inno Setup ^(ISCC.exe^) not found, installer skipped.
  echo          Install it from https://jrsoftware.org/isdl.php or set VGRAM_ISCC.
  echo.
  exit /b 0
)
echo Building installer with "%Iscc%"...
"%Iscc%" /Q /dMyAppVersion=%AppVersionStrSmall% /dMyAppVersionZero=%AppVersionStr% /dMyAppVersionFull=%AppVersionStrFull% "/dReleasePath=%ReleasePath%" "/dMyBuildTarget=%BuildTarget%" /dMyOutputBaseFilename=%SetupBase% "%FullScriptPath%setup.iss" || exit /b 1
if not exist "%ReleasePath%\%SetupFile%" exit /b 1
move /Y "%ReleasePath%\%SetupFile%" "%DeployPath%\" >nul || exit /b 1
echo   %DeployPath%\%SetupFile%
exit /b 0

:portable
echo Building portable zip...
set "PortableDir=%DeployPath%\%BinaryName%"
if exist "%PortableDir%" rmdir /S /Q "%PortableDir%"
mkdir "%PortableDir%\modules\%Platform%\d3d" || exit /b 1
copy /Y "%ReleasePath%\%BinaryName%.exe" "%PortableDir%\" >nul || exit /b 1
copy /Y "%ReleasePath%\modules\%Platform%\d3d\d3dcompiler_47.dll" "%PortableDir%\modules\%Platform%\d3d\" >nul || exit /b 1
if exist "%DeployPath%\%PortableFile%" del "%DeployPath%\%PortableFile%"
set "SevenZip=%VGRAM_7Z%"
if "%SevenZip%" equ "" if exist "%ProgramFiles%\7-Zip\7z.exe" set "SevenZip=%ProgramFiles%\7-Zip\7z.exe"
if "%SevenZip%" equ "" (
  where 7z.exe >nul 2>nul && set "SevenZip=7z.exe"
)
cd /d "%DeployPath%"
if "%SevenZip%" neq "" (
  "%SevenZip%" a -bso0 -mx9 "%PortableFile%" "%BinaryName%\" || exit /b 1
  "%SevenZip%" t -bso0 "%PortableFile%" || exit /b 1
) else (
  powershell -NoProfile -Command "Compress-Archive -Path '%PortableDir%' -DestinationPath '%DeployPath%\%PortableFile%' -CompressionLevel Optimal -Force" || exit /b 1
)
rmdir /S /Q "%PortableDir%"
echo   %DeployPath%\%PortableFile%
exit /b 0

:error
set "ErrorCode=%errorlevel%"
if "%ErrorCode%" equ "0" set "ErrorCode=1"
echo.
echo FAILED (error %ErrorCode%)
cd "%FullExecPath%"
exit /b %ErrorCode%
