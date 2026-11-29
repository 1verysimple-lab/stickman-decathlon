#pragma once

/* Small self-contained SHA-256 + HMAC-SHA256 (FIPS 180-4 / RFC 2104), used to
 * sign leaderboard syncs and for the registration proof-of-work. */

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sd_sha256_t;

void sd_sha256_init(sd_sha256_t *s);
void sd_sha256_update(sd_sha256_t *s, const void *data, size_t len);
void sd_sha256_final(sd_sha256_t *s, uint8_t out[32]);
void sd_sha256(const void *data, size_t len, uint8_t out[32]);
void sd_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t len, uint8_t out[32]);
/** 32 bytes -> 64 lowercase hex chars + NUL. */
void sd_hex32(const uint8_t in[32], char out[65]);
