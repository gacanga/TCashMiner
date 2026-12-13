// eq_host.h - host side of TCASH's Equihash(200,9) with the BLAKE3 list hash: list entries, solution
// encoding, canonical order, full validation (independent of the GPU code) and block / share hash.
// Apache-2.0 (the BLAKE3 list hash comes from tcash_eh_blake3.h, MIT, the TCASH developers).
#pragma once
#include <stdint.h>
#include <string>
#include <stddef.h>

#define EQ_N 200
#define EQ_K 9
#define EQ_DIGIT_BITS 20                       // N / (K + 1)
#define EQ_INDEX_BITS 21                       // DIGIT_BITS + 1
#define EQ_NSTRINGS (1u << EQ_INDEX_BITS)      // 2^21 list entries
#define EQ_SOL_INDICES (1 << EQ_K)             // 512 indices per solution
#define EQ_SOL_BYTES 1344                      // 512 x 21 bits
#define EQ_HEADER_BYTES 140                    // 108-byte header + 32-byte nonce
#define EQ_ENTRY_BYTES 25                      // 200 bits per list entry (2 entries per 50-byte call)

// 25-byte list entry i of a 140-byte header (header || nonce), BLAKE3 derive_key list hash
void eq_entry(const uint8_t header[EQ_HEADER_BYTES], uint32_t i, uint8_t out[EQ_ENTRY_BYTES]);
// 50-byte list call g (tests)
void eq_call(const uint8_t header[EQ_HEADER_BYTES], uint32_t g, uint8_t out[50]);
// the BLAKE3 helper's own self-test (context key and pinned outputs); 0 = OK
int eq_blake3_selftest();

// 512 x 21-bit big-endian indices <-> 1344 bytes (Zcash "minimal" encoding)
void eq_compress(const uint32_t idx[EQ_SOL_INDICES], uint8_t sol[EQ_SOL_BYTES]);
void eq_expand(const uint8_t sol[EQ_SOL_BYTES], uint32_t idx[EQ_SOL_INDICES]);

bool eq_distinct(const uint32_t idx[EQ_SOL_INDICES]);
// canonical order: in every subtree the half starting with the smaller index first
void eq_canonical(uint32_t idx[EQ_SOL_INDICES]);
// full check (range, distinct, collisions on each 20-bit digit, order, final zero); why = reason on failure
bool eq_validate(const uint8_t header[EQ_HEADER_BYTES], const uint32_t idx[EQ_SOL_INDICES], std::string* why = nullptr);

// SHA-256 of data (portable, no OpenSSL)
void eq_sha256(const uint8_t* data, size_t len, uint8_t out[32]);

// header (140) || compactsize(1344) = fd 40 05 || solution -> SHA256d (32 bytes, little-endian number)
void eq_block_hash(const uint8_t header[EQ_HEADER_BYTES], const uint8_t sol[EQ_SOL_BYTES], uint8_t out[32]);
