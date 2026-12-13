@echo off
REM TCashMiner - solo mining on your own TCASH node (edit tcashminer_solo.conf first)
cd /d "%~dp0"
call start.bat tcashminer_solo.conf
