/* termica - find and mask likely secrets. See redact.h. */
#include "redact.h"
#include "i18n.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Scan {
    const char *text;
    size_t      length;
    bool        json;
} Scan;

static bool is_token_char(int c)
{
    return isalnum(c) || c == '_' || c == '-';
}

/* Characters that end any match: whitespace and quotes always, and in JSON
 * mode the backslash that starts an escape. */
static bool stops(const Scan *s, size_t i)
{
    unsigned char c = (unsigned char)s->text[i];
    return c <= ' ' || c == '"' || c == '\'' || c == '`' || (s->json && c == '\\');
}

/* Length of the run of characters accepted by `ok` at i. */
static size_t run(const Scan *s, size_t i, bool (*ok)(int))
{
    size_t n = 0;
    while (i + n < s->length && !stops(s, i + n) && ok((unsigned char)s->text[i + n]))
        n++;
    return n;
}

static bool is_upper_digit(int c) { return isupper(c) || isdigit(c); }
static bool is_alnum(int c) { return isalnum(c) != 0; }
static bool is_alnum_us(int c) { return isalnum(c) || c == '_'; }
static bool is_b64url(int c) { return isalnum(c) || c == '_' || c == '-'; }
static bool is_slack(int c) { return isalnum(c) || c == '-'; }

static bool has(const Scan *s, size_t i, const char *prefix)
{
    size_t n = strlen(prefix);
    return i + n <= s->length && memcmp(s->text + i, prefix, n) == 0;
}

static bool has_nocase(const Scan *s, size_t i, const char *word)
{
    size_t n = strlen(word);
    if (i + n > s->length)
        return false;
    for (size_t k = 0; k < n; k++)
        if (tolower((unsigned char)s->text[i + k]) != word[k])
            return false;
    return true;
}

/* A token must not continue a longer word on the left. */
static bool word_start(const Scan *s, size_t i)
{
    return i == 0 || !is_token_char((unsigned char)s->text[i - 1]);
}

/* Each matcher returns the secret's [start, start+len) and the full match
 * end in *end, or false. */
static bool match_prefixed(const Scan *s, size_t i, RedactKind *kind, size_t *start,
                           size_t *len, size_t *end)
{
    static const struct { const char *prefix; RedactKind kind; bool (*ok)(int); size_t min; } P[] = {
        { "AKIA", REDACT_AWS_KEY, is_upper_digit, 16 },
        { "ASIA", REDACT_AWS_KEY, is_upper_digit, 16 },
        { "github_pat_", REDACT_GITHUB_TOKEN, is_alnum_us, 22 },
        { "ghp_", REDACT_GITHUB_TOKEN, is_alnum, 30 },
        { "gho_", REDACT_GITHUB_TOKEN, is_alnum, 30 },
        { "ghu_", REDACT_GITHUB_TOKEN, is_alnum, 30 },
        { "ghs_", REDACT_GITHUB_TOKEN, is_alnum, 30 },
        { "ghr_", REDACT_GITHUB_TOKEN, is_alnum, 30 },
        { "xoxb-", REDACT_SLACK_TOKEN, is_slack, 10 },
        { "xoxp-", REDACT_SLACK_TOKEN, is_slack, 10 },
        { "xoxa-", REDACT_SLACK_TOKEN, is_slack, 10 },
        { "xoxs-", REDACT_SLACK_TOKEN, is_slack, 10 },
        { "xoxr-", REDACT_SLACK_TOKEN, is_slack, 10 },
        { "AIza", REDACT_GOOGLE_KEY, is_b64url, 30 },
        { "sk-", REDACT_API_KEY, is_b64url, 20 },
    };
    if (!word_start(s, i))
        return false;
    for (size_t k = 0; k < sizeof P / sizeof P[0]; k++) {
        if (!has(s, i, P[k].prefix))
            continue;
        size_t plen = strlen(P[k].prefix);
        size_t n = run(s, i + plen, P[k].ok);
        if (n < P[k].min)
            continue;
        *kind = P[k].kind;
        *start = i;
        *len = plen + n;
        *end = i + plen + n;
        return true;
    }
    return false;
}

