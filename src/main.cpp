// TCashMiner - GPU miner for TCASH (TCSH), Equihash(200,9) with TCASH's BLAKE3 list hash, Zcash-style
// stratum (s-nomp pool.tcash.one, GPU port 3334).  No developer fee.
// Host: Apache-2.0 (from YecMiner).  GPU engine: djezo's CUDA solver as patched by the TCASH developers
// (tcash-nheqminer cuda_djezo, GPL-3.0), precompiled per architecture (sm_50 .. sm_120 + PTX) in tg_kernels.bin
// and driven through the CUDA driver API (gpu/tg_engine.cpp): no CUDA toolkit needed, any NVIDIA card with a
// recent driver.  Solver instances per GPU are measured once per card model and cached (tcashminer_tune.txt).
//
//   tcashminer.exe                     mine with tcashminer.conf
//   tcashminer.exe --test              CPU checks (BLAKE3 self-test, official vectors) + GPU solver vs vectors
//   tcashminer.exe --bench [seconds]   Sol/s benchmark on the selected GPUs
//
// Options (also key=value lines in tcashminer.conf, without "--"):
//   -o / --pool URL (repeatable, failover order)   -u / --user ADDRESS.RIG   -p / --pass X
//   --gpus 0,1|all   --stats N (seconds)   --log FILE   --args-file FILE   --cafile FILE
//   --instances N (0 = auto)   --sched auto|spin|yield|blocking   --status-file FILE (JSON: Sol/s per GPU and PCI bus, shares, blocks, uptime)
//   -o http://host:port (or --solo) = solo mining on a TCASH node
//
// Stratum (s-nomp, Zcash / ZIP 301 style):
//   -> mining.subscribe [agent]                  <- [session, extranonce1]
//   -> mining.authorize [user, pass]             <- true
//   <- mining.set_target [target_hex_be]         (authoritative share target)
//   <- mining.set_difficulty [d]                 (difficulty 1 = target 2^243 - 1; ignored after a set_target)
//   <- mining.notify [job, version, prevhash, merkleroot, reserved, time, bits, clean, "200_9"]
//   -> mining.submit [user, job, time, nonce2, "fd4005" + solution(1344 bytes)]
//
// Solo (--solo http://127.0.0.1:PORT [--rpcauth user:pass]): getblocktemplate from the node (zebrad of TCASH) every
// 2 s, the node's own coinbase (it pays the node's mining.miner_address), header = version | previousblockhash |
// defaultroots.merkleroot | blockcommitmentshash | curtime | bits | nonce; every solution under "target" is sent with
// submitblock (header || fd4005 || solution || compactsize(ntx) || coinbase || transactions). All GPUs in one process.
// Header fields are sent in serialized byte order; nonce (32 bytes) = extranonce1 || nonce2.
// A share is valid when SHA256d(header || fd4005 || solution) <= share target.
#include <stdio.h>
#include <stdlib.h>
#include <cstdlib>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <math.h>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include <set>
#include <mutex>
#include <thread>
#include <atomic>
#include <chrono>
#include <memory>
#include <random>
#include <algorithm>
#include <signal.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "eq_host.h"
#include "eq_vectors.h"
#include "json.h"
#include "tls_conn.h"
#include "http_rpc.h"
#include "../gpu/tg_api.h"

#define TCASHMINER_VERSION "1.1.0"

using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------------------
// logging
// ---------------------------------------------------------------------------
static std::mutex g_log_mtx;
static FILE* g_logf = nullptr;

static void logf_(const char* fmt, ...)
{
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    time_t t = time(nullptr);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
    std::lock_guard<std::mutex> lk(g_log_mtx);
    printf("[%s] %s\n", ts, msg);
    fflush(stdout);
    if (g_logf) { fprintf(g_logf, "[%s] %s\n", ts, msg); fflush(g_logf); }
}
#define LOG(...) logf_(__VA_ARGS__)

// ---------------------------------------------------------------------------
// hex / target helpers
// ---------------------------------------------------------------------------
static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static std::string strip0x(const std::string& s)
{
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return s.substr(2);
    return s;
}
static bool hex_to_bytes(const std::string& h0, uint8_t* out, size_t n)
{
    std::string h = strip0x(h0);
    if (h.size() != 2 * n) return false;
    for (size_t i = 0; i < n; i++) {
        int a = hexval(h[2 * i]), b = hexval(h[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)(a * 16 + b);
    }
    return true;
}
static std::string to_hex(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s(2 * n, '0');
    for (size_t i = 0; i < n; i++) { s[2 * i] = d[p[i] >> 4]; s[2 * i + 1] = d[p[i] & 15]; }
    return s;
}
// value of a big-endian 256-bit number
static double be_value(const uint8_t t[32])
{
    double v = 0;
    for (int i = 0; i < 32; i++) v = v * 256.0 + t[i];
    return v;
}
// share difficulty as s-nomp counts it for TCASH: difficulty 1 = target 2^243 - 1
static double share_diff(const uint8_t t[32])
{
    double v = be_value(t);
    return v > 0 ? pow(2.0, 243) / v : 0;
}
static void share_diff_to_target(double diff, uint8_t out[32])
{
    memset(out, 0, 32);
    if (diff <= 0) { memset(out, 0xff, 32); return; }
    double v = pow(2.0, 243) / diff;
    for (int i = 31; i >= 0; i--) {
        double q = floor(v / 256.0);
        out[i] = (uint8_t)(v - q * 256.0);
        v = q;
    }
    if (v >= 1) memset(out, 0xff, 32);
}
// network difficulty on the same scale (difficulty 1 = 2^243)
static double network_diff(const uint8_t t[32])
{
    double v = be_value(t);
    return v > 0 ? pow(2.0, 243) / v : 0;
}
// SHA256d output (little-endian number) <= big-endian target
static bool hash_le_target(const uint8_t h[32], const uint8_t t[32])
{
    for (int i = 0; i < 32; i++) {
        uint8_t a = h[31 - i], b = t[i];
        if (a != b) return a < b;
    }
    return true;
}
// nBits given as 4 little-endian bytes (header order) -> big-endian target
static bool nbits_le_target(const uint8_t b[4], uint8_t out[32])
{
    uint32_t nb = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    int exp = (int)(nb >> 24);
    uint32_t man = nb & 0x7fffff;
    memset(out, 0, 32);
    if (exp < 3 || exp > 32 || !man) return false;
    int pos = 32 - exp;
    out[pos] = (uint8_t)(man >> 16);
    out[pos + 1] = (uint8_t)(man >> 8);
    out[pos + 2] = (uint8_t)man;
    return true;
}

// ---------------------------------------------------------------------------
// configuration
// ---------------------------------------------------------------------------
struct Config {
    std::vector<std::string> pools;
    std::string user, pass = "x";
    std::string solo;               // http://host:port of a TCASH node (solo mining)
    std::string rpcauth;            // user:pass for the node RPC (empty = none)
    int instances = 0;              // solver instances per GPU (0 = automatic: measured once, cached)
    std::string sched = "auto";     // CUDA host scheduling: auto (measured) | spin | yield | blocking
    std::string status_file;        // JSON status written every stats period (HiveOS h-stats.sh)
    std::vector<int> gpus;          // empty = all
    std::string cafile;
    int stats = 30;
    std::string logfile;
    bool test = false;
    bool bench = false;
    bool profile = false;
    int bench_seconds = 60;
    std::string exe_dir = ".";
};

static const char* sched_name(int code);

static std::string trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static bool apply_option(Config& c, const std::string& key, const std::string& val)
{
    std::string k = key;
    while (!k.empty() && k[0] == '-') k.erase(0, 1);
    if (k == "o" || k == "pool" || k == "url") c.pools.push_back(val);
    else if (k == "u" || k == "user") c.user = val;
    else if (k == "p" || k == "pass") c.pass = val;
    else if (k == "gpus" || k == "devices") {
        c.gpus.clear();
        if (val != "all" && !val.empty()) {
            size_t p = 0;
            while (p <= val.size()) {
                size_t q = val.find(',', p);
                std::string one = trim(val.substr(p, q == std::string::npos ? std::string::npos : q - p));
                if (!one.empty()) c.gpus.push_back(atoi(one.c_str()));
                if (q == std::string::npos) break;
                p = q + 1;
            }
        }
    }
    else if (k == "cafile") c.cafile = val;
    else if (k == "solo") c.solo = val;
    else if (k == "rpcauth") c.rpcauth = val;
    else if (k == "instances") c.instances = atoi(val.c_str());
    else if (k == "sched") c.sched = val;
    else if (k == "status-file" || k == "status_file") c.status_file = val;
    else if (k == "stats") c.stats = atoi(val.c_str());
    else if (k == "log") c.logfile = val;
    else return false;
    return true;
}

static bool load_config_file(Config& c, const std::string& path)
{
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return false;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        std::string l = trim(line);
        if (l.empty() || l[0] == '#' || l[0] == ';') continue;
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(l.substr(0, eq)), v = trim(l.substr(eq + 1));
        if (!apply_option(c, k, v)) fprintf(stderr, "config: unknown key '%s'\n", k.c_str());
    }
    fclose(f);
    return true;
}

