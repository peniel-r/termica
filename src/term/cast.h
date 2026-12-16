/*
 * termica - asciinema v2 cast writer (IP-205).
 *
 * One JSON header line, then one [time, code, data] line per event: "o"
 * output, "i" input (only when asked for), "r" resize ("80x24"). Data is
 * JSON-escaped UTF-8; a sequence split across two chunks is held back and
 * finished with the next one, and invalid bytes become U+FFFD, so every
 * line parses. Writes go through a sink, so tests use memory. No
 * environment variables are written.
 *
 * Strict C23.
 */
#ifndef TERMICA_CAST_H
#define TERMICA_CAST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef bool (*CastSink)(void *ctx, const void *data, size_t length);

typedef struct CastWriter {
    CastSink  sink;
    void     *ctx;
    uint64_t  start_ns;
    uint8_t   carry[2][4];   /* per stream: output, input */
    uint8_t   carry_len[2];
    bool      record_input;
    bool      input_paused;  /* IP-307: secure input drops keystrokes */
    uint16_t  cols, rows;    /* last size, so a refit to the same size is not an event */
    bool      failed;        /* a write failed; later events are dropped */
    uint64_t  events;
    uint64_t  output_bytes;
} CastWriter;

/* Writes the header. timestamp is Unix seconds; title may be NULL. */
bool cast_begin(CastWriter *w, CastSink sink, void *ctx, uint16_t cols, uint16_t rows,
                int64_t timestamp, const char *title, uint64_t now_ns, bool record_input);

void cast_output(CastWriter *w, uint64_t now_ns, const void *data, size_t length);
void cast_input(CastWriter *w, uint64_t now_ns, const void *data, size_t length);
void cast_resize(CastWriter *w, uint64_t now_ns, uint16_t cols, uint16_t rows);

/* Flushes a held-back partial sequence as U+FFFD. */
void cast_end(CastWriter *w, uint64_t now_ns);

int cast_selftest(void);

#endif /* TERMICA_CAST_H */
