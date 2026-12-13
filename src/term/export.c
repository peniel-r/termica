#include "export.h"

#include <SDL3/SDL.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A growable byte buffer. Any failed allocation sticks, so callers check
 * once at the end. */
typedef struct Buf {
    char *data;
    size_t length;
    size_t cap;
    bool failed;
} Buf;

static void buf_put(Buf *b, const char *s, size_t n)
{
    if (b->failed || n == 0)
        return;
    if (b->length + n + 1u > b->cap) {
        size_t cap = b->cap ? b->cap : 256u;
        char *grown;
        while (cap < b->length + n + 1u) {
            if (cap > SIZE_MAX / 2u) {
                b->failed = true;
                return;
            }
            cap *= 2u;
        }
        grown = (char *)realloc(b->data, cap);
        if (!grown) {
            b->failed = true;
            return;
        }
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->length, s, n);
    b->length += n;
    b->data[b->length] = '\0';
}

static void buf_puts(Buf *b, const char *s)
{
    buf_put(b, s, strlen(s));
}

static void buf_printf(Buf *b, const char *fmt, ...)
{
    char small[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->failed = true;
        return;
    }
    if ((size_t)n < sizeof small) {
        buf_put(b, small, (size_t)n);
        return;
    }
    {
        char *big = (char *)malloc((size_t)n + 1u);
        if (!big) {
            b->failed = true;
            return;
        }
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1u, fmt, ap);
        va_end(ap);
        buf_put(b, big, (size_t)n);
        free(big);
    }
}

static char *buf_finish(Buf *b, size_t *out_length)
{
    if (out_length)
        *out_length = 0;
    if (b->failed || !b->data) {
        free(b->data);
        return NULL;
    }
    if (out_length)
        *out_length = b->length;
    return b->data;
}

/* Text for an HTML text node or attribute value. */
static void buf_escaped(Buf *b, const char *s)
{
    for (; s && *s; s++) {
        switch (*s) {
        case '<': buf_puts(b, "&lt;"); break;
        case '>': buf_puts(b, "&gt;"); break;
        case '&': buf_puts(b, "&amp;"); break;
        case '"': buf_puts(b, "&quot;"); break;
        default: buf_put(b, s, 1); break;
        }
    }
}

static bool starts_with(const char *s, const char *end, const char *prefix)
{
    size_t n = strlen(prefix);
    return (size_t)(end - s) >= n && memcmp(s, prefix, n) == 0;
}

/* --vt-palette-N: #rrggbb entries from the fragment's <style> block. */
static void read_palette(const char *s, const char *end, char palette[256][8])
{
    static const char key[] = "--vt-palette-";

    while (s < end) {
        const char *hit = NULL;
        for (const char *p = s; p + sizeof key - 1 <= end; p++) {
            if (memcmp(p, key, sizeof key - 1) == 0) {
                hit = p;
                break;
            }
        }
        if (!hit)
            return;
        s = hit + sizeof key - 1;
        {
            int index = 0, digits = 0;
            while (s < end && *s >= '0' && *s <= '9' && digits < 4) {
                index = index * 10 + (*s - '0');
                s++;
                digits++;
            }
            while (s < end && (*s == ':' || *s == ' '))
                s++;
            if (digits > 0 && index < 256 && end - s >= 7 && *s == '#') {
                memcpy(palette[index], s, 7);
                palette[index][7] = '\0';
            }
        }
    }
}

/* Keep a font name inside a CSS string inside an HTML attribute. */
static void buf_font_name(Buf *b, const char *font)
{
    for (; font && *font; font++) {
        if (strchr("'\"<>&;\\{}", *font) == NULL &&
            (unsigned char)*font >= 0x20)
            buf_put(b, font, 1);
    }
}

enum { TAG_SPAN, TAG_DIV, TAG_CONTAINER };