static std::string exe_directory(const char* argv0)
{
#ifdef _WIN32
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, buf, MAX_PATH);
    std::string p = n ? std::string(buf, n) : std::string(argv0);
#else
    std::string p = argv0;
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) p.assign(buf, (size_t)n);
#endif
    size_t s = p.find_last_of("\\/");
    return s == std::string::npos ? "." : p.substr(0, s);
}

static bool file_exists(const std::string& p)
{
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// ---------------------------------------------------------------------------
// shared mining state
// ---------------------------------------------------------------------------
struct PoolJob {
    uint64_t seq = 0;
    std::string job_id, ntime_hex;
    uint8_t header[108];             // version .. bits (serialized order)
    uint8_t target[32];              // share target, big-endian
    uint8_t net_target[32];          // from nbits (zero if unknown)
    bool clean = false;
    uint8_t xn[32];
    size_t xn_len = 0;
    // solo: transactions of the template (coinbase first), height
    std::vector<std::string> txs;
    long long height = 0;
};

struct Share {
    std::shared_ptr<const PoolJob> job;
    uint64_t seq;
    std::string job_id, ntime_hex, nonce2_hex, sol_hex, hash_hex;
    int gpu;
    bool block;
};

static std::atomic<bool> g_running(true);
static std::atomic<int> g_gpu_failed(0);
static std::mutex g_mtx;
static std::shared_ptr<const PoolJob> g_job;
static bool g_paused = true;
static uint64_t g_job_seq = 0;
static uint64_t g_clean_seq = 0;          // seq of the last job with clean = true
static std::deque<Share> g_shares;

struct GpuStat {
    std::atomic<uint64_t> runs{ 0 };
    std::atomic<uint64_t> sols{ 0 };        // valid solutions (CPU-checked)
    std::atomic<uint64_t> dupes{ 0 };       // candidates with repeated indices (normal)
    std::atomic<uint64_t> bad{ 0 };         // candidates that failed the CPU check (GPU error)
    std::atomic<uint64_t> shares{ 0 };
    std::atomic<int> run_ms{ 0 };
    std::atomic<bool> alive{ false };
    std::atomic<long long> beat_ms{ 0 };
    std::string name;
    int dev = -1;
};
static std::vector<std::unique_ptr<GpuStat>> g_stats;

static long long now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

#define KM_STUCK_MS 20000
static void deadline_watchdog(int seconds, const char* what)
{
    std::thread([seconds, what]() {
        for (int i = 0; i < seconds * 10; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        LOG("%s TIMEOUT after %d s: a GPU is stuck (unstable clocks?), exiting with code 5", what, seconds);
        fflush(nullptr);
        std::_Exit(5);
    }).detach();
}

static std::atomic<uint64_t> g_accepted(0), g_rejected(0), g_blocks(0);
static void on_signal(int) { g_running = false; }

// Candidates of one run -> valid ordered solutions (indices); counts duplicates / errors.
static void filter_candidates(const uint8_t header[EQ_HEADER_BYTES], const uint32_t* sols, int nc,
                              std::vector<std::vector<uint32_t>>& out, int& dupes, int& bad, std::string* why_bad)
{
    std::set<std::vector<uint32_t>> seen;
    for (int c = 0; c < nc; c++) {
        std::vector<uint32_t> idx(sols + (size_t)c * EQ_SOL_INDICES, sols + (size_t)(c + 1) * EQ_SOL_INDICES);
        if (!eq_distinct(idx.data())) { dupes++; continue; }
        eq_canonical(idx.data());
        if (seen.count(idx)) { dupes++; continue; }
        std::string why;
        if (!eq_validate(header, idx.data(), &why)) {
            bad++;
            if (why_bad) *why_bad = why;
            continue;
        }
        seen.insert(idx);
        out.push_back(idx);
    }
}

// ---------------------------------------------------------------------------
// GPU worker
// ---------------------------------------------------------------------------
static void gpu_worker(const Config& cfg, int idx, int dev)
{
    (void)cfg;
    GpuStat& st = *g_stats[idx];
    void* g = tg_create(dev);
    if (!g) {
        LOG("GPU %d: init failed: %s", dev, tg_last_error(nullptr));
        g_gpu_failed = dev + 1;
        g_running = false;
        return;
    }
    st.name = tg_name(g);
    st.beat_ms = now_ms();
    st.alive = true;
#ifdef TG_STATIC
    LOG("GPU %d: %s, sm_%d, %d SMs, %.0f MB (solver uses %.0f MB per instance), kernels %s, mode %d, sched %s, BLAKE3 self-check passed",
        dev, st.name.c_str(), tg_compute_capability(g), tg_sm_count(g), tg_memory(g) / 1048576.0, tg_memory_used(g) / 1048576.0,
        tg_image(g), tg_mode(g), sched_name(tg_sched(g)));
#else
    LOG("GPU %d: %s, sm_%d, %d SMs, %.0f MB (solver uses %.0f MB), %s, BLAKE3 self-check passed", dev, st.name.c_str(), tg_compute_capability(g),
        tg_sm_count(g), tg_memory(g) / 1048576.0, tg_memory_used(g) / 1048576.0, tg_layout());
#endif

    std::mt19937_64 rng((uint64_t)Clock::now().time_since_epoch().count() ^ ((uint64_t)dev << 40) ^ ((uint64_t)idx << 52));
    const uint32_t session = (uint32_t)rng();
    uint64_t counter = 0;
    std::vector<uint32_t> sols((size_t)TG_MAX_SOLS * EQ_SOL_INDICES);

    while (g_running) {
        st.beat_ms = now_ms();
        std::shared_ptr<const PoolJob> job;
        bool paused;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            job = g_job;
            paused = g_paused;
        }
        if (paused || !job) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }

        // nonce = extranonce1 || nonce2; nonce2 = gpu index, session (4 bytes), counter (8 bytes LE), zeros
        uint8_t header[EQ_HEADER_BYTES];
        memcpy(header, job->header, 108);
        uint8_t* nonce = header + 108;
        memset(nonce, 0, 32);
        memcpy(nonce, job->xn, job->xn_len);
        uint8_t tmp[13];
        tmp[0] = (uint8_t)idx;
        for (int i = 0; i < 4; i++) tmp[1 + i] = (uint8_t)(session >> (8 * i));
        for (int i = 0; i < 8; i++) tmp[5 + i] = (uint8_t)(counter >> (8 * i));
        const size_t n2 = 32 - job->xn_len;
        if (n2 >= 13) memcpy(nonce + job->xn_len, tmp, 13);
        else {   // short nonce2: gpu index + counter only
            nonce[job->xn_len] = (uint8_t)idx;
            for (size_t i = 1; i < n2; i++) nonce[job->xn_len + i] = (uint8_t)(counter >> (8 * (i - 1)));
        }
        counter++;

        int nc = 0;
        double ms = 0;
        if (tg_solve(g, header, nonce, sols.data(), &nc, &ms) != 0) {
            LOG("GPU %d: CUDA error: %s", dev, tg_last_error(g));
            g_gpu_failed = dev + 1;
            g_running = false;
            break;
        }
        st.runs++;
        st.run_ms = (int)ms;
        st.beat_ms = now_ms();
        std::vector<std::vector<uint32_t>> good;
        int dupes = 0, bad = 0;
        std::string why;
        filter_candidates(header, sols.data(), nc, good, dupes, bad, &why);
        st.dupes += dupes;
        if (bad) {
            st.bad += bad;
            LOG("GPU %d: %d WRONG solution(s) rejected by the CPU check (%s): unstable clocks?", dev, bad, why.c_str());
        }
        st.sols += good.size();
        if (good.empty()) continue;
        bool stale;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            stale = g_clean_seq > job->seq;
        }
        if (stale) continue;
        for (auto& s : good) {
            uint8_t sol[EQ_SOL_BYTES], h[32];
            eq_compress(s.data(), sol);
            eq_block_hash(header, sol, h);
            if (!hash_le_target(h, job->target)) continue;
            Share sh;
            sh.job = job;
            sh.seq = job->seq;
            sh.job_id = job->job_id;
            sh.ntime_hex = job->ntime_hex;
            sh.nonce2_hex = to_hex(nonce + job->xn_len, n2);
            sh.sol_hex = "fd4005" + to_hex(sol, EQ_SOL_BYTES);
            uint8_t hb[32];
            for (int i = 0; i < 32; i++) hb[i] = h[31 - i];
            sh.hash_hex = to_hex(hb, 32);
            sh.gpu = dev;
            sh.block = hash_le_target(h, job->net_target);
            st.shares++;
            if (sh.block) LOG("GPU %d: BLOCK candidate (hash %s)", dev, sh.hash_hex.c_str());
            std::lock_guard<std::mutex> lk(g_mtx);
            g_shares.push_back(sh);
        }
    }
    st.alive = false;
    tg_destroy(g);
}

