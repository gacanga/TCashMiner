@echo off
REM build_kernels.bat - compiles gpu\tg_kernels.cu (djezo TCASH kernels, no host code) into one cubin per architecture + PTX.
REM   Output: kernels\tg_sm<XX>.cubin, kernels\tg_compute_50.ptx, kernels\tg_compute_120.ptx; log logs\build_kernels.log. Then: python tools\pack_kernels.py
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"
if not exist logs mkdir logs
if not exist kernels mkdir kernels
set "L=%CD%\logs\build_kernels.log"
echo [%date% %time%] build_kernels> "%L%"
set "CUDA129=%CUDA_PATH_V12_9%"
if "%CUDA129%"=="" set "CUDA129=C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v12.9"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSINSTALL="
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
)
if "%VSINSTALL%"=="" set "VSINSTALL=C:\Program Files\Microsoft Visual Studio\2022\Community"
set VSCMD_SKIP_SENDTELEMETRY=1
call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set "PATH=%CUDA129%\bin;%PATH%"
set "NV=-O3 -D_FORCE_INLINES -DWIN32 -DTCASH_EH_BLAKE3 -Wno-deprecated-gpu-targets -allow-unsupported-compiler -std=c++17 -Igpu -Igpu\cuda_djezo -Igpu\blake3 -Igpu\cpu_tromp\blake2 -Xptxas -dlcm=ca -Xptxas -dscm=cs"
for %%a in (50 52 60 61 70 75 80 86 89 90 100 120) do (
    echo ==== sm_%%a>> "%L%"
    nvcc %NV% -cubin -arch=sm_%%a -o kernels\tg_sm%%a.cubin gpu\tg_kernels.cu >> "%L%" 2>&1
    echo rc !errorlevel!>> "%L%"
)
for %%a in (50 120) do (
    echo ==== compute_%%a>> "%L%"
    nvcc %NV% -ptx -arch=compute_%%a -o kernels\tg_compute_%%a.ptx gpu\tg_kernels.cu >> "%L%" 2>&1
    echo rc !errorlevel!>> "%L%"
)
dir /b kernels >> "%L%"
echo [%date% %time%] FIN_KBUILD>> "%L%"
exit /b 0
