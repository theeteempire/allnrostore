@echo off
cd /d "%~dp0"
set /p SW=Switch URL (example http://192.168.1.50:7777): 
where py >nul 2>nul && (py -3 bridge.py --mode wifi --switch "%SW%" --open) || (python bridge.py --mode wifi --switch "%SW%" --open)