// ---------------------------------------------------------------------------
// pool client (Zcash-style equihash stratum)
// ---------------------------------------------------------------------------
struct Pending { int gpu; std::string job_id, hash; bool block; };

static const json::Value* arr_at(const json::Value* a, size_t i)
{
    if (!a || !a->is_arr() || a->arr.size() <= i) return nullptr;
    return &a->arr[i];
}
static std::string arr_str(const json::Value* a, size_t i)
{
    const json::Value* v = arr_at(a, i);
    return (v && (v->is_str() || v->is_num())) ? v->s : std::string();
}
static bool arr_bool(const json::Value* a, size_t i)
{
    const json::Value* v = arr_at(a, i);
    return v && v->is_bool() && v->b;
}

// Equihash parameters of a job: "200_9" (s-nomp) or [200, 9]; empty = not given
static bool job_params_ok(const json::Value* p, std::string& given)
{
    for (size_t k = 8; k <= 9; k++) {
        const json::Value* v = arr_at(p, k);
        if (!v || v->is_null()) continue;
        if (v->is_str()) {
            if (v->s == "200_9" || v->s == "200,9") { given = v->s; return true; }
            if (v->s.find('_') != std::string::npos || v->s.find(',') != std::string::npos) { given = v->s; return false; }
            continue;   // a personalization string or anything else: ignored
        }
        if (v->is_arr()) {
            given = json::dump(*v);
            return v->arr.size() == 2 && v->arr[0].is_num() && v->arr[1].is_num() && atoi(v->arr[0].s.c_str()) == 200 &&
                   atoi(v->arr[1].s.c_str()) == 9;
        }
    }
    given.clear();
    return true;
}

static bool parse_notify(const json::Value* p, const uint8_t* xn, size_t xn_len, const uint8_t target[32], PoolJob& j, std::string& why)
{
    j.job_id = arr_str(p, 0);
    if (j.job_id.empty()) { why = "missing job id"; return false; }
    struct F { size_t i, off, n; const char* name; } f[] = {
        { 1, 0, 4, "version" }, { 2, 4, 32, "prevhash" }, { 3, 36, 32, "merkleroot" },
        { 4, 68, 32, "reserved" }, { 5, 100, 4, "time" }, { 6, 104, 4, "bits" } };
    for (auto& x : f)
        if (!hex_to_bytes(arr_str(p, x.i), j.header + x.off, x.n)) { why = std::string("bad ") + x.name; return false; }
    std::string given;
    if (!job_params_ok(p, given)) { why = "not an Equihash 200,9 job (" + given + ")"; return false; }
    j.ntime_hex = strip0x(arr_str(p, 5));
    j.clean = arr_bool(p, 7);
    memcpy(j.target, target, 32);
    if (!nbits_le_target(j.header + 104, j.net_target)) memset(j.net_target, 0, 32);
    memset(j.xn, 0, sizeof j.xn);
    memcpy(j.xn, xn, xn_len);
    j.xn_len = xn_len;
    return true;
}