char *export_html_block(const char *fragment, size_t length,
                        const ExportStyle *style, size_t *out_length)
{
    static const char inline_div[] = "<div style=\"display: inline;";
    static const char palette_var[] = "var(--vt-palette-";
    char palette[256][8] = { { 0 } };
    unsigned char stack[256];
    size_t depth = 0, overflow = 0;
    bool container_seen = false;
    bool in_tag = false; /* text never holds a raw '<': it is escaped */
    const char *s = fragment ? fragment : "";
    const char *end = s + (fragment ? length : 0);
    Buf b = { 0 };

    if (starts_with(s, end, "<style>")) {
        const char *close = NULL;
        for (const char *p = s; p + 8 <= end; p++) {
            if (memcmp(p, "</style>", 8) == 0) {
                close = p;
                break;
            }
        }
        if (close) {
            read_palette(s, close, palette);
            s = close + 8;
        }
    }

    buf_puts(&b, "<pre style=\"margin:0;padding:12px;white-space:pre;font-family:");
    if (style && style->font_family && style->font_family[0]) {
        buf_puts(&b, "'");
        buf_font_name(&b, style->font_family);
        buf_puts(&b, "',");
    }
    buf_puts(&b, "monospace;");
    if (style)
        buf_printf(&b, "color:#%02x%02x%02x;background-color:#%02x%02x%02x;",
                   style->foreground[0], style->foreground[1], style->foreground[2],
                   style->background[0], style->background[1], style->background[2]);
    buf_puts(&b, "\">");

    while (s < end) {
        if (*s == '<' && starts_with(s, end, inline_div)) {
            if (depth < sizeof stack)
                stack[depth++] = TAG_SPAN;
            else
                overflow++;
            buf_puts(&b, "<span style=\"");
            s += sizeof inline_div - 1;
            in_tag = true;
        } else if (*s == '<' && starts_with(s, end, "<div")) {
            /* libghostty wraps everything in one block div; the <pre>
             * above replaces it. Any other div is kept. */
            bool container = !container_seen && depth == 0;
            if (depth < sizeof stack)
                stack[depth++] = container ? TAG_CONTAINER : TAG_DIV;
            else
                overflow++;
            if (container) {
                container_seen = true;
                while (s < end && *s != '>')
                    s++;
                if (s < end)
                    s++;
            } else {
                buf_put(&b, s, 1);
                s++;
                in_tag = true;
            }
        } else if (*s == '<' && starts_with(s, end, "</div>")) {
            if (overflow > 0) {
                overflow--;
                buf_puts(&b, "</span>");
            } else if (depth > 0) {
                unsigned char tag = stack[--depth];
                if (tag == TAG_SPAN)
                    buf_puts(&b, "</span>");
                else if (tag == TAG_DIV)
                    buf_puts(&b, "</div>");
            }
            s += 6;
        } else if (in_tag && *s == 'v' && starts_with(s, end, palette_var)) {
            const char *p = s + sizeof palette_var - 1;
            int index = 0, digits = 0;
            while (p < end && *p >= '0' && *p <= '9' && digits < 4) {
                index = index * 10 + (*p - '0');
                p++;
                digits++;
            }
            if (digits > 0 && index < 256 && p < end && *p == ')' &&
                palette[index][0]) {
                buf_puts(&b, palette[index]);
                s = p + 1;
            } else {
                buf_put(&b, s, 1);
                s++;
            }
        } else {
            if (*s == '<')
                in_tag = true;
            else if (*s == '>')
                in_tag = false;
            buf_put(&b, s, 1);
            s++;
        }
    }
    while (depth > 0) {
        unsigned char tag = stack[--depth];
        if (tag == TAG_SPAN)
            buf_puts(&b, "</span>");
        else if (tag == TAG_DIV)
            buf_puts(&b, "</div>");
    }
    buf_puts(&b, "</pre>");
    return buf_finish(&b, out_length);
}

char *export_html_page(const char *block, size_t length,
                       const ExportStyle *style, size_t *out_length)
{
    Buf b = { 0 };
    const char *title = style && style->title && style->title[0]
                            ? style->title : "termica";

    buf_puts(&b, "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n"
                 "<meta name=\"generator\" content=\"termica\">\n<title>");
    buf_escaped(&b, title);
    buf_puts(&b, "</title>\n</head>\n<body style=\"margin:0;");
    if (style)
        buf_printf(&b, "background-color:#%02x%02x%02x;",
                   style->background[0], style->background[1], style->background[2]);
    buf_puts(&b, "\">\n");
    buf_put(&b, block ? block : "", block ? length : 0);
    buf_puts(&b, "\n</body>\n</html>\n");
    return buf_finish(&b, out_length);
}

