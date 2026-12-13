// eq_host.cpp - see eq_host.h.  Apache-2.0.
#include "eq_host.h"
#include <string.h>
#include <stdlib.h>
#include <algorithm>
#include <vector>
#include "../gpu/blake3/tcash_eh_blake3.h"

void eq_call(const uint8_t header[EQ_HEADER_BYTES], uint32_t g, uint8_t out[50])
{
    tcash_eh_blake3_ctx c;
    tcash_eh_blake3_init(&c, header, header + 108);
    tcash_eh_blake3_call(&c, g, out);
}

void eq_entry(const uint8_t header[EQ_HEADER_BYTES], uint32_t i, uint8_t out[EQ_ENTRY_BYTES])
{
    uint8_t h[50];
    eq_call(header, i / 2, h);
    memcpy(out, h + (i % 2) * EQ_ENTRY_BYTES, EQ_ENTRY_BYTES);
}

int eq_blake3_selftest() { return tcash_eh_blake3_selftest(); }

void eq_compress(const uint32_t idx[EQ_SOL_INDICES], uint8_t sol[EQ_SOL_BYTES])
{
    memset(sol, 0, EQ_SOL_BYTES);
    size_t bit = 0;
    for (int i = 0; i < EQ_SOL_INDICES; i++)
        for (int b = EQ_INDEX_BITS - 1; b >= 0; b--, bit++)
            if ((idx[i] >> b) & 1) sol[bit >> 3] |= (uint8_t)(0x80u >> (bit & 7));
}

void eq_expand(const uint8_t sol[EQ_SOL_BYTES], uint32_t idx[EQ_SOL_INDICES])
{
    size_t bit = 0;
    for (int i = 0; i < EQ_SOL_INDICES; i++) {
        uint32_t v = 0;
        for (int b = 0; b < EQ_INDEX_BITS; b++, bit++) v = (v << 1) | ((sol[bit >> 3] >> (7 - (bit & 7))) & 1);
        idx[i] = v;
    }
}

bool eq_distinct(const uint32_t idx[EQ_SOL_INDICES])
{
    std::vector<uint32_t> s(idx, idx + EQ_SOL_INDICES);
    std::sort(s.begin(), s.end());
    for (int i = 1; i < EQ_SOL_INDICES; i++)
        if (s[i] == s[i - 1]) return false;
    return true;
}

void eq_canonical(uint32_t idx[EQ_SOL_INDICES])
{
    uint32_t tmp[EQ_SOL_INDICES];
    for (int half = 1; half < EQ_SOL_INDICES; half <<= 1) {
        for (int base = 0; base < EQ_SOL_INDICES; base += 2 * half) {
            if (idx[base + half] < idx[base]) {
                memcpy(tmp, idx + base, half * sizeof(uint32_t));
                memmove(idx + base, idx + base + half, half * sizeof(uint32_t));
                memcpy(idx + base + half, tmp, half * sizeof(uint32_t));
            }
        }
    }
}

// 200-bit entry -> 10 big-endian digits of 20 bits
static void digits_of(const uint8_t e[EQ_ENTRY_BYTES], uint32_t d[EQ_K + 1])
{
    for (int j = 0; j < EQ_K + 1; j++) {
        uint32_t v = 0;
        int bit = j * EQ_DIGIT_BITS;
        for (int b = 0; b < EQ_DIGIT_BITS; b++, bit++) v = (v << 1) | ((e[bit >> 3] >> (7 - (bit & 7))) & 1);
        d[j] = v;
    }
}

bool eq_validate(const uint8_t header[EQ_HEADER_BYTES], const uint32_t idx[EQ_SOL_INDICES], std::string* why)
{
    auto fail = [&](const char* w) { if (why) *why = w; return false; };
    for (int i = 0; i < EQ_SOL_INDICES; i++)
        if (idx[i] >= EQ_NSTRINGS) return fail("index out of range");
    if (!eq_distinct(idx)) return fail("repeated index");
    tcash_eh_blake3_ctx c;
    tcash_eh_blake3_init(&c, header, header + 108);
    std::vector<uint32_t> X((size_t)EQ_SOL_INDICES * (EQ_K + 1));
    std::vector<uint32_t> first(EQ_SOL_INDICES);
    for (int i = 0; i < EQ_SOL_INDICES; i++) {
        uint8_t h[50];
        tcash_eh_blake3_call(&c, idx[i] / 2, h);
        digits_of(h + (idx[i] % 2) * EQ_ENTRY_BYTES, &X[(size_t)i * (EQ_K + 1)]);
        first[i] = idx[i];
    }
    int n = EQ_SOL_INDICES;
    for (int step = 0; step < EQ_K; step++) {
        for (int i = 0; i < n; i += 2) {
            uint32_t* a = &X[(size_t)i * (EQ_K + 1)];
            uint32_t* b = &X[(size_t)(i + 1) * (EQ_K + 1)];
            if (a[step] != b[step]) return fail("no collision");
            if (first[i + 1] < first[i]) return fail("indices not ordered");
            uint32_t* o = &X[(size_t)(i / 2) * (EQ_K + 1)];
            for (int j = 0; j < EQ_K + 1; j++) o[j] = a[j] ^ b[j];
            first[i / 2] = first[i];
        }
        n /= 2;
    }
    if (X[EQ_K] != 0) return fail("final hash not zero");
    return true;
}


// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4), small portable implementation (no OpenSSL needed)
// ---------------------------------------------------------------------------
static const uint32_t SHA_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
static inline uint32_t sha_rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha_block(uint32_t h[8], const uint8_t* p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sha_rotr(w[i - 15], 7) ^ sha_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha_rotr(w[i - 2], 17) ^ sha_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25)) + ((e & f) ^ (~e & g)) + SHA_K[i] + w[i];
        uint32_t t2 = (sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}
void eq_sha256(const uint8_t* data, size_t len, uint8_t out[32])
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    size_t full = len / 64;
    for (size_t i = 0; i < full; i++) sha_block(h, data + 64 * i);
    uint8_t tail[128];
    size_t rem = len - full * 64;
    memset(tail, 0, sizeof tail);
    memcpy(tail, data + full * 64, rem);
    tail[rem] = 0x80;
    size_t tl = rem + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) tail[tl - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha_block(h, tail);
    if (tl == 128) sha_block(h, tail + 64);
    for (int i = 0; i < 8; i++) { out[4 * i] = (uint8_t)(h[i] >> 24); out[4 * i + 1] = (uint8_t)(h[i] >> 16); out[4 * i + 2] = (uint8_t)(h[i] >> 8); out[4 * i + 3] = (uint8_t)h[i]; }
}

void eq_block_hash(const uint8_t header[EQ_HEADER_BYTES], const uint8_t sol[EQ_SOL_BYTES], uint8_t out[32])
{
    uint8_t buf[EQ_HEADER_BYTES + 3 + EQ_SOL_BYTES];
    memcpy(buf, header, EQ_HEADER_BYTES);
    buf[EQ_HEADER_BYTES] = 0xfd;
    buf[EQ_HEADER_BYTES + 1] = (uint8_t)(EQ_SOL_BYTES & 0xff);
    buf[EQ_HEADER_BYTES + 2] = (uint8_t)(EQ_SOL_BYTES >> 8);
    memcpy(buf + EQ_HEADER_BYTES + 3, sol, EQ_SOL_BYTES);
    uint8_t h1[32];
    eq_sha256(buf, sizeof buf, h1);
    eq_sha256(h1, 32, out);
}