static void pool_worker(const Config& cfg)
{
    TlsConn conn;
    size_t pool_idx = 0;
    int backoff = 2;
    while (g_running) {
        std::string url = cfg.pools[pool_idx % cfg.pools.size()];
        LOG("pool: connecting to %s", url.c_str());
        if (!conn.connect(url, cfg.cafile, 10000)) {
            LOG("pool: %s", conn.error().c_str());
            pool_idx++;
            for (int i = 0; i < backoff * 10 && g_running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            backoff = backoff * 2 > 60 ? 60 : backoff * 2;
            continue;
        }
        LOG("pool: connected to %s", conn.host().c_str());
        int next_id = 3;
        std::map<int, Pending> pending;
        bool subscribed = false, authorized = false;
        uint8_t xn[32] = { 0 };
        size_t xn_len = 0;
        uint8_t target[32];
        share_diff_to_target(0.25, target);   // until the pool says otherwise (GPU port start difficulty)
        bool have_set_target = false;
        json::Value last_notify;
        bool have_notify = false;
        int raw_lines = 0;
        auto t_conn = Clock::now();
        auto t_rx = Clock::now();
        conn.send_line(std::string("{\"id\":1,\"method\":\"mining.subscribe\",\"params\":[") +
                       json::quote(std::string("tcashminer/") + TCASHMINER_VERSION) + "]}");
        bool lost = false;

        auto take_job = [&](const json::Value* params) {
            if (!subscribed) return;
            auto j = std::make_shared<PoolJob>();
            std::string why;
            if (!parse_notify(params, xn, xn_len, target, *j, why)) {
                LOG("pool: ignoring job: %s: %.300s", why.c_str(), json::dump(*params).c_str());
                return;
            }
            {
                std::lock_guard<std::mutex> lk(g_mtx);
                j->seq = ++g_job_seq;
                if (j->clean) g_clean_seq = j->seq;
                g_job = j;
                g_paused = false;
            }
            LOG("pool: new job %s%s (share difficulty %.4g, network difficulty %.4g)", j->job_id.c_str(), j->clean ? " (new block)" : "",
                share_diff(j->target), network_diff(j->net_target));
        };

        while (g_running && !lost) {
            std::vector<std::string> lines;
            if (!conn.poll_lines(lines, 100)) { LOG("pool: %s", conn.error().c_str()); lost = true; break; }
            if (!lines.empty()) t_rx = Clock::now();
            for (auto& line : lines) {
                if (raw_lines < 6) { raw_lines++; LOG("pool <- %.400s", line.c_str()); }
                json::Value v;
                if (!json::parse(line, v) || !v.is_obj()) { LOG("pool: unparsable line: %.200s", line.c_str()); continue; }
                const json::Value* method = v.get("method");
                const json::Value* params = v.get("params");
                if (method && method->is_str()) {
                    const std::string& m = method->s;
                    if (m == "mining.notify") {
                        last_notify = params ? *params : json::Value();
                        have_notify = true;
                        take_job(params);
                    } else if (m == "mining.set_target") {
                        std::string t = arr_str(params, 0);
                        uint8_t be[32];
                        if (hex_to_bytes(t, be, 32)) {
                            memcpy(target, be, 32);
                            have_set_target = true;
                            LOG("pool: share target %s (difficulty %.4g)", strip0x(t).c_str(), share_diff(target));
                            if (have_notify) take_job(&last_notify);   // applies to the current job
                        } else LOG("pool: bad set_target: %.200s", line.c_str());
                    } else if (m == "mining.set_difficulty") {
                        double d = atof(arr_str(params, 0).c_str());
                        if (have_set_target) {
                            uint8_t t2[32];
                            share_diff_to_target(d, t2);
                            double ratio = share_diff(target) > 0 ? d / share_diff(target) : 0;
                            if (ratio < 0.99 || ratio > 1.01)
                                LOG("pool: share difficulty %.4g announced, but the set_target in use means %.4g: set_target kept", d, share_diff(target));
                        } else {
                            share_diff_to_target(d, target);
                            LOG("pool: share difficulty %.4g (target 2^243 / d)", d);
                            if (have_notify) take_job(&last_notify);
                        }
                    } else if (m == "mining.set_extranonce") {
                        std::string x = strip0x(arr_str(params, 0));
                        if (!x.empty() && x.size() <= 48 && x.size() % 2 == 0) {
                            xn_len = x.size() / 2;
                            memset(xn, 0, sizeof xn);
                            hex_to_bytes(x, xn, xn_len);
                            LOG("pool: new extranonce1 %s", x.c_str());
                            if (have_notify) take_job(&last_notify);
                        }
                    } else if (m == "client.reconnect") {
                        LOG("pool: reconnect requested");
                        lost = true;
                    } else if (m == "client.show_message") {
                        LOG("pool message: %s", arr_str(params, 0).c_str());
                    } else {
                        LOG("pool: unhandled method %s: %.300s", m.c_str(), line.c_str());
                    }
                    continue;
                }
                long long id = v.num("id", -1);
                const json::Value* result = v.get("result");
                const json::Value* error = v.get("error");
                bool has_err = error && !error->is_null();
                if (id == 1) {
                    std::string x = strip0x(arr_str(result, 1));
                    if (has_err || x.size() > 48 || x.size() % 2) {
                        LOG("pool: subscribe refused: %s", line.c_str());
                        lost = true;
                        break;
                    }
                    xn_len = x.size() / 2;
                    memset(xn, 0, sizeof xn);
                    if (xn_len) hex_to_bytes(x, xn, xn_len);
                    subscribed = true;
                    LOG("pool: subscribed, extranonce1 '%s' (%d nonce bytes left)", x.c_str(), 32 - (int)xn_len);
                    conn.send_line(std::string("{\"id\":2,\"method\":\"mining.authorize\",\"params\":[") + json::quote(cfg.user) + "," +
                                   json::quote(cfg.pass) + "]}");
                    continue;
                }
                if (id == 2) {
                    bool ok = !has_err && result && ((result->is_bool() && result->b) || (!result->is_null() && !result->is_bool()));
                    if (!ok) {
                        LOG("pool: authorization refused: %s", line.c_str());
                        lost = true;
                        backoff = 60;
                        break;
                    }
                    authorized = true;
                    backoff = 2;
                    LOG("pool: authorized as %s", cfg.user.c_str());
                    if (have_notify) take_job(&last_notify);
                    continue;
                }
                auto it = pending.find((int)id);
                if (it == pending.end()) { LOG("pool: unexpected reply: %.300s", line.c_str()); continue; }
                Pending pd = it->second;
                pending.erase(it);
                bool acc = !has_err && result && !result->is_null() && !(result->is_bool() && !result->b);
                if (acc) {
                    g_accepted++;
                    if (pd.block) g_blocks++;
                    LOG("share accepted (GPU %d)%s %s  [%llu/%llu]", pd.gpu, pd.block ? " BLOCK" : "", pd.hash.substr(0, 16).c_str(),
                        (unsigned long long)g_accepted.load(), (unsigned long long)(g_accepted.load() + g_rejected.load()));
                } else {
                    g_rejected++;
                    LOG("share REJECTED (GPU %d) job %s: %s  [%llu/%llu]", pd.gpu, pd.job_id.c_str(),
                        has_err ? json::dump(*error).c_str() : line.c_str(),
                        (unsigned long long)g_accepted.load(), (unsigned long long)(g_accepted.load() + g_rejected.load()));
                }
            }
            if (lost) break;
            if (authorized) {
                std::deque<Share> q;
                {
                    std::lock_guard<std::mutex> lk(g_mtx);
                    q.swap(g_shares);
                }
                for (auto& s : q) {
                    int id = next_id++;
                    pending[id] = Pending{ s.gpu, s.job_id, s.hash_hex, s.block };
                    std::string msg = "{\"id\":" + std::to_string(id) + ",\"method\":\"mining.submit\",\"params\":[" + json::quote(cfg.user) + "," +
                                      json::quote(s.job_id) + "," + json::quote(s.ntime_hex) + "," + json::quote(s.nonce2_hex) + "," +
                                      json::quote(s.sol_hex) + "]}";
                    if (g_accepted.load() + g_rejected.load() < 2) LOG("pool -> %.300s...", msg.c_str());
                    if (!conn.send_line(msg)) { LOG("pool: send failed: %s", conn.error().c_str()); lost = true; break; }
                }
            } else if (std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - t_conn).count() > 60) {
                LOG("pool: no authorization within 60 s");
                lost = true;
            }
            if (lost) break;
            if (Clock::now() - t_rx > std::chrono::seconds(300)) { LOG("pool: nothing received for 300 s, reconnecting"); lost = true; }
        }
        conn.close();
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            g_paused = true;
            g_job.reset();
            g_shares.clear();
        }
        if (!g_running) break;
        pool_idx++;
        LOG("pool: disconnected, retrying in %d s", backoff);
        for (int i = 0; i < backoff * 10 && g_running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        backoff = backoff * 2 > 60 ? 60 : backoff * 2;
    }
}