static bool match_jwt(const Scan *s, size_t i, size_t *start, size_t *len, size_t *end)
{
    if (!word_start(s, i) || !has(s, i, "eyJ"))
        return false;
    size_t p = i, parts = 0;
    while (parts < 3) {
        size_t n = run(s, p, is_b64url);
        if (n < 10)
            return false;
        p += n;
        parts++;
        if (parts < 3) {
            if (p >= s->length || s->text[p] != '.')
                return false;
            p++;
        }
    }
    *start = i;
    *len = p - i;
    *end = p;
    return true;
}

static bool match_private_key(const Scan *s, size_t i, size_t *start, size_t *len, size_t *end)
{
    if (!has(s, i, "-----BEGIN "))
        return false;
    size_t p = i + 11;
    while (p < s->length && (isupper((unsigned char)s->text[p]) || s->text[p] == ' '))
        p++;
    if (p < 11 + i + 11 || !has(s, p - 11, "PRIVATE KEY") || !has(s, p, "-----"))
        return false;
    /* Through the END line; in JSON mode, or with no END, to the end of
     * the string or text. */
    size_t q = p + 5;
    while (q < s->length && !(s->json && s->text[q] == '"' && s->text[q - 1] != '\\')) {
        if (has(s, q, "-----END ")) {
            size_t e = q + 9;
            while (e < s->length && s->text[e] != '\n' && !(s->json && s->text[e] == '"')) {
                if (has(s, e, "-----")) {
                    e += 5;
                    break;
                }
                e++;
            }
            q = e;
            break;
        }
        q++;
    }
    *start = i;
    *len = q - i;
    *end = q;
    return true;
}

static bool match_bearer(const Scan *s, size_t i, size_t *start, size_t *len, size_t *end)
{
    if (!word_start(s, i) || !has_nocase(s, i, "bearer"))
        return false;
    size_t p = i + 6;
    if (p >= s->length || s->text[p] != ' ')
        return false;
    while (p < s->length && s->text[p] == ' ')
        p++;
    size_t n = 0;
    while (p + n < s->length && !stops(s, p + n))
        n++;
    if (n < 8)
        return false;
    *start = p;
    *len = n;
    *end = p + n;
    return true;
}

/* password=..., "api_key": "...", SECRET: ..., token=... */
static bool match_assignment(const Scan *s, size_t i, size_t *start, size_t *len, size_t *end)
{
    static const char *const KEYS[] = {
        "password", "passwd", "pwd", "secret", "token", "api_key", "apikey", "api-key",
        "access_key", "accesskey", "client_secret", "accountkey", "private_key",
    };
    /* DB_PASSWORD and GITHUB_TOKEN count: only a letter or digit before the
     * name makes it part of another word. */
    if (i > 0 && isalnum((unsigned char)s->text[i - 1]))
        return false;
    for (size_t k = 0; k < sizeof KEYS / sizeof KEYS[0]; k++) {
        size_t n = strlen(KEYS[k]);
        if (!has_nocase(s, i, KEYS[k]))
            continue;
        size_t p = i + n;
        /* Allow a suffix word such as SECRET_KEY or token_value. */
        while (p < s->length && (isalnum((unsigned char)s->text[p]) || s->text[p] == '_'))
            p++;
        if (s->json && p + 1 < s->length && s->text[p] == '\\' && s->text[p + 1] == '"')
            p += 2;
        else if (p < s->length && (s->text[p] == '"' || s->text[p] == '\''))
            p++;
        while (p < s->length && s->text[p] == ' ')
            p++;
        if (p >= s->length || (s->text[p] != '=' && s->text[p] != ':'))
            continue;
        p++;
        while (p < s->length && s->text[p] == ' ')
            p++;
        if (s->json && p + 1 < s->length && s->text[p] == '\\' && s->text[p + 1] == '"')
            p += 2;
        else if (p < s->length && (s->text[p] == '"' || s->text[p] == '\''))
            p++;
        size_t v = 0;
        while (p + v < s->length && !stops(s, p + v) && s->text[p + v] != ',' &&
               s->text[p + v] != ';' && s->text[p + v] != '}')
            v++;
        if (v < 6)
            continue;
        *start = p;
        *len = v;
        *end = p + v;
        return true;
    }
    return false;
}

