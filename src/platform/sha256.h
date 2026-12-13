/*
 * termica - SHA-256 (FIPS 180-4), used to bind project trust to a file's
 * content (IP-201). Portable; no OS crypto API needed for a fingerprint.
 *
 * Strict C23.
 */
#ifndef TERMICA_SHA256_H
#define TERMICA_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_HEX_LEN 64

typedef struct Sha256 {
    uint32_t state[8];
    uint64_t length;      /* bytes hashed so far */
    uint8_t  block[64];
    size_t   used;
} Sha256;

void sha256_init(Sha256 *h);
void sha256_update(Sha256 *h, const void *data, size_t length);
void sha256_final(Sha256 *h, uint8_t digest[32]);

/* The digest of `data` as 64 lowercase hex digits plus a NUL. */
void sha256_hex(const void *data, size_t length, char out[SHA256_HEX_LEN + 1]);

#endif /* TERMICA_SHA256_H */
