@echo off
REM TCashMiner - checks the CPU code and every GPU against the official TCASH vectors
cd /d "%~dp0"
tcashminer.exe --test
pause
