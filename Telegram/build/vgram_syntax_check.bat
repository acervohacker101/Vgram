@echo off
rem Vgram: fast syntax-only check (cl /Zs) of one or more SourceFiles/*.cpp,
rem using the Debug compile options of out\Telegram\Telegram.vcxproj. Nothing
rem is written to the build tree, so it is safe while a full build is running.
rem Usage: vgram_syntax_check.bat ayu/features/transfer/bulk_transfer_ui.cpp [...]
setlocal
set ROOT=%~dp0..\..
set RSP=%TEMP%\vgram_cl.rsp
python -I "%~dp0vgram_syntax_rsp.py" "%ROOT%\out\Telegram\Telegram.vcxproj" "%RSP%" || exit /b 1
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%ROOT%\Telegram\SourceFiles"
cl @"%RSP%" %*
