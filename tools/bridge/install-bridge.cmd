@echo off
REM Installs the bridge to start with Windows (current user, no admin needed)
setlocal
set STARTUP=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup
set LINK=%STARTUP%\AllNROStoreBridge.cmd
> "%LINK%" echo @echo off
>> "%LINK%" echo cd /d "%~dp0"
>> "%LINK%" echo start "" /min python "%~dp0bridge.py" --open
echo Installed: %LINK%
echo The bridge will open a page at http://127.0.0.1:8099 after you log in.
pause
