// tg_api.h - C API of the TCashMiner GPU engine (CUDA Equihash(200,9) with TCASH's BLAKE3 list hash).
// Two implementations with the same API:
//   tg_engine.cpp (TG_STATIC, linked into the miner): CUDA driver API + precompiled kernels from tg_kernels.bin,
//                 no CUDA toolkit at run time; Windows, Linux, HiveOS.
//   tg_api.cu     (tgpu.dll, nvcc + MSVC): the djezo solver with the CUDA runtime (first Windows build).
#pragma once
#include <stdint.h>

#if defined(TG_STATIC)
#define TG_API
#elif defined(_WIN32)
#ifdef TG_BUILD_DLL
#define TG_API __declspec(dllexport)
#else
#define TG_API __declspec(dllimport)
#endif
#else
#define TG_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define TG_MAX_SOLS 16
#define TG_SOL_INDICES 512

TG_API int         tg_device_count(void);
// NULL on failure (tg_last_error(NULL)); runs the BLAKE3 device self-check (once per GPU).  Several contexts may be
// created on one GPU (instances): they share its CUDA context, each has its own stream and solver memory.
TG_API void*       tg_create(int device);
TG_API void        tg_destroy(void* ctx);
TG_API const char* tg_name(void* ctx);
TG_API const char* tg_last_error(void* ctx);
TG_API int         tg_compute_capability(void* ctx);
TG_API int         tg_sm_count(void* ctx);
TG_API uint64_t    tg_memory(void* ctx);
TG_API uint64_t    tg_memory_used(void* ctx);
TG_API const char* tg_layout(void);
// one Wagner run; sols = TG_MAX_SOLS x 512 indices; returns 0 on success
TG_API int         tg_solve(void* ctx, const uint8_t header108[108], const uint8_t nonce32[32], uint32_t* sols, int* nsols, double* ms);

#ifdef TG_STATIC
// tg_engine.cpp only
TG_API void        tg_set_kernel_path(const char* path);       // tg_kernels.bin (default: current directory)
#define TG_SCHED_AUTO 0
#define TG_SCHED_SPIN 1
#define TG_SCHED_YIELD 2
#define TG_SCHED_BLOCKING 4
TG_API void        tg_set_sched(int device, int sched);         // CUDA context scheduling, device -1 = all GPUs
TG_API int         tg_sched(void* ctx);                         // scheduling of this instance's context
TG_API const char* tg_image(void* ctx);                         // kernel image chosen for the GPU
TG_API int         tg_mode(void* ctx);                          // solver mode (1 = RB 9, 2 = RB 8 for sm_50)
TG_API int         tg_device_info(int device, char* name, int name_len, int* cc, int* sms, uint64_t* mem);
TG_API int         tg_device_bus(int device, char* bus, int len);   // "0000:04:00.0"
TG_API uint64_t    tg_memory_needed(int cc);                     // solver memory per instance (bytes, upper bound)
#endif

#ifdef __cplusplus
}
#endif
