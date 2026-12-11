// sha256.h - SHA-256 (FIPS 180-4). Freestanding, no allocation. GPL-2.0-or-later.
#ifndef LIB_SHA256_H
#define LIB_SHA256_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;          // bytes hashed so far
    uint8_t  buf[64];
    uint32_t n;            // bytes in buf
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t n);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha256(const void *data, size_t n, uint8_t out[32]);
// 32-byte digest -> 64 lowercase hex chars + NUL
void sha256_hex(const uint8_t d[32], char out[65]);

#endif
