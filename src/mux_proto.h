/*
 * termica - client/server multiplexer wire protocol definitions and helpers.
 *
 * All messages are length-prefixed frames: [u32 type][u32 length][payload...]
 * Multi-byte integers are little-endian. Strings are [u16 len][utf8 bytes].
 *
 * Strict C99.
 */

#ifndef TERMICA_MUX_PROTO_H
#define TERMICA_MUX_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MUX_PROTO_VERSION 1u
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
    MUX_MSG_ERROR = 19
} MuxMsgType;

static inline void mux_put_u8(uint8_t *p, uint8_t v)
{
    p[0] = v;
}

static inline void mux_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void mux_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint8_t mux_get_u8(const uint8_t *p)
{
    return p[0];
}

static inline uint16_t mux_get_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t mux_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct MuxBuf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
    bool     oom;
} MuxBuf;

static inline void mux_buf_init(MuxBuf *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    b->oom = false;
}

static inline void mux_buf_free(MuxBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static inline bool mux_buf_reserve(MuxBuf *b, size_t add)
{
    size_t need;
    size_t next;
    uint8_t *grown;

    if (b->oom)
        return false;
    need = b->len + add;
    if (need <= b->cap)
        return true;
    next = b->cap ? b->cap * 2u : 256u;
    while (next < need)
        next *= 2u;
    grown = (uint8_t *)realloc(b->data, next);
    if (!grown) {
        b->oom = true;
        return false;
    }
    b->data = grown;
    b->cap = next;
    return true;
}

static inline void mux_buf_u8(MuxBuf *b, uint8_t v)
{
    if (!mux_buf_reserve(b, 1))
        return;
    b->data[b->len++] = v;
}

static inline void mux_buf_u16(MuxBuf *b, uint16_t v)
{
    if (!mux_buf_reserve(b, 2))
        return;
    mux_put_u16(b->data + b->len, v);
    b->len += 2;
}

static inline void mux_buf_u32(MuxBuf *b, uint32_t v)
{
    if (!mux_buf_reserve(b, 4))
        return;
    mux_put_u32(b->data + b->len, v);
    b->len += 4;
}

static inline void mux_buf_bytes(MuxBuf *b, const void *ptr, size_t len)
{
    if (len == 0)
        return;
    if (!mux_buf_reserve(b, len))
        return;
    memcpy(b->data + b->len, ptr, len);
    b->len += len;
}

static inline void mux_buf_str(MuxBuf *b, const char *s)
{
    size_t len = s ? strlen(s) : 0;
    if (len > 65535u)
        len = 65535u;
    mux_buf_u16(b, (uint16_t)len);
    mux_buf_bytes(b, s, len);
}

typedef struct MuxReader {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
} MuxReader;

static inline bool mux_read_u8(MuxReader *r, uint8_t *out)
{
    if (r->pos + 1 > r->len)
        return false;
    *out = mux_get_u8(r->data + r->pos);
    r->pos += 1;
    return true;
}

static inline bool mux_read_u16(MuxReader *r, uint16_t *out)
{
    if (r->pos + 2 > r->len)
        return false;
    *out = mux_get_u16(r->data + r->pos);
    r->pos += 2;
    return true;
}

static inline bool mux_read_u32(MuxReader *r, uint32_t *out)
{
    if (r->pos + 4 > r->len)
        return false;
    *out = mux_get_u32(r->data + r->pos);
    r->pos += 4;
    return true;
}

static inline bool mux_read_str(MuxReader *r, char *out, size_t cap)
{
    uint16_t slen = 0;
    size_t copy_len;

    if (!mux_read_u16(r, &slen))
        return false;
    if (r->pos + slen > r->len)
        return false;
    if (out && cap > 0) {
        copy_len = slen;
        if (copy_len >= cap)
            copy_len = cap - 1;
        if (copy_len > 0)
            memcpy(out, r->data + r->pos, copy_len);
        out[copy_len] = '\0';
    }
    r->pos += slen;
    return true;
}

#endif /* TERMICA_MUX_PROTO_H */
