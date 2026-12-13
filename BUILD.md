# Building TCashMiner

The miner has two parts:

1. **GPU kernels** `tg_kernels.bin`: `gpu/tg_kernels.cu` compiled with nvcc into one cubin per architecture plus PTX,
   then packed by `tools/pack_kernels.py`. Needs the CUDA toolkit (12.8 or newer for sm_100 / sm_120).
2. **Host program** `tcashminer` / `tcashminer.exe`: plain C++17, no CUDA toolkit (the driver is loaded at run time).

## 1. Kernels (Windows or Linux, CUDA toolkit)

Windows: `build_kernels.bat` (CUDA 12.9 + Visual Studio 2022 Build Tools), then `python tools/pack_kernels.py`.

Linux:

```
mkdir -p kernels
NV="-O3 -D_FORCE_INLINES -DTCASH_EH_BLAKE3 -std=c++17 -Igpu -Igpu/cuda_djezo -Igpu/blake3 -Igpu/cpu_tromp/blake2 -Xptxas -dlcm=ca -Xptxas -dscm=cs"
for a in 50 52 60 61 70 75 80 86 89 90 100 120; do nvcc $NV -cubin -arch=sm_$a -o kernels/tg_sm$a.cubin gpu/tg_kernels.cu; done
for a in 50 120; do nvcc $NV -ptx -arch=compute_$a -o kernels/tg_compute_$a.ptx gpu/tg_kernels.cu; done
python3 tools/pack_kernels.py     # writes dist/tg_kernels.bin
```

## 2. Host program

Windows (MSYS2 MINGW64 g++): `build_v2.bat` (runs `windows/build_v2.sh`), output `dist/windows/`.

Linux (g++ 9 or newer): `tools/build_linux.sh`, output `dist/linux/` (needs the glibc of the build machine).

Portable Linux binary (glibc 2.17, as released), with Zig 0.13 as the C++ compiler:

```
zig c++ -target x86_64-linux-gnu.2.17 -O2 -std=gnu++17 -DTG_STATIC -DFM_NO_TLS -Isrc -Igpu \
    -o dist/linux217/tcashminer src/main.cpp src/eq_host.cpp src/tls_conn.cpp src/http_rpc.cpp gpu/tg_engine.cpp -ldl -lpthread
strip dist/linux217/tcashminer
```

`-DFM_NO_TLS` builds without OpenSSL (stratum over plain TCP, which is what TCASH pools use).

## 3. Check

```
tcashminer --test        # BLAKE3 / SHA-256 / official vectors on the CPU, then every GPU against the vectors
tcashminer --bench 60
```

## 4. Release archives

`tools/make_release.sh VERSION` builds the Windows zip, the Linux tarball, the HiveOS tarball, the source tarball
and SHA256SUMS.txt in `release/` from `dist/` and `pkg/`.
