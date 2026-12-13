// tg_engine.cpp - TCashMiner GPU engine without the CUDA toolkit at run time: the CUDA driver (nvcuda.dll /
// libcuda.so.1) is loaded dynamically, the djezo kernels come precompiled from tg_kernels.bin (one cubin per GPU
// architecture, sm_50 to sm_120, plus PTX compute_50 / compute_120 that the driver compiles for any newer GPU).
// Same C API as tg_api.h, so the miner is identical on Windows, Linux and HiveOS.
//
// Per GPU: one CUDA context (shared by all the instances of that GPU); per instance: its own stream and solver memory.
// Solver mode by compute capability (as djezo): mode 2 (RB 8, 640 slots) on sm_50, mode 1 (RB 9, 1248 slots) elsewhere.
// Kernel image: the cubin of the highest architecture <= the GPU's with the same major version, else the newest PTX
// <= the GPU's.
//
// Host side of the solver (launch order and sizes, duplicate removal, pair sorting, BLAKE3 device self-check)
// follows cuda_djezo/equi_miner.cu (djezo, TCASH developers; GPL-3.0). This file: GPL-3.0.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <chrono>
#include <algorithm>

#ifdef _WIN32
#include <windows.h>
#define CUAPI __stdcall
#else
#include <dlfcn.h>
#define CUAPI
#endif

#define TG_STATIC 1
#include "tg_api.h"
#include "blake3/tcash_eh_blake3.h"
#include "cuda_djezo/tcash_round0.cuh"

// ------------------------------------------------------------------ minimal CUDA driver API
typedef int CUresult;
typedef int CUdevice;
typedef struct CUctx_st* CUcontext;
typedef struct CUmod_st* CUmodule;
typedef struct CUfunc_st* CUfunction;
typedef struct CUstream_st* CUstream;
typedef unsigned long long CUdeviceptr;
enum { ATTR_SM_COUNT = 16, ATTR_CC_MAJOR = 75, ATTR_CC_MINOR = 76 };
enum { CU_CTX_SCHED_AUTO = 0, CU_CTX_SCHED_SPIN = 1, CU_CTX_SCHED_YIELD = 2, CU_CTX_SCHED_BLOCKING_SYNC = 4 };
enum { CU_JIT_ERROR_LOG_BUFFER = 5, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES = 6 };

struct Cu {
    CUresult(CUAPI* Init)(unsigned);
    CUresult(CUAPI* DeviceGetCount)(int*);
    CUresult(CUAPI* DeviceGet)(CUdevice*, int);
    CUresult(CUAPI* DeviceGetName)(char*, int, CUdevice);
    CUresult(CUAPI* DeviceGetAttribute)(int*, int, CUdevice);
    CUresult(CUAPI* DeviceTotalMem)(size_t*, CUdevice);
    CUresult(CUAPI* DeviceGetPCIBusId)(char*, int, CUdevice);
    CUresult(CUAPI* CtxCreate)(CUcontext*, unsigned, CUdevice);
    CUresult(CUAPI* CtxDestroy)(CUcontext);
    CUresult(CUAPI* CtxSetCurrent)(CUcontext);
    CUresult(CUAPI* ModuleLoadDataEx)(CUmodule*, const void*, unsigned, int*, void**);
    CUresult(CUAPI* ModuleGetFunction)(CUfunction*, CUmodule, const char*);
    CUresult(CUAPI* ModuleUnload)(CUmodule);
    CUresult(CUAPI* MemAlloc)(CUdeviceptr*, size_t);
    CUresult(CUAPI* MemFree)(CUdeviceptr);
    CUresult(CUAPI* MemGetInfo)(size_t*, size_t*);
    CUresult(CUAPI* MemcpyHtoD)(CUdeviceptr, const void*, size_t);
    CUresult(CUAPI* MemcpyDtoH)(void*, CUdeviceptr, size_t);
    CUresult(CUAPI* MemcpyHtoDAsync)(CUdeviceptr, const void*, size_t, CUstream);
    CUresult(CUAPI* MemcpyDtoHAsync)(void*, CUdeviceptr, size_t, CUstream);
    CUresult(CUAPI* MemsetD32Async)(CUdeviceptr, unsigned, size_t, CUstream);
    CUresult(CUAPI* StreamCreate)(CUstream*, unsigned);
    CUresult(CUAPI* StreamSynchronize)(CUstream);
    CUresult(CUAPI* StreamDestroy)(CUstream);
    CUresult(CUAPI* LaunchKernel)(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, CUstream, void**,
                                  void**);
    CUresult(CUAPI* GetErrorString)(CUresult, const char**);
};
static Cu cu;
static bool g_cu_ok = false;
static std::string g_last_error;
static std::mutex g_mtx;
static std::string g_kernel_path;

