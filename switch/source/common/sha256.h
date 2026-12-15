/* SHA-256 (FIPS 180-4)。Switch とテスト用の Mac で同じものを使う。 */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} Sha256;

void sha256_init(Sha256 *c);
void sha256_update(Sha256 *c, const void *data, size_t len);
void sha256_final(Sha256 *c, uint8_t out[32]);
/* 64 文字の 16 進 (小文字) + NUL */
void sha256_hex(const void *data, size_t len, char out[65]);
void sha256_to_hex(const uint8_t d[32], char out[65]);
