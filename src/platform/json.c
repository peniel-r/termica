/*
 * termica - minimal JSON builder and strict scanner, shared by the IPC
 * server and the automation hooks. No external dependencies.
 *
 * Strict C23.
 */
#include "json.h"

#include <SDL3/SDL.h>

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Minimal dynamic string buffer & JSON builder                              */
/* ------------------------------------------------------------------------- */

void jbuf_init(JsonBuf *b, size_t initial_cap)
{
    b->data = nullptr;
    b->len = 0;
    b->cap = 0;
    b->oom = false;
    if (initial_cap > 0) {
        b->data = (char *)malloc(initial_cap);
        if (b->data) {
            b->cap = initial_cap;
            b->data[0] = '\0';
        } else {
            b->oom = true;
        }
    }
}

void jbuf_free(JsonBuf *b)
{
    free(b->data);
    b->data = nullptr;
    b->len = 0;
    b->cap = 0;
}

static bool jbuf_reserve(JsonBuf *b, size_t extra)
{
    size_t need;
    size_t next;
    char *grown;

    if (b->oom)
        return false;
    if (extra > SIZE_MAX - b->len - 1u) {
        b->oom = true;
        return false;
    }
    need = b->len + extra + 1u;
    if (need <= b->cap)
        return true;
    next = b->cap ? b->cap : 256u;
    while (next < need) {
        if (next > SIZE_MAX / 2u) {
            next = need;
            break;
        }
        next *= 2u;
    }
    grown = (char *)realloc(b->data, next);
    if (!grown) {
        b->oom = true;
        return false;
    }
    b->data = grown;
    b->cap = next;
    return true;
}

void jbuf_append_mem(JsonBuf *b, const char *s, size_t n)
{
    if (n == 0)
        return;
    if (!jbuf_reserve(b, n))
        return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void jbuf_append(JsonBuf *b, const char *s)
{
    if (s)
        jbuf_append_mem(b, s, strlen(s));
}

void jbuf_append_ch(JsonBuf *b, char c)
{
    jbuf_append_mem(b, &c, 1u);
}

void jbuf_append_int(JsonBuf *b, int64_t v)
{
    char tmp[32];
    int n = SDL_snprintf(tmp, sizeof tmp, "%" PRId64, v);
    if (n > 0)
        jbuf_append_mem(b, tmp, (size_t)n);
}

void jbuf_append_uint(JsonBuf *b, uint64_t v)
{
    char tmp[32];
    int n = SDL_snprintf(tmp, sizeof tmp, "%" PRIu64, v);
    if (n > 0)
        jbuf_append_mem(b, tmp, (size_t)n);
}

void jbuf_append_json_string(JsonBuf *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;

    jbuf_append_ch(b, '"');
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  jbuf_append_mem(b, "\\\"", 2u); break;
        case '\\': jbuf_append_mem(b, "\\\\", 2u); break;
        case '\b': jbuf_append_mem(b, "\\b", 2u); break;
        case '\f': jbuf_append_mem(b, "\\f", 2u); break;
        case '\n': jbuf_append_mem(b, "\\n", 2u); break;
        case '\r': jbuf_append_mem(b, "\\r", 2u); break;
        case '\t': jbuf_append_mem(b, "\\t", 2u); break;
        default:
            if (c < 0x20u) {
                char esc[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0Fu] };
                jbuf_append_mem(b, esc, 6u);
            } else {
                jbuf_append_ch(b, (char)c);
            }
            break;
        }
    }
    jbuf_append_ch(b, '"');
}

void jbuf_append_cstr(JsonBuf *b, const char *s)
{
    if (!s)
        s = "";
    jbuf_append_json_string(b, s, strlen(s));
}

/* ------------------------------------------------------------------------- */
/* Minimal strict JSON scanner (no external deps)                            */
/* ------------------------------------------------------------------------- */

const char *json_skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p;
}

const char *json_skip_string(const char *p, const char *end)
{
    if (p >= end || *p != '"')
        return nullptr;
    p++;
    while (p < end) {
        if (*p == '\\') {
            p += 2;
            continue;
        }
        if (*p == '"')
            return p + 1;
        p++;
    }
    return nullptr;
}