static bool load_driver(std::string& err)
{
    if (g_cu_ok) return true;
#ifdef _WIN32
    HMODULE h = LoadLibraryA("nvcuda.dll");
    if (!h) { err = "nvcuda.dll not found (NVIDIA driver missing?)"; return false; }
#define SYM(field, name) cu.field = (decltype(cu.field))(void*)GetProcAddress(h, name)
#else
    void* h = dlopen("libcuda.so.1", RTLD_NOW);
    if (!h) h = dlopen("libcuda.so", RTLD_NOW);
    if (!h) { err = "libcuda.so.1 not found (NVIDIA driver missing?)"; return false; }
#define SYM(field, name) cu.field = (decltype(cu.field))dlsym(h, name)
#endif
    SYM(Init, "cuInit");
    SYM(DeviceGetCount, "cuDeviceGetCount");
    SYM(DeviceGet, "cuDeviceGet");
    SYM(DeviceGetName, "cuDeviceGetName");
    SYM(DeviceGetAttribute, "cuDeviceGetAttribute");
    SYM(DeviceTotalMem, "cuDeviceTotalMem_v2");
    SYM(DeviceGetPCIBusId, "cuDeviceGetPCIBusId");
    SYM(CtxCreate, "cuCtxCreate_v2");
    SYM(CtxDestroy, "cuCtxDestroy_v2");
    SYM(CtxSetCurrent, "cuCtxSetCurrent");
    SYM(ModuleLoadDataEx, "cuModuleLoadDataEx");
    SYM(ModuleGetFunction, "cuModuleGetFunction");
    SYM(ModuleUnload, "cuModuleUnload");
    SYM(MemAlloc, "cuMemAlloc_v2");
    SYM(MemFree, "cuMemFree_v2");
    SYM(MemGetInfo, "cuMemGetInfo_v2");
    SYM(MemcpyHtoD, "cuMemcpyHtoD_v2");
    SYM(MemcpyDtoH, "cuMemcpyDtoH_v2");
    SYM(MemcpyHtoDAsync, "cuMemcpyHtoDAsync_v2");
    SYM(MemcpyDtoHAsync, "cuMemcpyDtoHAsync_v2");
    SYM(MemsetD32Async, "cuMemsetD32Async");
    SYM(StreamCreate, "cuStreamCreate");
    SYM(StreamSynchronize, "cuStreamSynchronize");
    SYM(StreamDestroy, "cuStreamDestroy_v2");
    SYM(LaunchKernel, "cuLaunchKernel");
    SYM(GetErrorString, "cuGetErrorString");
#undef SYM
    void** p = (void**)&cu;
    for (size_t i = 0; i < sizeof(Cu) / sizeof(void*); i++)
        if (!p[i]) { err = "CUDA driver too old (missing entry point)"; return false; }
    if (cu.Init(0) != 0) { err = "cuInit failed (no usable NVIDIA GPU?)"; return false; }
    g_cu_ok = true;
    return true;
}

static std::string cu_err(const char* what, CUresult r)
{
    const char* s = nullptr;
    if (cu.GetErrorString) cu.GetErrorString(r, &s);
    return std::string(what) + ": CUDA error " + std::to_string(r) + (s ? std::string(" (") + s + ")" : std::string());
}