int redact_scan(const char *text, size_t length, const RedactOptions *options,
                RedactFinding *out, int max)
{
    Scan s = { text, length, options && options->json };
    int total = 0, line = 1;
    size_t i = 0;
    while (i < length) {
        RedactKind kind = REDACT_KIND_COUNT;
        size_t start = 0, len = 0, end = 0;
        if (match_private_key(&s, i, &start, &len, &end))
            kind = REDACT_PRIVATE_KEY;
        else if (match_prefixed(&s, i, &kind, &start, &len, &end))
            ;
        else if (match_jwt(&s, i, &start, &len, &end))
            kind = REDACT_JWT;
        else if (match_bearer(&s, i, &start, &len, &end))
            kind = REDACT_BEARER;
        else if (match_assignment(&s, i, &start, &len, &end))
            kind = REDACT_ASSIGNMENT;
        if (kind != REDACT_KIND_COUNT) {
            if (total < max && out)
                out[total] = (RedactFinding){ kind, start, len, line };
            total++;
            for (size_t k = i; k < end; k++)
                line += text[k] == '\n';
            i = end > i ? end : i + 1;
            continue;
        }
        if (text[i] == '\n')
            line++;
        i++;
    }
    return total;
}

char *redact_apply(const char *text, size_t length, const RedactOptions *options,
                   size_t *out_length, int *count)
{
    static const char MASK[] = "[REDACTED]";
    int n = redact_scan(text, length, options, NULL, 0);
    RedactFinding *f = n ? malloc((size_t)n * sizeof *f) : NULL;
    if (n && !f)
        return NULL;
    redact_scan(text, length, options, f, n);
    char *out = malloc(length + (size_t)n * sizeof MASK + 1);
    if (!out) {
        free(f);
        return NULL;
    }
    size_t o = 0, from = 0;
    for (int k = 0; k < n; k++) {
        memcpy(out + o, text + from, f[k].start - from);
        o += f[k].start - from;
        memcpy(out + o, MASK, sizeof MASK - 1);
        o += sizeof MASK - 1;
        from = f[k].start + f[k].length;
    }
    memcpy(out + o, text + from, length - from);
    o += length - from;
    out[o] = '\0';
    free(f);
    if (out_length)
        *out_length = o;
    if (count)
        *count = n;
    return out;
}

const char *redact_kind_label(RedactKind kind)
{
    switch (kind) {
    case REDACT_AWS_KEY:      return N_("AWS access key");
    case REDACT_GITHUB_TOKEN: return N_("GitHub token");
    case REDACT_SLACK_TOKEN:  return N_("Slack token");
    case REDACT_GOOGLE_KEY:   return N_("Google API key");
    case REDACT_API_KEY:      return N_("API key");
    case REDACT_JWT:          return N_("JSON web token");
    case REDACT_PRIVATE_KEY:  return N_("Private key");
    case REDACT_BEARER:       return N_("Bearer token");
    case REDACT_ASSIGNMENT:   return N_("Password or secret");
    default:                  return N_("Secret");
    }
}

void redact_preview(const char *text, const RedactFinding *findings, int count,
                    int max_lines, char *out, size_t cap)
{
    size_t used = 0;
    if (!cap)
        return;
    out[0] = '\0';
    for (int k = 0; k < count && k < max_lines; k++) {
        const RedactFinding *f = &findings[k];
        char head[8];
        size_t show = f->length > 16 ? 4 : 0;   /* a hint, never the secret */
        memcpy(head, text + f->start, show);
        head[show] = '\0';
        int n = snprintf(out + used, cap - used, TR("line %d  %s  %s%s\n"), f->line,
                         TR(redact_kind_label(f->kind)), head, "\xE2\x80\xA6");
        if (n < 0 || (size_t)n >= cap - used)
            break;
        used += (size_t)n;
    }
    if (count > max_lines && used < cap)
        snprintf(out + used, cap - used, TR("and %d more\n"), count - max_lines);
}

static int check(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    return ok ? 0 : 1;
}

