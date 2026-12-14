@echo off
REM All NRO Store - USB bridge (browser UI over the USB cable)
setlocal
cd /d "%~dp0"
set PY=python
where python >nul 2>nul || set PY=py
%PY% bridge.py --open
if errorlevel 1 pause
