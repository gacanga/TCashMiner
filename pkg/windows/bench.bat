@echo off
REM TCashMiner - Sol/s benchmark (60 s) on every GPU
cd /d "%~dp0"
tcashminer.exe --bench 60
pause