static int scan_kind(const char *text, bool json, RedactKind *kind, char *secret, size_t cap)
{
    RedactFinding f[8];
    RedactOptions o = { json };
    int n = redact_scan(text, strlen(text), &o, f, 8);
    if (n > 0) {
        *kind = f[0].kind;
        snprintf(secret, cap, "%.*s", (int)f[0].length, text + f[0].start);
    }
    return n;
}

int redact_selftest(void)
{
    int failures = 0;
    RedactKind k = REDACT_KIND_COUNT;
    char secret[256];

    failures += check(scan_kind("export AWS=AKIAIOSFODNN7EXAMPLE done", false, &k, secret, sizeof secret) == 1 &&
                      k == REDACT_AWS_KEY && strcmp(secret, "AKIAIOSFODNN7EXAMPLE") == 0,
                      "redact: an AWS access key id");
    failures += check(scan_kind("token ghp_0123456789abcdefghijklmnopqrstuvwxyz used", false, &k, secret, sizeof secret) == 1 &&
                      k == REDACT_GITHUB_TOKEN,
                      "redact: a GitHub token (the word 'token' before it is not an assignment)");
    failures += check(scan_kind("Authorization: Bearer abcdefghijklmnop.qrs", false, &k, secret, sizeof secret) == 1 &&
                      k == REDACT_BEARER && strcmp(secret, "abcdefghijklmnop.qrs") == 0,
                      "redact: a bearer token");
    failures += check(scan_kind("DB_PASSWORD=hunter2hunter2 next", false, &k, secret, sizeof secret) == 1 &&
                      k == REDACT_ASSIGNMENT && strcmp(secret, "hunter2hunter2") == 0,
                      "redact: password=value keeps the name and masks the value");
    failures += check(scan_kind("{\"api_key\": \"abcdef123456\"}", false, &k, secret, sizeof secret) == 1 &&
                      strcmp(secret, "abcdef123456") == 0,
                      "redact: a quoted JSON-style assignment");
    failures += check(scan_kind("jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.dozjgNryP4J3jVmNHl0w5N_XgL0n3I9PlFUP0THsR8U x",
                                false, &k, secret, sizeof secret) == 1 && k == REDACT_JWT,
                      "redact: a JSON web token");
    const char *pem = "a\n-----BEGIN RSA PRIVATE KEY-----\nMIIabc\ndef\n-----END RSA PRIVATE KEY-----\nafter";
    failures += check(scan_kind(pem, false, &k, secret, sizeof secret) == 1 && k == REDACT_PRIVATE_KEY &&
                      strncmp(secret, "-----BEGIN RSA", 14) == 0 && strstr(secret, "END RSA PRIVATE KEY-----") &&
                      !strstr(secret, "after"),
                      "redact: a whole private key block");
    failures += check(scan_kind("passwords are fine; the token was rotated; sk-short", false, &k, secret, sizeof secret) == 0 &&
                      scan_kind("git log --oneline; ls -la", false, &k, secret, sizeof secret) == 0,
                      "redact: ordinary text has no findings");
    {
        const char *cast = "[0.1, \"o\", \"PASSWORD=supersecret1\\r\\nnext\"]";
        RedactOptions o = { true };
        size_t len = 0;
        int count = 0;
        char *masked = redact_apply(cast, strlen(cast), &o, &len, &count);
        failures += check(masked && count == 1 &&
                          strcmp(masked, "[0.1, \"o\", \"PASSWORD=[REDACTED]\\r\\nnext\"]") == 0,
                          "redact: JSON mode stops at an escape, keeping the cast valid");
        free(masked);
    }
    {
        const char *text = "x ghp_0123456789abcdefghijklmnopqrstuvwxyz y\nAKIAIOSFODNN7EXAMPLE";
        RedactFinding f[4];
        char preview[256];
        int n = redact_scan(text, strlen(text), NULL, f, 4);
        redact_preview(text, f, n, 5, preview, sizeof preview);
        failures += check(n == 2 && f[1].line == 2 && strstr(preview, "line 1  GitHub token  ghp_") &&
                          !strstr(preview, "0123456789") && strstr(preview, "line 2  AWS access key  AKIA"),
                          "redact: the preview names each finding without showing it");
    }
    return failures;
}
