/* termica - asciinema v2 cast writer. See cast.h. */
#include "cast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put(CastWriter *w, const void *data, size_t length)
{
    if (!w->failed && length && !w->sink(w->ctx, data, length))
        w->failed = true;
}

static void put_str(CastWriter *w, const char *s)
{
    put(w, s, strlen(s));
}

/* The length of a valid UTF-8 sequence at p (1..4), 0 when invalid, or -n
 * when the n available bytes are a valid but incomplete prefix. */
static int utf8_length(const uint8_t *p, size_t avail)
{
    uint8_t c = p[0];
    int need;
    uint8_t lo = 0x80, hi = 0xBF;
    if (c < 0x80)
        return 1;
    if (c >= 0xC2 && c <= 0xDF)
        need = 2;
    else if (c >= 0xE0 && c <= 0xEF) {
        need = 3;
        if (c == 0xE0) lo = 0xA0;          /* no overlongs */
        if (c == 0xED) hi = 0x9F;          /* no surrogates */
    } else if (c >= 0xF0 && c <= 0xF4) {
        need = 4;
        if (c == 0xF0) lo = 0x90;
        if (c == 0xF4) hi = 0x8F;
    } else
        return 0;
    for (int k = 1; k < need; k++) {
        if ((size_t)k >= avail)
            return -k;
        uint8_t b = p[k];
        if (k == 1 ? (b < lo || b > hi) : (b < 0x80 || b > 0xBF))
            return 0;
    }
    return need;
}

/* Escapes bytes as the inside of a JSON string, keeping an incomplete
 * trailing sequence in the stream's carry. */
static void put_escaped(CastWriter *w, int stream, const uint8_t *data, size_t length)
{
    char buf[1024];
    size_t used = 0;
    uint8_t joined[8];
    size_t i = 0;

    /* Finish a sequence held back from the last chunk. */
    while (w->carry_len[stream] && i < length) {
        size_t have = w->carry_len[stream];
        memcpy(joined, w->carry[stream], have);
        joined[have] = data[i];
        int n = utf8_length(joined, have + 1);
        if (n < 0) {
            w->carry[stream][have] = data[i++];
            w->carry_len[stream]++;
            continue;
        }
        w->carry_len[stream] = 0;
        if (n > 0) {
            memcpy(buf + used, joined, (size_t)n);
            used += (size_t)n;
            i++;
        } else {
            memcpy(buf + used, "\\ufffd", 6);   /* the held bytes were bad */
            used += 6;
        }
    }
    while (i < length) {
        if (used > sizeof buf - 16) {
            put(w, buf, used);
            used = 0;
        }
        uint8_t c = data[i];
        if (c == '"' || c == '\\') {
            buf[used++] = '\\';
            buf[used++] = (char)c;
            i++;
        } else if (c < 0x20 || c == 0x7F) {
            static const char HEX[] = "0123456789abcdef";
            switch (c) {
            case '\n': memcpy(buf + used, "\\n", 2); used += 2; break;
            case '\r': memcpy(buf + used, "\\r", 2); used += 2; break;
            case '\t': memcpy(buf + used, "\\t", 2); used += 2; break;
            case '\b': memcpy(buf + used, "\\b", 2); used += 2; break;
            case '\f': memcpy(buf + used, "\\f", 2); used += 2; break;
            default:
                memcpy(buf + used, "\\u00", 4);
                buf[used + 4] = HEX[c >> 4];
                buf[used + 5] = HEX[c & 15];
                used += 6;
            }
            i++;
        } else {
            int n = utf8_length(data + i, length - i);
            if (n < 0) {
                memcpy(w->carry[stream], data + i, length - i);
                w->carry_len[stream] = (uint8_t)(length - i);
                break;
            }
            if (n == 0) {
                memcpy(buf + used, "\\ufffd", 6);
                used += 6;
                i++;
            } else {
                memcpy(buf + used, data + i, (size_t)n);
                used += (size_t)n;
                i += (size_t)n;
            }
        }
    }
    put(w, buf, used);
}

static void put_time(CastWriter *w, uint64_t now_ns)
{
    char t[48];
    uint64_t us = (now_ns > w->start_ns ? now_ns - w->start_ns : 0) / 1000u;
    int n = snprintf(t, sizeof t, "[%llu.%06llu, ", (unsigned long long)(us / 1000000u),
                     (unsigned long long)(us % 1000000u));
    put(w, t, (size_t)n);
}

static void event(CastWriter *w, int stream, const char *code, uint64_t now_ns,
                  const void *data, size_t length)
{
    if (w->failed || !length)
        return;
    put_time(w, now_ns);
    put_str(w, code);
    put_str(w, ", \"");
    put_escaped(w, stream, data, length);
    put_str(w, "\"]\n");
    w->events++;
}

