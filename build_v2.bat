@echo off
REM build_v2.bat - TCashMiner for Windows (static MinGW exe + tg_kernels.bin), needs MSYS2 in C:\msys64. Log logs\build_v2.log
setlocal EnableExtensions
cd /d "%~dp0"
if not exist logs mkdir logs
set MSYSTEM=MINGW64
set CHERE_INVOKING=1
C:\msys64\usr\bin\bash.exe -lc "./windows/build_v2.sh"
echo [%date% %time%] FIN_V2>> logs\build_v2.log
exit /b 0
