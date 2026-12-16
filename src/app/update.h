/*
 * termica - signed updates and rollback (IP-305).
 *
 *   termica update check     [--from URL|DIR] [--version V] [--public-key HEX]
 *   termica update apply     [--from URL|DIR] [--version V] [--public-key HEX]
 *   termica update rollback
 *   termica update status
 *
 * Nothing is fetched unless one of these runs. A release publishes
 * SHA256SUMS (sha256sum format) and SHA256SUMS.sig, a DER ECDSA P-256
 * signature of it; the zip for this architecture must match its signed
 * hash. apply extracts into <install>.staged, moves the entries it
 * replaces into <install>.previous and the new ones into place, so a
 * running termica keeps its (renamed) files; rollback swaps back.
 *
 * Strict C23.
 */
#ifndef TERMICA_UPDATE_H
#define TERMICA_UPDATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int update_cli_main(int argc, char **argv);

/* HTTPS GET into a malloc'd buffer of at most `max` bytes, and zip
 * extraction with the system tar.exe; Windows only (IP-303 reuses them). */
bool update_download(const char *url, size_t max, char **out, size_t *len, char *err, size_t cap);
bool update_extract_zip(const char *zip, const char *dir);

/* -- pure parts, exposed for tests ---------------------------------------- */

/* <0, 0, >0 like strcmp: dotted numbers, a pre-release suffix ("-dev",
 * "-rc1") sorting before the plain version. */
int update_version_compare(const char *a, const char *b);

/* The entry for termica-<version>-windows-<arch>.zip in a SHA256SUMS text:
 * its file name, lowercase hex hash and version. With `want_version`
 * NULL the newest one for the architecture is picked. */
bool update_find_package(const char *sums, const char *arch, const char *want_version,
                         char *name, size_t name_cap, char hash[65],
                         char *version, size_t version_cap);

/* A DER ECDSA-Sig-Value as the 64-byte r || s CNG verifies. */
bool update_der_to_p1363(const uint8_t *der, size_t length, uint8_t out[64]);

bool update_hex_decode(const char *hex, uint8_t *out, size_t out_len);

/* Verifies `sig` (DER or 64-byte r || s) over SHA-256(msg) with a 65-byte
 * uncompressed P-256 public key. */
bool update_verify(const uint8_t key[65], const void *msg, size_t msg_len,
                   const uint8_t *sig, size_t sig_len);

int update_selftest(void);

#endif /* TERMICA_UPDATE_H */