// ---------------------------------------------------------------------------
// solo mining against a TCASH node (getblocktemplate / submitblock)
// ---------------------------------------------------------------------------
static bool hex_rev_to(const std::string& hex, uint8_t* out, size_t n)
{
    uint8_t tmp[64];
    if (n > sizeof tmp || !hex_to_bytes(hex, tmp, n)) return false;
    for (size_t i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    return true;
}
static std::string varint_hex(size_t n)
{
    uint8_t b[9];
    size_t len;
    if (n < 0xfd) { b[0] = (uint8_t)n; len = 1; }
    else if (n <= 0xffff) { b[0] = 0xfd; b[1] = (uint8_t)n; b[2] = (uint8_t)(n >> 8); len = 3; }
    else { b[0] = 0xfe; for (int i = 0; i < 4; i++) b[1 + i] = (uint8_t)(n >> (8 * i)); len = 5; }
    return to_hex(b, len);
}

// template -> job; why on failure
static bool parse_template(const json::Value& r, PoolJob& j, std::string& prev_hex, std::string& why)
{
    long long version = r.num("version", -1);
    prev_hex = r.str("previousblockhash");
    const json::Value* roots = r.get("defaultroots");
    std::string merkle = roots ? roots->str("merkleroot") : "";
    std::string commit = r.str("blockcommitmentshash");
    if (commit.empty() && roots) commit = roots->str("blockcommitmentshash");
    long long curtime = r.num("curtime", 0);
    std::string bits = r.str("bits"), target = r.str("target");
    const json::Value* cb = r.get("coinbasetxn");
    std::string cbdata = cb ? cb->str("data") : "";
    if (version < 0 || curtime <= 0) { why = "no version / curtime"; return false; }
    if (cbdata.empty()) { why = "no coinbasetxn (is mining.miner_address set in zebrad.toml?)"; return false; }
    uint8_t* h = j.header;
    for (int i = 0; i < 4; i++) h[i] = (uint8_t)((uint64_t)version >> (8 * i));
    if (!hex_rev_to(prev_hex, h + 4, 32)) { why = "bad previousblockhash"; return false; }
    if (!hex_rev_to(merkle, h + 36, 32)) { why = "bad defaultroots.merkleroot"; return false; }
    if (!hex_rev_to(commit, h + 68, 32)) { why = "bad blockcommitmentshash"; return false; }
    for (int i = 0; i < 4; i++) h[100 + i] = (uint8_t)((uint64_t)curtime >> (8 * i));
    if (!hex_rev_to(bits, h + 104, 4)) { why = "bad bits"; return false; }
    if (!hex_to_bytes(target, j.target, 32)) { why = "bad target"; return false; }
    memcpy(j.net_target, j.target, 32);
    j.txs.clear();
    j.txs.push_back(cbdata);
    const json::Value* txs = r.get("transactions");
    if (txs && txs->is_arr())
        for (auto& t : txs->arr) {
            std::string d = t.str("data");
            if (d.empty()) { why = "transaction without data"; return false; }
            j.txs.push_back(d);
        }
    j.height = r.num("height", 0);
    j.job_id = "h" + std::to_string(j.height);
    j.ntime_hex = to_hex(h + 100, 4);
    j.xn_len = 0;
    memset(j.xn, 0, sizeof j.xn);
    return true;
}

static void solo_worker(const Config& cfg)
{
    HttpRpc rpc;
    if (!rpc.set_url(cfg.solo, cfg.rpcauth)) { LOG("solo: %s", rpc.err.c_str()); g_running = false; return; }
    std::string last_prev;
    auto t_job = Clock::now() - std::chrono::hours(1);
    bool node_ok = false;
    auto t_ok = Clock::now() - std::chrono::hours(1);
    while (g_running) {
        // 1) template
        std::string body;
        json::Value v;
        if (!rpc.call("getblocktemplate", "[]", body, 15000) || !json::parse(body, v) || !v.is_obj()) {
            if (node_ok || last_prev.empty()) LOG("solo: getblocktemplate failed: %s %.200s", rpc.err.c_str(), body.c_str());
            node_ok = false;
            if (Clock::now() - t_ok > std::chrono::seconds(120)) { std::lock_guard<std::mutex> lk(g_mtx); g_paused = true; }   // keep the last job for 2 min
            for (int i = 0; i < 50 && g_running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        const json::Value* err = v.get("error");
        const json::Value* r = v.get("result");
        if ((err && !err->is_null()) || !r || !r->is_obj()) {
            if (node_ok || last_prev.empty()) LOG("solo: getblocktemplate error: %.300s", body.c_str());
            node_ok = false;
            if (Clock::now() - t_ok > std::chrono::seconds(120)) { std::lock_guard<std::mutex> lk(g_mtx); g_paused = true; }   // keep the last job for 2 min
            for (int i = 0; i < 50 && g_running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        if (!node_ok) LOG("solo: node answers (%s)", cfg.solo.c_str());
        node_ok = true;
        t_ok = Clock::now();
        auto j = std::make_shared<PoolJob>();
        std::string prev, why;
        if (!parse_template(*r, *j, prev, why)) {
            LOG("solo: unusable template: %s", why.c_str());
            for (int i = 0; i < 50 && g_running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        bool new_block = prev != last_prev;
        if (new_block || Clock::now() - t_job > std::chrono::seconds(20)) {
            j->clean = new_block;
            {
                std::lock_guard<std::mutex> lk(g_mtx);
                j->seq = ++g_job_seq;
                if (j->clean) g_clean_seq = j->seq;
                g_job = j;
                g_paused = false;
            }
            if (new_block)
                LOG("solo: height %lld, %zu transaction(s), network difficulty %.4g", j->height, j->txs.size() - 1, network_diff(j->target));
            last_prev = prev;
            t_job = Clock::now();
        }
        // 2) blocks found
        std::deque<Share> q;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            q.swap(g_shares);
        }
        for (auto& sh : q) {
            if (!sh.job) continue;
            std::string blk = to_hex(sh.job->header, 108) + sh.nonce2_hex + sh.sol_hex + varint_hex(sh.job->txs.size());
            for (auto& t : sh.job->txs) blk += t;
            std::string b2;
            json::Value rv;
            bool ok = rpc.call("submitblock", "[" + json::quote(blk) + "]", b2, 60000) && json::parse(b2, rv) && rv.is_obj();
            const json::Value* res = ok ? rv.get("result") : nullptr;
            const json::Value* e2 = ok ? rv.get("error") : nullptr;
            bool accepted = ok && (!e2 || e2->is_null()) && (!res || res->is_null());
            if (accepted) {
                g_accepted++;
                g_blocks++;
                LOG("solo: BLOCK ACCEPTED height %lld (GPU %d) hash %s  [%llu blocks]", sh.job->height, sh.gpu, sh.hash_hex.c_str(),
                    (unsigned long long)g_blocks.load());
            } else {
                g_rejected++;
                LOG("solo: block REFUSED height %lld (GPU %d) hash %s: %s %.300s", sh.job->height, sh.gpu, sh.hash_hex.c_str(),
                    ok ? "" : rpc.err.c_str(), b2.c_str());
            }
        }
        for (int i = 0; i < 20 && g_running; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::lock_guard<std::mutex> lk(g_mtx);
            if (!g_shares.empty()) break;
        }
    }
}

// ---------------------------------------------------------------------------
// tests and benchmark
// ---------------------------------------------------------------------------
static std::vector<int> selected_devices(const Config& cfg)
{
    int n = tg_device_count();
    std::vector<int> d;
    if (cfg.gpus.empty()) { for (int i = 0; i < n; i++) d.push_back(i); }
    else { for (int g : cfg.gpus) if (g >= 0 && g < n) d.push_back(g); }
    return d;
}

static bool vec_header(const EqVec& v, bool solved, uint8_t h[EQ_HEADER_BYTES])
{
    return hex_to_bytes(v.header, h, 108) && hex_to_bytes(solved ? v.nonce : v.first_nonce, h + 108, 32);
}

static int run_tests(const Config& cfg)
{
    int fails = 0;
    // 1) CPU: the BLAKE3 helper's self-test (context key, pinned list calls)
    int st = eq_blake3_selftest();
    LOG("TEST BLAKE3 self-test: %s", st == 0 ? "OK" : "FAILED");
    if (st) fails++;
    {
        uint8_t h[32], e[32];
        eq_sha256((const uint8_t*)"abc", 3, h);
        hex_to_bytes("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", e, 32);
        std::string big(1000, 'a');
        uint8_t h2[32], e2[32];
        eq_sha256((const uint8_t*)big.data(), big.size(), h2);
        hex_to_bytes("41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3", e2, 32);
        bool ok = !memcmp(h, e, 32) && !memcmp(h2, e2, 32);
        LOG("TEST SHA-256: %s", ok ? "OK" : "FAILED");
        if (!ok) fails++;
    }
    // 2) CPU: official vectors: every solution valid, re-encoding identical, corruptions rejected
    for (auto& v : EQ_VECTORS) {
        uint8_t h[EQ_HEADER_BYTES];
        if (!vec_header(v, true, h)) { LOG("TEST vector %s: bad hex", v.name); fails++; continue; }
        for (int s = 0; s < v.nsols; s++) {
            uint8_t sol[EQ_SOL_BYTES], s2[EQ_SOL_BYTES];
            hex_to_bytes(v.sols[s], sol, EQ_SOL_BYTES);
            uint32_t idx[EQ_SOL_INDICES], c[EQ_SOL_INDICES];
            eq_expand(sol, idx);
            std::string why, w2, w3;
            bool ok = eq_validate(h, idx, &why);
            eq_compress(idx, s2);
            memcpy(c, idx, sizeof c);
            c[7] ^= 1;
            bool corrupt_rejected = !eq_validate(h, c, &w2);
            memcpy(c, idx, sizeof c);
            std::swap(c[0], c[1]);
            bool order_rejected = !eq_validate(h, c, &w3);
            uint8_t h2[EQ_HEADER_BYTES];
            memcpy(h2, h, EQ_HEADER_BYTES);
            h2[139] ^= 0x80;
            bool other_nonce_rejected = !eq_validate(h2, idx, nullptr);
            bool all = ok && !memcmp(s2, sol, EQ_SOL_BYTES) && corrupt_rejected && order_rejected && other_nonce_rejected;
            LOG("TEST vector %s solution %d: %s (valid %d%s%s, re-encoding %d, corrupt rejected %d (%s), order rejected %d (%s), other nonce rejected %d)",
                v.name, s, all ? "OK" : "FAILED", ok, ok ? "" : " ", why.c_str(), !memcmp(s2, sol, EQ_SOL_BYTES), corrupt_rejected, w2.c_str(),
                order_rejected, w3.c_str(), other_nonce_rejected);
            if (!all) fails++;
        }
    }
    // 3) GPU: solve every vector's (header, solved nonce): every official solution must be found
    //    (djezo drops a few candidates on purpose, so up to one missing solution per vector is tolerated
    //    and reported), and every solution the GPU returns must pass the CPU check.
    std::vector<int> devs = selected_devices(cfg);
    if (devs.empty()) { LOG("TEST GPU: no CUDA device"); fails++; }
    for (int dev : devs) {
        void* g = tg_create(dev);
        if (!g) { LOG("TEST GPU %d: init failed: %s", dev, tg_last_error(nullptr)); fails++; continue; }
        LOG("TEST GPU %d: %s, sm_%d, BLAKE3 device self-check passed", dev, tg_name(g), tg_compute_capability(g));
        std::vector<uint32_t> sols((size_t)TG_MAX_SOLS * EQ_SOL_INDICES);
        for (auto& v : EQ_VECTORS) {
            uint8_t h[EQ_HEADER_BYTES];
            vec_header(v, true, h);
            int nc = 0;
            double ms = 0;
            if (tg_solve(g, h, h + 108, sols.data(), &nc, &ms) != 0) { LOG("TEST GPU %d: %s", dev, tg_last_error(g)); fails++; break; }
            std::vector<std::vector<uint32_t>> good;
            int dupes = 0, bad = 0;
            std::string why;
            filter_candidates(h, sols.data(), nc, good, dupes, bad, &why);
            std::set<std::string> got, want;
            for (auto& s : good) { uint8_t b[EQ_SOL_BYTES]; eq_compress(s.data(), b); got.insert(to_hex(b, EQ_SOL_BYTES)); }
            for (int s = 0; s < v.nsols; s++) want.insert(strip0x(v.sols[s]));
            int found = 0, extra = 0;
            for (auto& w : want) if (got.count(w)) found++;
            for (auto& x : got) if (!want.count(x)) extra++;
            bool ok = bad == 0 && extra == 0 && found >= v.nsols - 1 && found >= 1;
            LOG("TEST GPU %d vector %s: %d/%d official solutions found, %d candidates, %d duplicates, %d wrong, %d unknown, %.0f ms: %s",
                dev, v.name, found, v.nsols, nc, dupes, bad, extra, ms, ok ? "OK" : "FAILED");
            if (!ok) fails++;
        }
        tg_destroy(g);
    }
    LOG("TEST RESULT: %s (%d failure(s))", fails ? "FAILED" : "ALL OK", fails);
    return fails ? 1 : 0;
}

static int run_bench(const Config& cfg)
{
    std::vector<int> devs = selected_devices(cfg);
    if (devs.empty()) { LOG("BENCH: no CUDA device"); return 1; }
    auto j = std::make_shared<PoolJob>();
    uint8_t h[EQ_HEADER_BYTES];
    vec_header(EQ_VECTORS[0], false, h);
    memcpy(j->header, h, 108);
    memset(j->target, 0, 32);                  // impossible share target: pure solving
    memset(j->net_target, 0, 32);
    j->job_id = "bench";
    j->ntime_hex = "00000000";
    j->seq = 1;
    j->xn_len = 0;
    { std::lock_guard<std::mutex> lk(g_mtx); g_job = j; g_paused = false; g_job_seq = 1; }
    for (size_t i = 0; i < devs.size(); i++) { g_stats.emplace_back(new GpuStat()); g_stats.back()->dev = devs[i]; }
    std::vector<std::thread> th;
    for (size_t i = 0; i < devs.size(); i++) th.emplace_back(gpu_worker, std::cref(cfg), (int)i, devs[i]);
    for (int i = 0; i < 600 && g_running; i++) {
        bool all = true;
        for (auto& s : g_stats) if (s->runs < 2) all = false;
        if (all) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::vector<uint64_t> r0, s0;
    for (auto& s : g_stats) { r0.push_back(s->runs); s0.push_back(s->sols); }
    auto t0 = Clock::now();
    for (int i = 0; i < cfg.bench_seconds && g_running; i++) std::this_thread::sleep_for(std::chrono::seconds(1));
    double secs = std::chrono::duration<double>(Clock::now() - t0).count();
    double total = 0, total_runs = 0;
    for (size_t i = 0; i < g_stats.size(); i++) {
        double runs = (double)(g_stats[i]->runs - r0[i]) / secs, sols = (double)(g_stats[i]->sols - s0[i]) / secs;
        total += sols;
        total_runs += runs;
        LOG("BENCH GPU %d: %.2f Sol/s, %.2f runs/s (%d ms/run, %.2f Sol/run), %llu wrong %s", g_stats[i]->dev, sols, runs, g_stats[i]->run_ms.load(),
            runs > 0 ? sols / runs : 0.0, (unsigned long long)g_stats[i]->bad.load(), g_stats[i]->name.c_str());
    }
    LOG("BENCH TOTAL: %.2f Sol/s (%.2f runs/s) over %zu GPU(s), %.0f s", total, total_runs, g_stats.size(), secs);
    g_running = false;
    for (auto& t : th) t.join();
    return 0;
}


// ---------------------------------------------------------------------------
// solver instances and CUDA host scheduling per GPU model.
// Instances: several runs at once on one GPU hide the host's work between kernels and fill large GPUs
// (P104-100 with 5 cards on a 4-core CPU: 1 = 304, 2 = 331, 3 = 353, 4 = 369, 6 = 359 Sol/s per card).
// Scheduling (thanks to a community tester): "blocking" frees the CPU while a run is on the GPU, "spin" wakes up at
// once. On fast GPUs (runs of ~2 ms, RTX 50xx) spin gains ~+24 %, but only when every solver thread has a CPU core;
// with fewer cores than threads (5 GPUs on a 4-core CPU, GTX 1660 on 2 cores) blocking is better.
// --sched auto (default): for each GPU model, all its GPUs run together with 1, 2, ... instances (10 s each, kept while
// the total gains more than 2 %) in blocking mode, then in spin mode when the CPU has a core for each thread; the
// best pair is cached per model in tcashminer_tune.txt ("spin:2", "blocking:4"). --sched spin|yield|blocking and
// --instances N force the choice.
// ---------------------------------------------------------------------------
static int sched_code(const std::string& name)
{
    if (name == "spin") return TG_SCHED_SPIN;
    if (name == "yield") return TG_SCHED_YIELD;
    if (name == "blocking" || name == "block" || name == "blocking_sync") return TG_SCHED_BLOCKING;
    if (name == "cuda-auto" || name == "cuda_auto") return TG_SCHED_AUTO;
    return -1;      // "auto": measured
}

static const char* sched_name(int code)
{
    switch (code) {
    case TG_SCHED_SPIN: return "spin";
    case TG_SCHED_YIELD: return "yield";
    case TG_SCHED_AUTO: return "cuda-auto";
    default: return "blocking";
    }
}

static double measure_instances(const std::vector<int>& devs, int k, int seconds)
{
    std::atomic<uint64_t> sols(0);
    std::atomic<bool> stop(false), fail(false);
    std::vector<std::thread> th;
    for (int dev : devs)
        for (int i = 0; i < k; i++)
            th.emplace_back([&, i, dev]() {
                void* g = tg_create(dev);
                if (!g) { fail = true; return; }
                uint8_t h[EQ_HEADER_BYTES];
                hex_to_bytes(EQ_VECTORS[0].header, h, 108);
                std::mt19937_64 rng((uint64_t)Clock::now().time_since_epoch().count() ^ ((uint64_t)i << 32) ^ (uint64_t)dev);
                std::vector<uint32_t> buf((size_t)TG_MAX_SOLS * EQ_SOL_INDICES);
                while (!stop) {
                    for (int b = 0; b < 32; b += 8) { uint64_t r = rng(); memcpy(h + 108 + b, &r, 8); }
                    int nc = 0;
                    double ms = 0;
                    if (tg_solve(g, h, h + 108, buf.data(), &nc, &ms) != 0) { fail = true; break; }
                    std::vector<std::vector<uint32_t>> good;
                    int dupes = 0, bad = 0;
                    filter_candidates(h, buf.data(), nc, good, dupes, bad, nullptr);
                    sols += good.size();
                }
                tg_destroy(g);
            });
    std::this_thread::sleep_for(std::chrono::seconds(3));            // warm-up
    uint64_t s0 = sols;
    auto t0 = Clock::now();
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    double r = (double)(sols - s0) / std::chrono::duration<double>(Clock::now() - t0).count();
    stop = true;
    for (auto& t : th) t.join();
    return fail ? -1.0 : r;
}

struct TuneChoice {
    int sched = TG_SCHED_BLOCKING;
    int instances = 1;
};

static std::vector<int> instances_for(const Config& cfg, const std::vector<int>& devs)
{
    std::vector<int> out(devs.size(), cfg.instances > 0 ? cfg.instances : 1);
#ifdef TG_STATIC
    const int forced_sched = sched_code(cfg.sched);
    if (cfg.sched != "auto" && forced_sched < 0) LOG("unknown sched '%s' (auto|spin|yield|blocking): auto", cfg.sched.c_str());
    if (forced_sched >= 0) tg_set_sched(-1, forced_sched);
    if (cfg.instances > 0 && forced_sched >= 0) return out;
    const int cores = std::max(1, (int)std::thread::hardware_concurrency());
    std::string path = cfg.exe_dir + "/tcashminer_tune.txt";
    std::map<std::string, TuneChoice> cache;
    if (FILE* f = fopen(path.c_str(), "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            std::string l = trim(line);
            if (l.empty() || l[0] == '#') continue;
            size_t eq = l.rfind('=');
            if (eq == std::string::npos) continue;
            std::string v = l.substr(eq + 1);
            TuneChoice c;
            size_t colon = v.find(':');
            if (colon == std::string::npos && forced_sched < 0) continue;          // 1.0.0 cache (no scheduling): measure again
            if (colon == std::string::npos) c.instances = atoi(v.c_str());
            else { c.sched = std::max(0, sched_code(v.substr(0, colon))); c.instances = atoi(v.c_str() + colon + 1); }
            if (c.instances >= 1 && c.instances <= 6) cache[l.substr(0, eq)] = c;
        }
        fclose(f);
    }
    // group the GPUs by model
    std::map<std::string, std::vector<size_t>> groups;
    std::map<std::string, int> maxn_of;
    for (size_t i = 0; i < devs.size(); i++) {
        char name[256] = { 0 };
        int cc = 0, sms = 0;
        uint64_t mem = 0;
        if (tg_device_info(devs[i], name, sizeof name, &cc, &sms, &mem) != 0) continue;
        char key[400];
        snprintf(key, sizeof key, "%s;sm_%d;%d SMs;%llu MB", name, cc, sms, (unsigned long long)(mem >> 20));
        groups[key].push_back(i);
        uint64_t per = tg_memory_needed(cc);
        int maxn = (per && mem > (256ull << 20)) ? (int)std::min<uint64_t>(6, (mem - (256ull << 20)) / per) : 1;
        maxn_of[key] = std::max(1, maxn);
    }
    auto sweep = [&](const std::string& key, const std::vector<int>& gd, int sched, int maxn, double& bestr) {
        tg_set_sched(-1, sched);
        int best = 1;
        if (cfg.instances > 0) {
            bestr = measure_instances(gd, cfg.instances, 10);
            LOG("tune %s: %s, %d instance(s) per GPU %.1f Sol/s", key.c_str(), sched_name(sched), cfg.instances, bestr);
            return cfg.instances;
        }
        bestr = measure_instances(gd, 1, 10);
        LOG("tune %s: %s, 1 instance per GPU %.1f Sol/s", key.c_str(), sched_name(sched), bestr);
        for (int n = 2; n <= maxn && bestr > 0; n++) {
            double r = measure_instances(gd, n, 10);
            LOG("tune %s: %s, %d instances per GPU %.1f Sol/s", key.c_str(), sched_name(sched), n, r);
            if (r > bestr * 1.02) { bestr = r; best = n; } else break;
        }
        return best;
    };
    bool changed = false;
    std::map<std::string, TuneChoice> chosen;
    for (auto& g : groups) {
        const std::string& key = g.first;
        auto it = cache.find(key);
        if (it != cache.end() && (forced_sched < 0 || it->second.sched == forced_sched) && cfg.instances <= 0) {
            chosen[key] = it->second;
            continue;
        }
        std::vector<int> gd;
        for (size_t i : g.second) gd.push_back(devs[i]);
        const int threads_left = cores - 1;      // one core for the network / main threads
        TuneChoice c;
        if (forced_sched >= 0) {
            double r = 0;
            c.sched = forced_sched;
            c.instances = sweep(key, gd, forced_sched, maxn_of[key], r);
        } else {
            LOG("tune %s: measuring CUDA scheduling and solver instances on %d GPU(s) together (%d CPU threads)",
                key.c_str(), (int)gd.size(), cores);
            double rb = 0, rs = 0;
            int nb = sweep(key, gd, TG_SCHED_BLOCKING, maxn_of[key], rb);
            c.sched = TG_SCHED_BLOCKING;
            c.instances = nb;
            int max_spin = (int)gd.size() > 0 ? threads_left / (int)gd.size() : 0;
            if (max_spin >= 1) {
                int ns = sweep(key, gd, TG_SCHED_SPIN, std::min(maxn_of[key], max_spin), rs);
                if (rs > rb * 1.02) { c.sched = TG_SCHED_SPIN; c.instances = ns; }
            } else {
                LOG("tune %s: spin not tried (%d GPU(s) for %d CPU threads)", key.c_str(), (int)gd.size(), cores);
            }
            LOG("tune %s: %s, %d instance(s) per GPU kept (blocking %.1f, spin %.1f Sol/s); saved in tcashminer_tune.txt",
                key.c_str(), sched_name(c.sched), c.instances, rb, rs);
        }
        chosen[key] = c;
        if (cfg.instances <= 0) { cache[key] = c; changed = true; }
    }
    // spin needs a CPU core per solver thread over the whole rig (groups are measured one after the other)
    int spin_threads = 0;
    for (auto& g : groups)
        if (chosen[g.first].sched == TG_SCHED_SPIN) spin_threads += chosen[g.first].instances * (int)g.second.size();
    bool too_many = spin_threads > std::max(1, cores - 1);
    if (too_many && forced_sched < 0) LOG("spin needs %d CPU threads, %d available: blocking for every GPU", spin_threads, cores);
    tg_set_sched(-1, forced_sched >= 0 ? forced_sched : TG_SCHED_BLOCKING);
    for (auto& g : groups) {
        TuneChoice c = chosen[g.first];
        if (too_many && forced_sched < 0) c.sched = TG_SCHED_BLOCKING;
        for (size_t i : g.second) {
            out[i] = c.instances;
            tg_set_sched(devs[i], c.sched);
        }
    }
    if (changed)
        if (FILE* f = fopen(path.c_str(), "w")) {
            fprintf(f, "# TCashMiner: CUDA scheduling and solver instances per GPU model (measured; delete this file to measure again)\n");
            for (auto& kv : cache) fprintf(f, "%s=%s:%d\n", kv.first.c_str(), sched_name(kv.second.sched), kv.second.instances);
            fclose(f);
        }
#endif
    return out;
}

static std::vector<std::string> expand_args(int argc, char** argv)
{
    std::vector<std::string> out;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--args-file" && i + 1 < argc) {
            FILE* f = fopen(argv[++i], "r");
            if (!f) { fprintf(stderr, "cannot open args file %s\n", argv[i]); continue; }
            char tok[1024];
            while (fscanf(f, "%1023s", tok) == 1) out.push_back(tok);
            fclose(f);
            continue;
        }
        out.push_back(a);
    }
    return out;
}

int main(int argc, char** argv)
{
    // GPU numbers = nvidia-smi / HiveOS numbers (PCI bus order) unless the user chose otherwise
#ifdef _WIN32
    if (!getenv("CUDA_DEVICE_ORDER")) _putenv("CUDA_DEVICE_ORDER=PCI_BUS_ID");
#else
    setenv("CUDA_DEVICE_ORDER", "PCI_BUS_ID", 0);
#endif
    Config cfg;
    cfg.exe_dir = exe_directory(argv[0]);
    std::vector<std::string> args = expand_args(argc, argv);
    std::string conf = cfg.exe_dir + "/tcashminer.conf";
    if (!file_exists(conf)) conf = cfg.exe_dir + "/../tcashminer.conf";
    for (size_t i = 0; i < args.size(); i++)
        if ((args[i] == "--config" || args[i] == "-c") && i + 1 < args.size()) conf = args[++i];
    bool have_conf = load_config_file(cfg, conf);
    std::vector<std::string> cli_pools;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == "--config" || a == "-c") { i++; continue; }
        if (a == "--test") { cfg.test = true; continue; }
        if (a == "--bench") {
            cfg.bench = true;
            if (i + 1 < args.size() && args[i + 1][0] != '-') cfg.bench_seconds = atoi(args[++i].c_str());
            continue;
        }
        if (a == "--help" || a == "-h") {
            printf("TCashMiner %s - TCASH (TCSH) Equihash 200,9 BLAKE3 GPU miner, no dev fee\n"
                   "  tcashminer [--config file] [--args-file file] [-o url] [-u address.rig] [-p x] [--gpus 0,1|all]\n"
                   "             [--solo http://host:port] [--rpcauth user:pass] [--instances N] [--sched auto|spin|yield|blocking]\n"
                   "             [--cafile f] [--stats s] [--log file] [--status-file f] [--test] [--bench [s]]\n",
                   TCASHMINER_VERSION);
            return 0;
        }
        if (i + 1 < args.size()) {
            if (a == "-o" || a == "--pool" || a == "--url") { cli_pools.push_back(args[++i]); continue; }
            if (apply_option(cfg, a, args[i + 1])) { i++; continue; }
        }
        fprintf(stderr, "unknown argument %s (see --help)\n", a.c_str());
        return 2;
    }
    if (!cli_pools.empty()) cfg.pools = cli_pools;
    // a pool URL http://host:port is a node: solo mining (handy for HiveOS flight sheets)
    if (cfg.solo.empty() && !cfg.pools.empty() && cfg.pools[0].compare(0, 7, "http://") == 0) { cfg.solo = cfg.pools[0]; cfg.pools.clear(); }
    if (cfg.cafile.empty()) {
        const char* cands[] = { "C:\\msys64\\mingw64\\etc\\ssl\\certs\\ca-bundle.crt", "/etc/ssl/certs/ca-certificates.crt" };
        std::string local = cfg.exe_dir + "/ca-bundle.crt";
        if (file_exists(local)) cfg.cafile = local;
        else for (auto c : cands) if (file_exists(c)) { cfg.cafile = c; break; }
    }
    if (!cfg.logfile.empty()) g_logf = fopen(cfg.logfile.c_str(), "a");
    if (cfg.stats < 5) cfg.stats = 5;
    net_global_init();
#ifdef TG_STATIC
    tg_set_kernel_path((cfg.exe_dir + "/tg_kernels.bin").c_str());
#endif

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    LOG("TCashMiner %s (TCASH / TCSH, Equihash 200,9, BLAKE3 list hash) - no dev fee%s", TCASHMINER_VERSION, have_conf ? "" : " - no config file");

    if (cfg.test) { deadline_watchdog(600, "TEST"); return run_tests(cfg); }
    if (cfg.bench) { deadline_watchdog(cfg.bench_seconds + 240, "BENCH"); return run_bench(cfg); }

    const bool solo = !cfg.solo.empty();
    if (!solo && (cfg.pools.empty() || cfg.user.empty())) { LOG("missing pool url or user (TCASH address.rig), see tcashminer.conf"); return 2; }
    std::vector<int> devs = selected_devices(cfg);
    if (devs.empty()) { LOG("no CUDA device selected"); return 1; }

    std::vector<int> inst = instances_for(cfg, devs);
    std::vector<int> wdev;
    std::string ilog;
    for (size_t i = 0; i < devs.size(); i++) {
        for (int k = 0; k < inst[i]; k++) wdev.push_back(devs[i]);
        ilog += (i ? ", GPU " : "GPU ") + std::to_string(devs[i]) + " x" + std::to_string(inst[i]);
    }
    LOG("solver instances: %s%s", ilog.c_str(), cfg.instances > 0 ? " (forced)" : "");
    for (size_t i = 0; i < wdev.size(); i++) { g_stats.emplace_back(new GpuStat()); g_stats.back()->dev = wdev[i]; }
    std::vector<std::thread> th;
    for (size_t i = 0; i < wdev.size(); i++) th.emplace_back(gpu_worker, std::cref(cfg), (int)i, wdev[i]);
    if (solo) LOG("SOLO mode: node %s, %zu GPU(s)", cfg.solo.c_str(), devs.size());
    std::thread net(solo ? solo_worker : pool_worker, std::cref(cfg));

    std::vector<uint64_t> last(g_stats.size(), 0);
    auto t_last = Clock::now();
    const auto t_start = Clock::now();
    while (g_running) {
        for (int i = 0; i < cfg.stats * 10 && g_running; i++) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (i % 10 != 9) continue;
            long long t = now_ms();
            for (size_t k = 0; k < g_stats.size(); k++) {
                if (!g_stats[k]->alive) continue;
                long long idle = t - g_stats[k]->beat_ms.load();
                if (idle > KM_STUCK_MS) {
                    LOG("GPU %d stuck for %lld s (run never returned, unstable clocks?): exiting with code 4 for an automatic restart",
                        g_stats[k]->dev, idle / 1000);
                    fflush(nullptr);
                    std::_Exit(4);
                }
            }
        }
        if (!g_running) break;
        double secs = std::chrono::duration<double>(Clock::now() - t_last).count();
        t_last = Clock::now();
        double total = 0;
        std::string per;
        std::map<int, double> perdev;
        for (size_t i = 0; i < g_stats.size(); i++) {
            uint64_t s = g_stats[i]->sols;
            double r = (double)(s - last[i]) / secs;
            last[i] = s;
            total += r;
            perdev[g_stats[i]->dev] += r;
        }
        for (auto& kv : perdev) {
            char b[64];
            snprintf(b, sizeof b, "%sGPU%d %.1f", per.empty() ? "" : " | ", kv.first, kv.second);
            per += b;
        }
        bool paused;
        { std::lock_guard<std::mutex> lk(g_mtx); paused = g_paused; }
        std::string bad;
        for (size_t i = 0; i < g_stats.size(); i++) {
            uint64_t b = g_stats[i]->bad;
            if (b) { char x[48]; snprintf(x, sizeof x, "%sGPU%d %llu", bad.empty() ? "" : ", ", g_stats[i]->dev, (unsigned long long)b); bad += x; }
        }
        if (!cfg.status_file.empty()) {
            std::string js = "{\"version\":\"" TCASHMINER_VERSION "\",\"mode\":\"" + std::string(solo ? "solo" : "pool") + "\",\"uptime\":" +
                             std::to_string((long long)std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - t_start).count()) +
                             ",\"total\":" + std::to_string(total) + ",\"accepted\":" + std::to_string(g_accepted.load()) +
                             ",\"rejected\":" + std::to_string(g_rejected.load()) + ",\"blocks\":" + std::to_string(g_blocks.load()) + ",\"devices\":[";
            bool first = true;
            for (auto& kv : perdev) {
                char bus[32] = "";
#ifdef TG_STATIC
                tg_device_bus(kv.first, bus, sizeof bus);
#endif
                js += std::string(first ? "" : ",") + "{\"gpu\":" + std::to_string(kv.first) + ",\"bus\":\"" + bus + "\",\"sols\":" + std::to_string(kv.second) + "}";
                first = false;
            }
            js += "]}";
            std::string tmp = cfg.status_file + ".tmp";
            if (FILE* f = fopen(tmp.c_str(), "w")) {
                fputs(js.c_str(), f);
                fclose(f);
                remove(cfg.status_file.c_str());
                rename(tmp.c_str(), cfg.status_file.c_str());
            }
        }
        LOG("%.1f Sol/s total (%s) | shares %llu/%llu | blocks %llu%s%s%s", total, per.c_str(), (unsigned long long)g_accepted.load(),
            (unsigned long long)(g_accepted.load() + g_rejected.load()), (unsigned long long)g_blocks.load(), paused ? " | waiting for work" : "",
            bad.empty() ? "" : " | GPU ERRORS: ", bad.c_str());
    }
    if (g_gpu_failed) {
        LOG("GPU %d failed (CUDA error): exiting with code 3 for an automatic restart", g_gpu_failed.load() - 1);
        fflush(nullptr);
        std::_Exit(3);
    }
    LOG("stopping...");
    for (auto& t : th) t.join();
    net.join();
    return 0;
}