// ------------------------------------------------------------------ kernel images (tg_kernels.bin)
// format: "TGK1", u32 count, then count x { u32 kind (0 cubin, 1 ptx), u32 arch, u32 size, u32 offset } (offsets from file start)
struct Image { int kind, arch; std::vector<uint8_t> data; };
static std::vector<Image> g_images;

static bool load_images(std::string& err)
{
    if (!g_images.empty()) return true;
    std::string path = g_kernel_path.empty() ? std::string("tg_kernels.bin") : g_kernel_path;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { err = "kernel file not found: " + path; return false; }
    std::vector<uint8_t> all;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) all.insert(all.end(), buf, buf + n);
    fclose(f);
    auto u32 = [&](size_t o) { return (uint32_t)all[o] | ((uint32_t)all[o + 1] << 8) | ((uint32_t)all[o + 2] << 16) | ((uint32_t)all[o + 3] << 24); };
    if (all.size() < 8 || memcmp(all.data(), "TGK1", 4)) { err = "bad kernel file: " + path; return false; }
    uint32_t cnt = u32(4);
    if (8 + (size_t)cnt * 16 > all.size()) { err = "truncated kernel file: " + path; return false; }
    for (uint32_t i = 0; i < cnt; i++) {
        size_t e = 8 + (size_t)i * 16;
        uint32_t kind = u32(e), arch = u32(e + 4), size = u32(e + 8), off = u32(e + 12);
        if ((size_t)off + size > all.size()) { err = "corrupt kernel file: " + path; return false; }
        Image im;
        im.kind = (int)kind;
        im.arch = (int)arch;
        im.data.assign(all.begin() + off, all.begin() + off + size);
        if (im.kind == 1) im.data.push_back(0);   // PTX is text
        g_images.push_back(std::move(im));
    }
    return true;
}

static const Image* pick_image(int cc, std::string& what)
{
    const Image* best = nullptr;
    for (auto& im : g_images)
        if (im.kind == 0 && im.arch / 10 == cc / 10 && im.arch <= cc && (!best || im.arch > best->arch)) best = &im;
    if (best) { what = "cubin sm_" + std::to_string(best->arch); return best; }
    for (auto& im : g_images)
        if (im.kind == 1 && im.arch <= cc && (!best || im.arch > best->arch)) best = &im;
    if (best) what = "PTX compute_" + std::to_string(best->arch) + " (compiled by the driver)";
    return best;
}

// ------------------------------------------------------------------ per GPU (context + module)
struct Dev {
    int ordinal = -1, refs = 0;
    CUdevice dev = 0;
    CUcontext ctx = nullptr;
    CUmodule mod = nullptr;
    int cc = 0, sms = 0, mode = 1;
    uint64_t mem = 0;
    std::string name, image;
    CUfunction f[11] = {};
    uint64_t layout[6] = {};
    bool checked = false;
    int sched = CU_CTX_SCHED_BLOCKING_SYNC;
};
static std::map<int, Dev*> g_devs;
// host thread scheduling of the CUDA context while it waits for the GPU (per GPU; -1 = default for all).
// BLOCKING_SYNC frees the CPU (best when there are more solver threads than CPU cores), SPIN wakes up at once
// (best on fast GPUs whose runs last ~2 ms, when every solver thread has a CPU core).
static std::map<int, int> g_sched;
static int sched_for(int ordinal)
{
    auto it = g_sched.find(ordinal);
    if (it != g_sched.end()) return it->second;
    it = g_sched.find(-1);
    return it != g_sched.end() ? it->second : CU_CTX_SCHED_BLOCKING_SYNC;
}

