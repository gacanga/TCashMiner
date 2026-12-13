@echo off
REM TCashMiner - start (restarts the miner if it stops). Usage: start.bat [config file]   (default tcashminer.conf)
cd /d "%~dp0"
set "CONF=%~1"
if "%CONF%"=="" set "CONF=tcashminer.conf"
set CUDA_DEVICE_ORDER=PCI_BUS_ID
:loop
tcashminer.exe --config "%CONF%"
echo tcashminer stopped (code %errorlevel%), restarting in 10 s (close this window to quit)
timeout /t 10 /nobreak >nul
goto loop
