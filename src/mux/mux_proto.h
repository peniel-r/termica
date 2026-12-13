#ifndef TERMICA_MUX_PROTO_H
#define TERMICA_MUX_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Little-endian [u32 type][u32 payload length], followed by binary payload. */
#define MUX_PROTO_VERSION 3u   /* 3: whole-layout sync and tab state (IP-202) */
#define MUX_FRAME_HEADER_BYTES 8u
#define MUX_MAX_MSG_BYTES (4u * 1024u * 1024u)

typedef enum MuxMsgType {
    MUX_MSG_HELLO = 1,
    MUX_MSG_WELCOME = 2,
    MUX_MSG_NEW_PANE = 3,
    MUX_MSG_SPLIT_PANE = 4,
    MUX_MSG_NEW_TAB = 5,
    MUX_MSG_NEW_WORKSPACE = 6,
    MUX_MSG_CLOSE_PANE = 7,
    MUX_MSG_INPUT = 8,
    MUX_MSG_RESIZE = 9,
    MUX_MSG_LAYOUT_SYNC = 10,
    MUX_MSG_DETACH = 11,
    MUX_MSG_KILL_SERVER = 12,
    MUX_MSG_LIST_REQ = 13,
    MUX_MSG_LIST_RESP = 14,
    MUX_MSG_STATE_SNAPSHOT = 15,
    MUX_MSG_PANE_SNAPSHOT = 16,
    MUX_MSG_OUTPUT = 17,
    MUX_MSG_PANE_EXITED = 18,
    MUX_MSG_ERROR = 19,
    MUX_MSG_USER_VAR = 20,
} MuxMsgType;

static inline void mux_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static inline void mux_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint16_t mux_get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t mux_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct MuxBuf {
    uint8_t *data;
    size_t len;
    size_t cap;
    bool oom; /* Sticky failure: allocation, bounds, or invalid input. */
} MuxBuf;

static inline void mux_buf_init(MuxBuf *b)
{
    *b = (MuxBuf){0};
}

static inline void mux_buf_free(MuxBuf *b)
{
    free(b->data);
    mux_buf_init(b);
}

static inline bool mux_buf_reserve(MuxBuf *b, size_t add)
{
    if (b->oom)
        return false;
    if (add > MUX_MAX_MSG_BYTES - b->len) {
        b->oom = true;
        return false;
    }
    const size_t need = b->len + add;
    if (need <= b->cap)
        return true;
    size_t cap = b->cap ? b->cap : 256u;
    while (cap < need)
        cap *= 2u;
    uint8_t *data = realloc(b->data, cap);
    if (!data) {
        b->oom = true;
        return false;
    }
    b->data = data;
    b->cap = cap;
    return true;
}

static inline void mux_buf_u8(MuxBuf *b, uint8_t value)
{
    if (mux_buf_reserve(b, 1))
        b->data[b->len++] = value;
}

static inline void mux_buf_u16(MuxBuf *b, uint16_t value)
{
    if (mux_buf_reserve(b, 2)) {
        mux_put_u16(b->data + b->len, value);
        b->len += 2;
    }
}

static inline void mux_buf_u32(MuxBuf *b, uint32_t value)
{
    if (mux_buf_reserve(b, 4)) {
        mux_put_u32(b->data + b->len, value);
        b->len += 4;
    }
}

static inline void mux_buf_bytes(MuxBuf *b, const void *data, size_t len)
{
    if (!len)
        return;
    if (!data) {
        b->oom = true;
        return;
    }
    if (mux_buf_reserve(b, len)) {
        memcpy(b->data + b->len, data, len);
        b->len += len;
    }
}

/* Strings carry a u16 byte length; neither writing nor reading truncates. */
static inline void mux_buf_str(MuxBuf *b, const char *s)
{
    if (b->oom)
        return;
    size_t len = 0;
    if (s) {
        while (len <= UINT16_MAX && s[len])
            ++len;
    }
    if (len > UINT16_MAX) {
        b->oom = true;
        return;
    }
    if (mux_buf_reserve(b, 2 + len)) {
        mux_put_u16(b->data + b->len, (uint16_t)len);
        if (len)
            memcpy(b->data + b->len + 2, s, len);
        b->len += 2 + len;
    }
}

typedef struct MuxReader {
    const uint8_t *data;
    size_t len;
    size_t pos;
} MuxReader;

static inline bool mux_reader_has(const MuxReader *r, size_t len)
{
    return r->pos <= r->len && len <= r->len - r->pos;
}

static inline bool mux_read_u8(MuxReader *r, uint8_t *out)
{
    if (!mux_reader_has(r, 1))
        return false;
    *out = r->data[r->pos++];
    return true;
}

static inline bool mux_read_u16(MuxReader *r, uint16_t *out)
{
    if (!mux_reader_has(r, 2))
        return false;
    *out = mux_get_u16(r->data + r->pos);
    r->pos += 2;
    return true;
}

static inline bool mux_read_u32(MuxReader *r, uint32_t *out)
{
    if (!mux_reader_has(r, 4))
        return false;
    *out = mux_get_u32(r->data + r->pos);
    r->pos += 4;
    return true;
}

static inline bool mux_read_str(MuxReader *r, char *out, size_t cap)
{
    if (!mux_reader_has(r, 2))
        return false;
    const size_t len = mux_get_u16(r->data + r->pos);
    const uint8_t *str = r->data + r->pos + 2;
    if (!mux_reader_has(r, 2 + len) || (out && len >= cap) || memchr(str, '\0', len))
        return false;
    if (out) {
        memcpy(out, str, len);
        out[len] = '\0';
    }
    r->pos += 2 + len;
    return true;
}

#endif