static const char* KN[11] = { "first_b3", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d8", "last", "layout" };

static bool self_check(Dev* d, std::string& err);

static Dev* get_dev(int ordinal, std::string& err)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    auto it = g_devs.find(ordinal);
    if (it != g_devs.end()) { it->second->refs++; return it->second; }
    if (!load_driver(err) || !load_images(err)) return nullptr;
    Dev* d = new Dev();
    d->ordinal = ordinal;
    CUresult r;
    if ((r = cu.DeviceGet(&d->dev, ordinal)) != 0) { err = cu_err("cuDeviceGet", r); delete d; return nullptr; }
    char name[256] = { 0 };
    cu.DeviceGetName(name, sizeof name - 1, d->dev);
    d->name = name;
    int maj = 0, min = 0;
    cu.DeviceGetAttribute(&maj, ATTR_CC_MAJOR, d->dev);
    cu.DeviceGetAttribute(&min, ATTR_CC_MINOR, d->dev);
    cu.DeviceGetAttribute(&d->sms, ATTR_SM_COUNT, d->dev);
    size_t mem = 0;
    cu.DeviceTotalMem(&mem, d->dev);
    d->mem = mem;
    d->cc = maj * 10 + min;
    if (d->cc < 50) { err = d->name + ": compute capability " + std::to_string(maj) + "." + std::to_string(min) + " is not supported (5.0 or newer)"; delete d; return nullptr; }
    d->mode = d->cc == 50 ? 2 : 1;
    const Image* im = pick_image(d->cc, d->image);
    if (!im) { err = "no kernel image for compute capability " + std::to_string(d->cc); delete d; return nullptr; }
    d->sched = sched_for(ordinal);
    if ((r = cu.CtxCreate(&d->ctx, (unsigned)d->sched, d->dev)) != 0) { err = cu_err("cuCtxCreate", r); delete d; return nullptr; }
    char log[8192] = { 0 };
    int opts[2] = { CU_JIT_ERROR_LOG_BUFFER, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES };
    void* vals[2] = { log, (void*)(uintptr_t)sizeof log };
    if ((r = cu.ModuleLoadDataEx(&d->mod, im->data.data(), 2, opts, vals)) != 0) {
        err = cu_err("cuModuleLoadData", r) + " (" + d->image + ") " + log;
        cu.CtxDestroy(d->ctx);
        delete d;
        return nullptr;
    }
    for (int i = 0; i < 11; i++) {
        std::string fn = "tg" + std::to_string(d->mode) + "_" + KN[i];
        if ((r = cu.ModuleGetFunction(&d->f[i], d->mod, fn.c_str())) != 0) { err = cu_err(("kernel " + fn).c_str(), r); cu.CtxDestroy(d->ctx); delete d; return nullptr; }
    }
    // layout of the solver memory, from the kernels themselves
    CUdeviceptr o = 0;
    if ((r = cu.MemAlloc(&o, sizeof d->layout)) != 0) { err = cu_err("cuMemAlloc", r); cu.CtxDestroy(d->ctx); delete d; return nullptr; }
    void* args[] = { &o };
    r = cu.LaunchKernel(d->f[10], 1, 1, 1, 1, 1, 1, 0, nullptr, args, nullptr);
    if (r == 0) r = cu.MemcpyDtoH(d->layout, o, sizeof d->layout);
    cu.MemFree(o);
    if (r != 0) { err = cu_err("layout kernel", r); cu.CtxDestroy(d->ctx); delete d; return nullptr; }
    if (!self_check(d, err)) { cu.CtxDestroy(d->ctx); delete d; return nullptr; }
    d->refs = 1;
    g_devs[ordinal] = d;
    return d;
}

static void put_dev(Dev* d)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    if (--d->refs > 0) return;
    g_devs.erase(d->ordinal);
    cu.CtxSetCurrent(d->ctx);
    if (d->mod) cu.ModuleUnload(d->mod);
    cu.CtxDestroy(d->ctx);
    delete d;
}

static std::string hex(const uint8_t* b, size_t n)
{
    static const char* x = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) { s += x[b[i] >> 4]; s += x[b[i] & 15]; }
    return s;
}

