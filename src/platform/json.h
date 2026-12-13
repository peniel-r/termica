/*
 * termica - minimal JSON builder and strict scanner (see json.c).
 *
 * JsonBuf grows on demand; after an allocation failure `oom` is set and
 * further appends are ignored. The scanner reads one object level at a
 * time: json_find_field returns the raw text of a field's value.
 *
 * Strict C23.
 */
#ifndef TERMICA_JSON_H
#define TERMICA_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct JsonBuf {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} JsonBuf;

void jbuf_init(JsonBuf *b, size_t initial_cap);
void jbuf_free(JsonBuf *b);
void jbuf_append_mem(JsonBuf *b, const char *s, size_t n);
void jbuf_append(JsonBuf *b, const char *s);
void jbuf_append_ch(JsonBuf *b, char c);
void jbuf_append_int(JsonBuf *b, int64_t v);
void jbuf_append_uint(JsonBuf *b, uint64_t v);
/* A quoted, escaped JSON string of n bytes. */
void jbuf_append_json_string(JsonBuf *b, const char *s, size_t n);
void jbuf_append_cstr(JsonBuf *b, const char *s);
void jbuf_append_bool(JsonBuf *b, bool v);

const char *json_skip_ws(const char *p, const char *end);
const char *json_skip_string(const char *p, const char *end);
const char *json_skip_value(const char *p, const char *end);
bool json_decode_string(const char *val, size_t val_len,
                        char *out, size_t out_cap, size_t *out_len);
bool json_find_field(const char *obj, size_t obj_len, const char *key,
                     const char **out_val, size_t *out_len);
bool json_get_string(const char *obj, size_t obj_len, const char *key,
                     char *out, size_t out_cap, size_t *out_len);
bool json_get_int64(const char *obj, size_t obj_len, const char *key,
                    int64_t *out);
bool json_get_bool(const char *obj, size_t obj_len, const char *key,
                   bool *out);
/* Call fn for each element of a JSON array (raw value text); false when
 * `arr` is not an array or fn returns false. */
bool json_array_each(const char *arr, size_t arr_len,
                     bool (*fn)(const char *value, size_t length, void *userdata),
                     void *userdata);

#endif /* TERMICA_JSON_H */
