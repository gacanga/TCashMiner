#!/usr/bin/env bash
# build_linux.sh - TCashMiner v2 for Linux x86-64 (g++, glibc): one binary + tg_kernels.bin; the CUDA driver
# (libcuda.so.1) is loaded at run time. Static libstdc++/libgcc. Log: logs/build_linux.log
set -u
cd "$(dirname "$0")/.."
mkdir -p logs dist/linux
LOG=logs/build_linux.log
: > "$LOG"
echo "[$(date '+%F %T')] build_linux start, $(g++ --version | head -1), $(ldd --version | head -1)" >> "$LOG"
FLAGS="-O2 -march=x86-64 -mtune=generic -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-unknown-pragmas -DTG_STATIC -DFM_NO_TLS -Isrc -Igpu"
SRC="src/main.cpp src/eq_host.cpp src/tls_conn.cpp src/http_rpc.cpp gpu/tg_engine.cpp"
if g++ $FLAGS -o dist/linux/tcashminer $SRC -static-libstdc++ -static-libgcc -ldl -pthread >> "$LOG" 2>&1; then
    echo "[$(date '+%F %T')] linux OK" | tee -a "$LOG"
else
    echo "[$(date '+%F %T')] LINUX BUILD FAILED" | tee -a "$LOG"; tail -30 "$LOG"; exit 1
fi
cp -f dist/tg_kernels.bin dist/linux/
objdump -T dist/linux/tcashminer | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -3 | tee -a "$LOG"