// BLAKE3 device self-check (as djezo's use_list_hash): the GPU computes vector V1's list calls 0, 1, 2 and 0xfffff;
// output and list entries must equal the host helper's.
static bool self_check(Dev* d, std::string& err)
{
    if (tcash_eh_blake3_selftest() != 0) { err = "the host's BLAKE3 list hash fails its self-test"; return false; }
    CUfunction fk = nullptr;
    CUresult r = cu.ModuleGetFunction(&fk, d->mod, "tg_blake3_check");
    if (r != 0) { err = cu_err("kernel tg_blake3_check", r); return false; }
    uint8_t input[TCASH_EH_BLAKE3_INPUT_LEN];
    tcash_eh_blake3_v1_input(input);
    tcash_eh_blake3_ctx b3;
    tcash_eh_blake3_init_input(&b3, input);
    uint32_t state[11], gs[4], out[4 * 31];
    for (int i = 0; i < 8; i++) state[i] = b3.cv2[i];
    for (int i = 0; i < 3; i++) state[8 + i] = b3.tail[i];
    for (int i = 0; i < 4; i++) gs[i] = TCASH_EH_BLAKE3_V1_G[i];
    CUdeviceptr ds = 0, dg = 0, dout = 0;
    r = cu.MemAlloc(&ds, sizeof state);
    if (r == 0) r = cu.MemAlloc(&dg, sizeof gs);
    if (r == 0) r = cu.MemAlloc(&dout, sizeof out);
    if (r == 0) r = cu.MemcpyHtoD(ds, state, sizeof state);
    if (r == 0) r = cu.MemcpyHtoD(dg, gs, sizeof gs);
    if (r == 0) {
        void* args[] = { &ds, &dg, &dout };
        r = cu.LaunchKernel(fk, 1, 1, 1, 4, 1, 1, 0, nullptr, args, nullptr);
    }
    if (r == 0) r = cu.MemcpyDtoH(out, dout, sizeof out);
    if (ds) cu.MemFree(ds);
    if (dg) cu.MemFree(dg);
    if (dout) cu.MemFree(dout);
    if (r != 0) { err = cu_err("BLAKE3 self-check", r); return false; }
    for (int i = 0; i < 4; i++) {
        const uint32_t* o = out + 31 * i;
        uint8_t dev_bytes[TCASH_EH_BLAKE3_CALL_LEN], host_bytes[TCASH_EH_BLAKE3_CALL_LEN];
        for (int b = 0; b < TCASH_EH_BLAKE3_CALL_LEN; b++) dev_bytes[b] = (uint8_t)(o[b / 4] >> (8 * (b % 4)));
        tcash_eh_blake3_call(&b3, gs[i], host_bytes);
        uint32_t words[16], all[18], bucket[2], slots[2][8];
        tcash_eh_blake3_call_words(&b3, gs[i], words);
        tcash_r0_entries(words, gs[i], bucket, slots);
        all[0] = bucket[0];
        all[1] = bucket[1];
        for (int j = 0; j < 8; j++) { all[2 + j] = slots[0][j]; all[10 + j] = slots[1][j]; }
        if (memcmp(dev_bytes, host_bytes, sizeof dev_bytes) || memcmp(o + 13, all, sizeof all)) {
            err = "BLAKE3 device self-check FAILED on " + d->name + " (" + d->image + "), list call " + std::to_string(gs[i]) +
                  ": device " + hex(dev_bytes, sizeof dev_bytes) + " host " + hex(host_bytes, sizeof host_bytes) +
                  ". Refusing to mine with this GPU.";
            return false;
        }
    }
    d->checked = true;
    return true;
}

// ------------------------------------------------------------------ one solver instance
struct TgCtx {
    Dev* d = nullptr;
    CUstream st = nullptr;
    CUdeviceptr eq = 0;
    std::string err;
    std::vector<uint32_t> host;   // srealcont copy
};

