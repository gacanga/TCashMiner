# Third-party notices

| Part | Files | Authors | License |
|---|---|---|---|
| cuda_djezo Equihash CUDA solver | `gpu/cuda_djezo/equi_miner.cu`, `eqcuda.hpp`, `cuda_djezo.hpp`; kernels in `gpu/tg_kernels.cu` (derived) and `tg_kernels.bin` (compiled); host logic in `gpu/tg_engine.cpp` (derived) | djeZo for NiceHash; based on John Tromp's CUDA solver (MIT) and helpers from Marc Bevand's OpenCL solver (MIT); adapted for TCASH by the TCASH developers | GPL-3.0 (`gpu/cuda_djezo/LICENSE`) |
| TCASH round 0 (BLAKE3 list call on the GPU) | `gpu/cuda_djezo/tcash_round0.cuh` | The TCASH developers | MIT (compiled into cuda_djezo, GPL-3.0 as a whole) |
| TCASH Equihash BLAKE3 list hash | `gpu/blake3/tcash_eh_blake3.h` | The TCASH developers; compression function adapted from the official BLAKE3 C implementation (Jack O'Connor, Samuel Neves) | MIT; BLAKE3 parts CC0-1.0 / Apache-2.0 |
| Equihash (Tromp) | referenced by cuda_djezo | John Tromp | MIT (`gpu/LICENSE_MIT`) |
| BLAKE2 reference headers | `gpu/cpu_tromp/blake2/` | Samuel Neves | CC0-1.0 / public domain |
| TCASH test vectors | `tests/equihash-blake3-vectors.json`, `src/eq_vectors.h` | The TCASH developers (tcash-core) | tcash-core license (MIT / Apache-2.0) |

The SHA-256 used for block hashes and share checks (`src/eq_host.cpp`) is an original portable implementation.
The CUDA driver (nvcuda.dll / libcuda.so.1) is loaded at run time and is not distributed with TCashMiner.
