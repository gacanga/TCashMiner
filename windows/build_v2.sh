#!/usr/bin/env bash
# build_v2.sh - TCashMiner v2 for Windows (MSYS2 MINGW64 g++): one static exe, GPU engine through the CUDA driver API
# (gpu/tg_engine.cpp) + dist/windows/tg_kernels.bin. No CUDA toolkit, no OpenSSL needed. Log: logs/build_v2.log
set -u
cd "$(dirname "$0")/.."
mkdir -p logs dist/windows
LOG=logs/build_v2.log
: > "$LOG"
echo "[$(date '+%F %T')] build_v2 start" >> "$LOG"
FLAGS="-O2 -march=x86-64 -mtune=generic -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-unknown-pragmas -DTG_STATIC -DFM_NO_TLS -Isrc -Igpu"
SRC="src/main.cpp src/eq_host.cpp src/tls_conn.cpp src/http_rpc.cpp gpu/tg_engine.cpp"
if g++ $FLAGS -o dist/windows/tcashminer.exe $SRC -static -lws2_32 -pthread >> "$LOG" 2>&1; then
    echo "[$(date '+%F %T')] windows OK" | tee -a "$LOG"
else
    echo "[$(date '+%F %T')] WINDOWS BUILD FAILED" | tee -a "$LOG"
    exit 1
fi
cp -f dist/tg_kernels.bin dist/windows/ 2>> "$LOG"
exit 0