static bool duped(const uint32_t* prf)
{
    std::vector<uint32_t> s(prf, prf + 512);
    std::sort(s.begin(), s.end());
    for (int i = 1; i < 512; i++)
        if (s[i] <= s[i - 1]) return true;
    return false;
}
static void sort_pair(uint32_t* a, uint32_t len)
{
    uint32_t* b = a + len;
    for (uint32_t i = 0; i < len; i++) {
        if (a[i] > b[i]) {
            for (uint32_t k = i; k < len; k++) { uint32_t t = a[k]; a[k] = b[k]; b[k] = t; }
            return;
        }
        if (a[i] < b[i]) return;
    }
}

extern "C" {

TG_API void tg_set_kernel_path(const char* path) { g_kernel_path = path ? path : ""; }

TG_API void tg_set_sched(int device, int sched)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    if (sched != CU_CTX_SCHED_AUTO && sched != CU_CTX_SCHED_SPIN && sched != CU_CTX_SCHED_YIELD) sched = CU_CTX_SCHED_BLOCKING_SYNC;
    g_sched[device] = sched;     // applies to contexts created afterwards (a GPU's context lives while it has instances)
}

TG_API int tg_sched(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->sched : 0; }

TG_API int tg_device_count(void)
{
    std::string err;
    if (!load_driver(err)) { g_last_error = err; return 0; }
    int n = 0;
    if (cu.DeviceGetCount(&n) != 0) return 0;
    return n;
}

TG_API void* tg_create(int device)
{
    std::string err;
    Dev* d = get_dev(device, err);
    if (!d) { g_last_error = err; return nullptr; }
    TgCtx* c = new TgCtx();
    c->d = d;
    CUresult r = cu.CtxSetCurrent(d->ctx);
    if (r == 0) r = cu.StreamCreate(&c->st, 0);
    if (r == 0) r = cu.MemAlloc(&c->eq, (size_t)d->layout[0]);
    if (r != 0) {
        g_last_error = cu_err("solver memory", r) + " (" + std::to_string(d->layout[0] >> 20) + " MB per instance)";
        if (c->eq) cu.MemFree(c->eq);
        if (c->st) cu.StreamDestroy(c->st);
        put_dev(d);
        delete c;
        return nullptr;
    }
    c->host.resize((size_t)(d->layout[5] / 4) + 1);
    return c;
}

TG_API void tg_destroy(void* ctx)
{
    TgCtx* c = (TgCtx*)ctx;
    if (!c) return;
    cu.CtxSetCurrent(c->d->ctx);
    if (c->eq) cu.MemFree(c->eq);
    if (c->st) cu.StreamDestroy(c->st);
    put_dev(c->d);
    delete c;
}

TG_API const char* tg_name(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->name.c_str() : ""; }
TG_API const char* tg_last_error(void* ctx) { return ctx ? ((TgCtx*)ctx)->err.c_str() : g_last_error.c_str(); }
TG_API int tg_compute_capability(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->cc : 0; }
TG_API int tg_sm_count(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->sms : 0; }
TG_API uint64_t tg_memory(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->mem : 0; }
TG_API uint64_t tg_memory_used(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->layout[0] : 0; }
TG_API const char* tg_layout(void) { return "djezo kernels, CUDA driver API"; }
TG_API const char* tg_image(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->image.c_str() : ""; }
TG_API int tg_mode(void* ctx) { return ctx ? ((TgCtx*)ctx)->d->mode : 0; }

TG_API int tg_device_bus(int device, char* bus, int len)
{
    std::string err;
    if (!load_driver(err) || !bus || len < 13) return -1;
    CUdevice dv;
    if (cu.DeviceGet(&dv, device) != 0) return -1;
    return cu.DeviceGetPCIBusId(bus, len, dv) == 0 ? 0 : -1;
}

TG_API uint64_t tg_memory_needed(int cc)
{
    // sizeof(equi<9, 1248>) / sizeof(equi<8, 640>) as measured by the layout kernels (rounded up)
    return cc == 50 ? (300ull << 20) : (470ull << 20);
}