bool cast_begin(CastWriter *w, CastSink sink, void *ctx, uint16_t cols, uint16_t rows,
                int64_t timestamp, const char *title, uint64_t now_ns, bool record_input)
{
    char head[128];
    memset(w, 0, sizeof *w);
    w->sink = sink;
    w->ctx = ctx;
    w->start_ns = now_ns;
    w->record_input = record_input;
    w->cols = cols;
    w->rows = rows;
    int n = snprintf(head, sizeof head, "{\"version\": 2, \"width\": %u, \"height\": %u, \"timestamp\": %lld",
                     cols, rows, (long long)timestamp);
    put(w, head, (size_t)n);
    if (title && title[0]) {
        put_str(w, ", \"title\": \"");
        put_escaped(w, 0, (const uint8_t *)title, strlen(title));
        w->carry_len[0] = 0;
        put_str(w, "\"");
    }
    put_str(w, "}\n");
    return !w->failed;
}

void cast_output(CastWriter *w, uint64_t now_ns, const void *data, size_t length)
{
    w->output_bytes += length;
    event(w, 0, "\"o\"", now_ns, data, length);
}

void cast_input(CastWriter *w, uint64_t now_ns, const void *data, size_t length)
{
    if (w->record_input && !w->input_paused)
        event(w, 1, "\"i\"", now_ns, data, length);
}

void cast_resize(CastWriter *w, uint64_t now_ns, uint16_t cols, uint16_t rows)
{
    char line[32];
    if (w->failed || (cols == w->cols && rows == w->rows))
        return;
    w->cols = cols;
    w->rows = rows;
    /* Plain ASCII, so it bypasses the streams' UTF-8 carry. */
    int n = snprintf(line, sizeof line, "\"r\", \"%ux%u\"]\n", cols, rows);
    put_time(w, now_ns);
    put(w, line, (size_t)n);
    w->events++;
}

void cast_end(CastWriter *w, uint64_t now_ns)
{
    for (int stream = 0; stream < 2; stream++) {
        if (!w->carry_len[stream])
            continue;
        w->carry_len[stream] = 0;
        put_time(w, now_ns);
        put_str(w, stream ? "\"i\", \"\\ufffd\"]\n" : "\"o\", \"\\ufffd\"]\n");
    }
}

/* ---- tests ---- */

typedef struct Mem {
    char  *data;
    size_t length;
} Mem;

static bool mem_sink(void *ctx, const void *data, size_t length)
{
    Mem *m = ctx;
    char *grown = realloc(m->data, m->length + length + 1);
    if (!grown)
        return false;
    memcpy(grown + m->length, data, length);
    m->data = grown;
    m->length += length;
    m->data[m->length] = '\0';
    return true;
}

static int check(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    return ok ? 0 : 1;
}

int cast_selftest(void)
{
    int failures = 0;
    Mem m = {0};
    CastWriter w;
    const uint64_t s = 1000000000u;

    cast_begin(&w, mem_sink, &m, 80, 24, 1765600000, "Tab \"1\"", 5 * s, false);
    cast_output(&w, 5 * s + 1500000u, "hi\r\n\x1b[31m\"x\"\\", 13);
    cast_input(&w, 6 * s, "secret", 6);
    cast_resize(&w, 7 * s, 100, 30);
    /* "é" (C3 A9) split across two chunks, then a lone invalid byte. */
    cast_output(&w, 8 * s, "a\xC3", 2);
    cast_output(&w, 8 * s, "\xA9" "b\xFF", 3);
    cast_output(&w, 9 * s, "\xE2\x82", 2);   /* unfinished at the end */
    cast_end(&w, 10 * s);
    const char *want =
        "{\"version\": 2, \"width\": 80, \"height\": 24, \"timestamp\": 1765600000, \"title\": \"Tab \\\"1\\\"\"}\n"
        "[0.001500, \"o\", \"hi\\r\\n\\u001b[31m\\\"x\\\"\\\\\"]\n"
        "[2.000000, \"r\", \"100x30\"]\n"
        "[3.000000, \"o\", \"a\"]\n"
        "[3.000000, \"o\", \"\xC3\xA9" "b\\ufffd\"]\n"
        "[4.000000, \"o\", \"\"]\n"
        "[5.000000, \"o\", \"\\ufffd\"]\n";
    failures += check(m.data && strcmp(m.data, want) == 0,
                      "cast: header, escapes, timing, resize; input is off unless asked");
    if (m.data && strcmp(m.data, want) != 0)
        printf("got:\n%s\n", m.data);
    failures += check(w.output_bytes == 20 && !w.failed, "cast: counts output bytes");
    free(m.data);
    m = (Mem){0};
    cast_begin(&w, mem_sink, &m, 10, 5, 0, NULL, 0, true);
    cast_input(&w, 0, "ls\r", 3);
    failures += check(m.data && strstr(m.data, "[0.000000, \"i\", \"ls\\r\"]\n") &&
                      !strstr(m.data, "title"),
                      "cast: input events when record_input is on");
    w.input_paused = true;                      /* IP-307 secure input */
    cast_input(&w, 0, "hunter2\r", 8);
    w.input_paused = false;
    cast_input(&w, 0, "x", 1);
    failures += check(m.data && !strstr(m.data, "hunter2") && strstr(m.data, "\"i\", \"x\""),
                      "cast: no input events while secure input pauses them");
    free(m.data);
    return failures;
}
