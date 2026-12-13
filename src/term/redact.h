/*
 * termica - find and mask likely secrets before an export (IP-205).
 *
 * A plain scanner, no regex engine: cloud and API keys with a known
 * prefix (AWS, GitHub, Slack, Google, OpenAI/Anthropic-style sk-), JWTs,
 * private key blocks, "Authorization: Bearer ..." and assignments such as
 * password=... or api_key: .... It errs on the side of reporting; the user
 * sees a preview and chooses. Pure and unit tested.
 *
 * Strict C23.
 */
#ifndef TERMICA_REDACT_H
#define TERMICA_REDACT_H

#include <stdbool.h>
#include <stddef.h>

typedef enum RedactKind {
    REDACT_AWS_KEY,
    REDACT_GITHUB_TOKEN,
    REDACT_SLACK_TOKEN,
    REDACT_GOOGLE_KEY,
    REDACT_API_KEY,        /* sk-... */
    REDACT_JWT,
    REDACT_PRIVATE_KEY,
    REDACT_BEARER,
    REDACT_ASSIGNMENT,     /* password=..., token: ... */
    REDACT_KIND_COUNT
} RedactKind;

typedef struct RedactFinding {
    RedactKind kind;
    size_t     start;      /* byte offset of the secret itself */
    size_t     length;
    int        line;       /* 1-based */
} RedactFinding;

/* JSON mode (asciinema casts): a match never crosses a double quote or a
 * backslash escape, so masking keeps the file valid JSON. */
typedef struct RedactOptions {
    bool json;
} RedactOptions;

/* Every finding in text, in order and not overlapping; writes at most
 * `max` to out and returns the total. */
int redact_scan(const char *text, size_t length, const RedactOptions *options,
                RedactFinding *out, int max);

/* A copy of text with each finding replaced by "[REDACTED]". The caller
 * frees it. NULL when out of memory. */
char *redact_apply(const char *text, size_t length, const RedactOptions *options,
                   size_t *out_length, int *count);

/* "AWS access key", "GitHub token", ... */
const char *redact_kind_label(RedactKind kind);

/* A preview of up to `max_lines` findings for a dialog, one per line:
 * "line 12  GitHub token  ghp_ab...". The secret is never shown whole. */
void redact_preview(const char *text, const RedactFinding *findings, int count,
                    int max_lines, char *out, size_t cap);

int redact_selftest(void);

#endif /* TERMICA_REDACT_H */