const char *json_skip_value(const char *p, const char *end)
{
    p = json_skip_ws(p, end);
    if (p >= end)
        return nullptr;
    if (*p == '"')
        return json_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (p < end && depth > 0) {
            if (*p == '"') {
                p = json_skip_string(p, end);
                if (!p)
                    return nullptr;
                continue;
            }
            if (*p == open)
                depth++;
            else if (*p == close)
                depth--;
            p++;
        }
        return depth == 0 ? p : nullptr;
    }
    /* number, true, false, null */
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
        p++;
    return p;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool json_decode_string(const char *val, size_t val_len,
                               char *out, size_t out_cap, size_t *out_len)
{
    const char *p = val;
    const char *end = val + val_len;
    size_t o = 0;

    if (!val || !out || out_cap == 0 || val_len < 2u || *p != '"' || end[-1] != '"')
        return false;
    p++;
    end--;
    while (p < end) {
        char c = *p++;
        if (c == '\\') {
            if (p >= end)
                return false;
            char esc = *p++;
            switch (esc) {
            case '"':  c = '"'; break;
            case '\\': c = '\\'; break;
            case '/':  c = '/'; break;
            case 'b':  c = '\b'; break;
            case 'f':  c = '\f'; break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            case 'u': {
                if (end - p < 4)
                    return false;
                int h0 = hex_digit(p[0]);
                int h1 = hex_digit(p[1]);
                int h2 = hex_digit(p[2]);
                int h3 = hex_digit(p[3]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0)
                    return false;
                uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                p += 4;
                if (cp < 0x80u) {
                    if (o + 1u < out_cap)
                        out[o++] = (char)cp;
                } else if (cp < 0x800u) {
                    if (o + 2u < out_cap) {
                        out[o++] = (char)(0xC0u | (cp >> 6));
                        out[o++] = (char)(0x80u | (cp & 0x3Fu));
                    }
                } else {
                    if (o + 3u < out_cap) {
                        out[o++] = (char)(0xE0u | (cp >> 12));
                        out[o++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                        out[o++] = (char)(0x80u | (cp & 0x3Fu));
                    }
                }
                continue;
            }
            default:
                return false;
            }
        }
        if (o + 1u < out_cap)
            out[o++] = c;
    }
    out[o] = '\0';
    if (out_len)
        *out_len = o;
    return true;
}

bool json_find_field(const char *obj, size_t obj_len, const char *key,
                            const char **out_val, size_t *out_len)
{
    const char *p = json_skip_ws(obj, obj + obj_len);
    const char *end = obj + obj_len;
    char key_buf[128];

    if (p >= end || *p != '{')
        return false;
    p++;
    while (p < end) {
        const char *k_start;
        const char *k_end;
        const char *v_start;
        const char *v_end;

        p = json_skip_ws(p, end);
        if (p >= end || *p == '}')
            return false;
        if (*p != '"')
            return false;
        k_start = p;
        k_end = json_skip_string(p, end);
        if (!k_end)
            return false;
        p = json_skip_ws(k_end, end);
        if (p >= end || *p != ':')
            return false;
        p++;
        v_start = json_skip_ws(p, end);
        v_end = json_skip_value(v_start, end);
        if (!v_end)
            return false;

        if (json_decode_string(k_start, (size_t)(k_end - k_start),
                               key_buf, sizeof key_buf, nullptr) &&
            strcmp(key_buf, key) == 0) {
            if (out_val)
                *out_val = v_start;
            if (out_len)
                *out_len = (size_t)(v_end - v_start);
            return true;
        }
        p = json_skip_ws(v_end, end);
        if (p < end && *p == ',')
            p++;
    }
    return false;
}

bool json_get_string(const char *obj, size_t obj_len, const char *key,
                            char *out, size_t out_cap, size_t *out_len)
{
    const char *v = nullptr;
    size_t vlen = 0;
    if (!json_find_field(obj, obj_len, key, &v, &vlen))
        return false;
    return json_decode_string(v, vlen, out, out_cap, out_len);
}

bool json_get_int64(const char *obj, size_t obj_len, const char *key,
                           int64_t *out)
{
    const char *v = nullptr;
    size_t vlen = 0;
    char tmp[64];
    char *endptr = nullptr;
    long long parsed;

    if (!json_find_field(obj, obj_len, key, &v, &vlen) ||
        vlen == 0 || vlen >= sizeof tmp)
        return false;
    memcpy(tmp, v, vlen);
    tmp[vlen] = '\0';
    errno = 0;
    parsed = strtoll(tmp, &endptr, 10);
    if (errno != 0 || !endptr || endptr == tmp || *endptr != '\0')
        return false;
    if (out)
        *out = (int64_t)parsed;
    return true;
}

bool json_get_bool(const char *obj, size_t obj_len, const char *key,
                          bool *out)
{
    const char *v = nullptr;
    size_t vlen = 0;

    if (!json_find_field(obj, obj_len, key, &v, &vlen))
        return false;
    if (vlen == 4u && memcmp(v, "true", 4u) == 0) {
        if (out) *out = true;
        return true;
    }
    if (vlen == 5u && memcmp(v, "false", 5u) == 0) {
        if (out) *out = false;
        return true;
    }
    return false;
}

void jbuf_append_bool(JsonBuf *b, bool v)
{
    jbuf_append(b, v ? "true" : "false");
}

bool json_array_each(const char *arr, size_t arr_len,
                     bool (*fn)(const char *value, size_t length, void *userdata),
                     void *userdata)
{
    const char *end = arr + arr_len;
    const char *p = json_skip_ws(arr, end);

    if (!arr || !fn || p >= end || *p != '[')
        return false;
    p = json_skip_ws(p + 1, end);
    if (p < end && *p == ']')
        return true;
    while (p < end) {
        const char *v_end = json_skip_value(p, end);

        if (!v_end || !fn(p, (size_t)(v_end - p), userdata))
            return false;
        p = json_skip_ws(v_end, end);
        if (p < end && *p == ',') {
            p = json_skip_ws(p + 1, end);
            continue;
        }
        return p < end && *p == ']';
    }
    return false;
}