char *export_cf_html(const char *block, size_t length, size_t *out_length)
{
    /* Ten-digit offsets keep the header one fixed size, so the offsets
     * can be computed before it is written. */
    static const char header[] =
        "Version:0.9\r\n"
        "StartHTML:%010zu\r\n"
        "EndHTML:%010zu\r\n"
        "StartFragment:%010zu\r\n"
        "EndFragment:%010zu\r\n";
    static const char before[] =
        "<html>\r\n<head>\r\n<meta charset=\"utf-8\">\r\n</head>\r\n<body>\r\n"
        "<!--StartFragment-->";
    static const char after[] = "<!--EndFragment-->\r\n</body>\r\n</html>\r\n";
    size_t header_length = (size_t)snprintf(NULL, 0, header, (size_t)0, (size_t)0,
                                            (size_t)0, (size_t)0);
    size_t start_html = header_length;
    size_t start_fragment = start_html + sizeof before - 1;
    size_t end_fragment = start_fragment + (block ? length : 0);
    size_t end_html = end_fragment + sizeof after - 1;
    Buf b = { 0 };

    buf_printf(&b, header, start_html, end_html, start_fragment, end_fragment);
    buf_puts(&b, before);
    buf_put(&b, block ? block : "", block ? length : 0);
    buf_puts(&b, after);
    return buf_finish(&b, out_length);
}

/* The extension of the file name in path (after its last separator), or
 * NULL. */
static const char *path_extension(const char *path)
{
    const char *name = path, *dot = NULL;

    for (const char *p = path; *p; p++) {
        if (*p == '/' || *p == '\\')
            name = p + 1;
    }
    for (const char *p = name; *p; p++) {
        if (*p == '.')
            dot = p;
    }
    return dot && dot[1] ? dot + 1 : NULL;
}

ExportFormat export_format_for_path(const char *path, int filter)
{
    const char *ext = path ? path_extension(path) : NULL;

    if (ext) {
        if (SDL_strcasecmp(ext, "png") == 0)
            return EXPORT_FORMAT_PNG;
        return (SDL_strcasecmp(ext, "html") == 0 || SDL_strcasecmp(ext, "htm") == 0)
                   ? EXPORT_FORMAT_HTML : EXPORT_FORMAT_TEXT;
    }
    return filter == EXPORT_FILTER_HTML ? EXPORT_FORMAT_HTML
           : filter == EXPORT_FILTER_PNG ? EXPORT_FORMAT_PNG : EXPORT_FORMAT_TEXT;
}

char *export_path_with_extension(const char *path, ExportFormat format)
{
    size_t n;
    char *out;
    const char *suffix;

    if (!path)
        return NULL;
    n = strlen(path);
    suffix = path_extension(path) ? ""
             : format == EXPORT_FORMAT_HTML ? ".html"
             : format == EXPORT_FORMAT_PNG ? ".png" : ".txt";
    /* "name." has an empty extension: keep the dot, add the letters. */
    if (*suffix && n > 0 && path[n - 1] == '.')
        suffix++;
    out = (char *)malloc(n + strlen(suffix) + 1u);
    if (!out)
        return NULL;
    memcpy(out, path, n);
    strcpy(out + n, suffix);
    return out;
}

void export_default_name(char *out, size_t cap, int year, int month, int day,
                         int hour, int minute, int second)
{
    if (!out || cap == 0)
        return;
    snprintf(out, cap, "termica-%04d%02d%02d-%02d%02d%02d", year, month, day,
             hour, minute, second);
}

bool export_write_file(const char *path, const void *data, size_t length,
                       char *error, size_t error_cap)
{
    char *temporary = NULL;
    SDL_IOStream *io;
    bool ok;

    if (error && error_cap)
        error[0] = '\0';
    if (!path || !path[0]) {
        if (error && error_cap)
            snprintf(error, error_cap, "no file name");
        return false;
    }
    if (SDL_asprintf(&temporary, "%s.termica-tmp", path) < 0 || !temporary) {
        if (error && error_cap)
            snprintf(error, error_cap, "out of memory");
        return false;
    }
    io = SDL_IOFromFile(temporary, "wb");
    if (!io) {
        if (error && error_cap)
            snprintf(error, error_cap, "%s", SDL_GetError());
        SDL_free(temporary);
        return false;
    }
    ok = length == 0 || SDL_WriteIO(io, data, length) == length;
    if (!ok && error && error_cap)
        snprintf(error, error_cap, "%s", SDL_GetError());
    if (!SDL_CloseIO(io) && ok) {
        ok = false;
        if (error && error_cap)
            snprintf(error, error_cap, "%s", SDL_GetError());
    }
    if (ok && !SDL_RenamePath(temporary, path)) {
        ok = false;
        if (error && error_cap)
            snprintf(error, error_cap, "%s", SDL_GetError());
    }
    if (!ok)
        SDL_RemovePath(temporary);
    SDL_free(temporary);
    return ok;
}

int export_count_lines(const char *text, size_t length)
{
    int lines = 0;

    if (!text || length == 0)
        return 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] == '\n')
            lines++;
    }
    if (text[length - 1] != '\n')
        lines++;
    return lines;
}