TG_API int tg_device_info(int device, char* name, int name_len, int* cc, int* sms, uint64_t* mem)
{
    std::string err;
    if (!load_driver(err)) { g_last_error = err; return -1; }
    CUdevice dv;
    if (cu.DeviceGet(&dv, device) != 0) return -1;
    char nm[256] = { 0 };
    cu.DeviceGetName(nm, sizeof nm - 1, dv);
    if (name && name_len > 0) { strncpy(name, nm, (size_t)name_len - 1); name[name_len - 1] = 0; }
    int maj = 0, min = 0, s = 0;
    cu.DeviceGetAttribute(&maj, ATTR_CC_MAJOR, dv);
    cu.DeviceGetAttribute(&min, ATTR_CC_MINOR, dv);
    cu.DeviceGetAttribute(&s, ATTR_SM_COUNT, dv);
    size_t m = 0;
    cu.DeviceTotalMem(&m, dv);
    if (cc) *cc = maj * 10 + min;
    if (sms) *sms = s;
    if (mem) *mem = m;
    return 0;
}

TG_API int tg_solve(void* ctx, const uint8_t header108[108], const uint8_t nonce32[32], uint32_t* sols, int* nsols, double* ms)
{
    TgCtx* c = (TgCtx*)ctx;
    if (!c) return -1;
    Dev* d = c->d;
    auto t0 = std::chrono::steady_clock::now();
    CUresult r = cu.CtxSetCurrent(d->ctx);
    tcash_eh_blake3_ctx b3;
    tcash_eh_blake3_init(&b3, header108, nonce32);
    uint32_t state[11];
    for (int i = 0; i < 8; i++) state[i] = b3.cv2[i];
    for (int i = 0; i < 3; i++) state[8 + i] = b3.tail[i];
    const unsigned RB = d->mode == 1 ? 9 : 8, TH = d->mode == 1 ? 640 : 512;
    const unsigned NBUCKETS = 1u << (20 - RB), NRESTS = 1u << RB;
    // the 11 state words go into blake_h32 (a blocking copy from this stack buffer, then the stream runs)
    if (r == 0) r = cu.MemcpyHtoD(c->eq + d->layout[1], state, sizeof state);
    if (r == 0) r = cu.MemsetD32Async(c->eq + d->layout[2], 0, (size_t)(d->layout[3] / 4), c->st);
    void* args[] = { &c->eq };
    struct L { int k; unsigned g, b; } plan[10] = {
        { 0, (1u << 20) / 128, 128 }, { 1, 4096, 512 }, { 2, NBUCKETS, TH }, { 3, NBUCKETS, TH }, { 4, NBUCKETS, TH },
        { 5, NBUCKETS, TH }, { 6, NBUCKETS, NRESTS }, { 7, NBUCKETS, NRESTS }, { 8, NBUCKETS, NRESTS }, { 9, 4096, 128 } };
    for (int i = 0; i < 10 && r == 0; i++)
        r = cu.LaunchKernel(d->f[plan[i].k], plan[i].g, 1, 1, plan[i].b, 1, 1, 0, c->st, args, nullptr);
    if (r == 0) r = cu.MemcpyDtoHAsync(c->host.data(), c->eq + d->layout[4], (size_t)d->layout[5], c->st);
    if (r == 0) r = cu.StreamSynchronize(c->st);
    if (r != 0) { c->err = cu_err("solve", r); return -2; }
    const uint32_t* sc = c->host.data();
    uint32_t n = sc[9 * 512];
    int k = 0;
    for (uint32_t s = 0; s < n && s < 9 && k < TG_MAX_SOLS; s++) {
        uint32_t idx[512];
        memcpy(idx, sc + (size_t)s * 512, sizeof idx);
        if (duped(idx)) continue;
        for (uint32_t level = 0; level < 9; level++)
            for (uint32_t i = 0; i < 512; i += (2u << level)) sort_pair(&idx[i], 1u << level);
        memcpy(sols + (size_t)k * TG_SOL_INDICES, idx, sizeof idx);
        k++;
    }
    if (nsols) *nsols = k;
    if (ms) *ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return 0;
}

} // extern "C"
