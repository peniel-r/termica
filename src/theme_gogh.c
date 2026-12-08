/*
 * termica - Gogh (https://github.com/Gogh-Co/Gogh) theme catalog & CLI.
 * See theme_gogh.h.
 *
 * Strict C23.
 */

#include "theme_gogh.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

constexpr size_t GOGH_MAX_CATALOG_BYTES = 8u * 1024u * 1024u;

static void set_error(char *error, size_t cap, const char *msg)
{
    if (error && cap > 0)
        SDL_strlcpy(error, msg ? msg : "", cap);
}

bool gogh_slugify(const char *name, char *out, size_t capacity)
{
    size_t w = 0;
    bool prev_dash = true;

    if (!name || !name[0] || !out || capacity < 2)
        return false;

    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (w + 1 >= capacity)
                break;
            out[w++] = (char)c;
            prev_dash = false;
        } else if (c >= 'A' && c <= 'Z') {
            if (w + 1 >= capacity)
                break;
            out[w++] = (char)(c + 32);
            prev_dash = false;
        } else if (c == '-' || c == '_' || c == ' ' || c == '.' || c == '/') {
            if (!prev_dash && w + 1 < capacity) {
                out[w++] = '-';
                prev_dash = true;
            }
        }
    }
    while (w > 0 && out[w - 1] == '-')
        w--;
    out[w] = '\0';
    return w > 0 && theme_normalize_name(out, nullptr, 0);
}

/* ------------------------------------------------------------------------- */
/* Minimal JSON scanner for Gogh data/themes.json                            */
/* ------------------------------------------------------------------------- */

typedef struct JsonCursor {
    const char *p;
    const char *end;
} JsonCursor;

static void json_skip_ws(JsonCursor *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' ||
                             *c->p == '\r' || *c->p == '\n'))
        c->p++;
}

static bool json_parse_hex4(const char *p, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char ch = p[i];
        unsigned d;
        if (ch >= '0' && ch <= '9') d = (unsigned)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') d = (unsigned)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') d = (unsigned)(ch - 'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    *out = v;
    return true;
}

static bool json_read_string(JsonCursor *c, char *out, size_t cap)
{
    size_t w = 0;

    json_skip_ws(c);
    if (c->p >= c->end || *c->p != '"')
        return false;
    c->p++;

    while (c->p < c->end) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '"') {
            if (out && cap > 0)
                out[w < cap ? w : cap - 1] = '\0';
            return true;
        }
        if (ch == '\\') {
            if (c->p >= c->end)
                return false;
            char esc = *c->p++;
            char decoded = 0;
            switch (esc) {
            case '"':  decoded = '"'; break;
            case '\\': decoded = '\\'; break;
            case '/':  decoded = '/'; break;
            case 'b':  decoded = '\b'; break;
            case 'f':  decoded = '\f'; break;
            case 'n':  decoded = '\n'; break;
            case 'r':  decoded = '\r'; break;
            case 't':  decoded = '\t'; break;
            case 'u': {
                unsigned cp = 0;
                if (c->end - c->p < 4 || !json_parse_hex4(c->p, &cp))
                    return false;
                c->p += 4;
                if (out && cap > 0) {
                    if (cp < 0x80 && w + 1 < cap) {
                        out[w++] = (char)cp;
                    } else if (cp < 0x800 && w + 2 < cap) {
                        out[w++] = (char)(0xC0 | (cp >> 6));
                        out[w++] = (char)(0x80 | (cp & 0x3F));
                    } else if (w + 3 < cap) {
                        out[w++] = (char)(0xE0 | (cp >> 12));
                        out[w++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        out[w++] = (char)(0x80 | (cp & 0x3F));
                    }
                }
                continue;
            }
            default:
                decoded = esc;
                break;
            }
            if (out && w + 1 < cap)
                out[w++] = decoded;
        } else {
            if (out && w + 1 < cap)
                out[w++] = (char)ch;
        }
    }
    return false;
}

static bool json_skip_value(JsonCursor *c, int depth)
{
    if (depth > 32)
        return false;
    json_skip_ws(c);
    if (c->p >= c->end)
        return false;

    char ch = *c->p;
    if (ch == '"')
        return json_read_string(c, nullptr, 0);
    if (ch == '{') {
        c->p++;
        json_skip_ws(c);
        if (c->p < c->end && *c->p == '}') {
            c->p++;
            return true;
        }
        while (c->p < c->end) {
            if (!json_read_string(c, nullptr, 0))
                return false;
            json_skip_ws(c);
            if (c->p >= c->end || *c->p != ':')
                return false;
            c->p++;
            if (!json_skip_value(c, depth + 1))
                return false;
            json_skip_ws(c);
            if (c->p >= c->end)
                return false;
            if (*c->p == ',') {
                c->p++;
                continue;
            }
            if (*c->p == '}') {
                c->p++;
                return true;
            }
            return false;
        }
        return false;
    }
    if (ch == '[') {
        c->p++;
        json_skip_ws(c);
        if (c->p < c->end && *c->p == ']') {
            c->p++;
            return true;
        }
        while (c->p < c->end) {
            if (!json_skip_value(c, depth + 1))
                return false;
            json_skip_ws(c);
            if (c->p >= c->end)
                return false;
            if (*c->p == ',') {
                c->p++;
                continue;
            }
            if (*c->p == ']') {
                c->p++;
                return true;
            }
            return false;
        }
        return false;
    }
    /* number, true, false, null */
    while (c->p < c->end && *c->p != ',' && *c->p != '}' && *c->p != ']' &&
           *c->p != ' ' && *c->p != '\t' && *c->p != '\r' && *c->p != '\n')
        c->p++;
    return true;
}

static bool parse_gogh_object(JsonCursor *c, GoghTheme *out, bool *valid)
{
    GoghTheme t = {};
    char author_fallback[128] = "";
    bool has_fg = false, has_bg = false, has_cursor = false;
    unsigned palette_mask = 0;

    *valid = false;
    json_skip_ws(c);
    if (c->p >= c->end || *c->p != '{')
        return false;
    c->p++;
    json_skip_ws(c);
    if (c->p < c->end && *c->p == '}') {
        c->p++;
        return true;
    }

    while (c->p < c->end) {
        char key[64];
        if (!json_read_string(c, key, sizeof key))
            return false;
        json_skip_ws(c);
        if (c->p >= c->end || *c->p != ':')
            return false;
        c->p++;
        json_skip_ws(c);

        if (c->p < c->end && *c->p == '"') {
            char val[256];
            if (!json_read_string(c, val, sizeof val))
                return false;
            if (strcmp(key, "name") == 0) {
                SDL_strlcpy(t.name, val, sizeof t.name);
            } else if (strcmp(key, "author_name") == 0) {
                SDL_strlcpy(t.author, val, sizeof t.author);
            } else if (strcmp(key, "author") == 0) {
                SDL_strlcpy(author_fallback, val, sizeof author_fallback);
            } else if (strcmp(key, "variant") == 0) {
                if (SDL_strcasecmp(val, "light") == 0)
                    SDL_strlcpy(t.variant, "light", sizeof t.variant);
                else if (SDL_strcasecmp(val, "dark") == 0)
                    SDL_strlcpy(t.variant, "dark", sizeof t.variant);
            } else if (strcmp(key, "foreground") == 0) {
                has_fg = colors_parse_hex(val, &t.foreground);
            } else if (strcmp(key, "background") == 0) {
                has_bg = colors_parse_hex(val, &t.background);
            } else if (strcmp(key, "cursor") == 0) {
                has_cursor = colors_parse_hex(val, &t.cursor);
            } else if (strncmp(key, "color_", 6) == 0 && strlen(key) == 8 &&
                       isdigit((unsigned char)key[6]) &&
                       isdigit((unsigned char)key[7])) {
                int idx = (key[6] - '0') * 10 + (key[7] - '0') - 1;
                if (idx >= 0 && idx < 16 &&
                    colors_parse_hex(val, &t.palette[idx])) {
                    palette_mask |= (1u << (unsigned)idx);
                }
            }
        } else {
            if (!json_skip_value(c, 0))
                return false;
        }

        json_skip_ws(c);
        if (c->p >= c->end)
            return false;
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            break;
        }
        return false;
    }

    if (!t.author[0] && author_fallback[0])
        SDL_strlcpy(t.author, author_fallback, sizeof t.author);
    if (!has_cursor && has_fg)
        t.cursor = t.foreground;
    if (!t.variant[0] && has_bg) {
        int lum = (int)t.background.r * 299 + (int)t.background.g * 587 +
                  (int)t.background.b * 114;
        SDL_strlcpy(t.variant, lum > 127500 ? "light" : "dark", sizeof t.variant);
    }

    if (t.name[0] && has_fg && has_bg && palette_mask == 0xFFFFu &&
        gogh_slugify(t.name, t.slug, sizeof t.slug)) {
        *out = t;
        *valid = true;
    }
    return true;
}

bool gogh_parse_catalog(const char *json, size_t length,
                        GoghTheme **out_themes, int *out_count,
                        char *error, size_t error_cap)
{
    JsonCursor c;
    GoghTheme *items = nullptr;
    int count = 0;
    int cap = 0;

    set_error(error, error_cap, "");
    if (!json || !out_themes || !out_count) {
        set_error(error, error_cap, "gogh: invalid arguments");
        return false;
    }
    *out_themes = nullptr;
    *out_count = 0;

    c.p = json;
    c.end = json + length;
    /* Skip optional UTF-8 BOM */
    if (length >= 3 && (unsigned char)c.p[0] == 0xEF &&
        (unsigned char)c.p[1] == 0xBB && (unsigned char)c.p[2] == 0xBF)
        c.p += 3;

    json_skip_ws(&c);
    if (c.p >= c.end || *c.p != '[') {
        set_error(error, error_cap, "gogh: expected JSON array");
        return false;
    }
    c.p++;
    json_skip_ws(&c);
    if (c.p < c.end && *c.p == ']') {
        return true;
    }

    while (c.p < c.end) {
        GoghTheme t = {};
        bool valid = false;

        if (!parse_gogh_object(&c, &t, &valid)) {
            free(items);
            set_error(error, error_cap, "gogh: malformed JSON theme entry");
            return false;
        }
        if (valid) {
            if (count >= cap) {
                int next_cap = cap ? cap * 2 : 64;
                GoghTheme *grown = (GoghTheme *)realloc(
                    items, (size_t)next_cap * sizeof(GoghTheme));
                if (!grown) {
                    free(items);
                    set_error(error, error_cap, "gogh: out of memory");
                    return false;
                }
                items = grown;
                cap = next_cap;
            }
            items[count++] = t;
        }

        json_skip_ws(&c);
        if (c.p >= c.end)
            break;
        if (*c.p == ',') {
            c.p++;
            continue;
        }
        if (*c.p == ']') {
            c.p++;
            break;
        }
        free(items);
        set_error(error, error_cap, "gogh: unexpected token in catalog");
        return false;
    }

    *out_themes = items;
    *out_count = count;
    return true;
}

/* ------------------------------------------------------------------------- */
/* TOML formatting & installation                                            */
/* ------------------------------------------------------------------------- */

static void escape_toml_str(const char *src, char *dst, size_t cap)
{
    size_t w = 0;
    if (!dst || cap == 0)
        return;
    for (const unsigned char *p = (const unsigned char *)(src ? src : "");
         *p && w + 2 < cap; p++) {
        if (*p == '\\' || *p == '"') {
            dst[w++] = '\\';
            dst[w++] = (char)*p;
        } else if (*p >= 0x20 && *p != 0x7f) {
            dst[w++] = (char)*p;
        }
    }
    dst[w] = '\0';
}

static ColorRgb blend_rgb(ColorRgb a, ColorRgb b, int b_pct)
{
    int a_pct = 100 - b_pct;
    return (ColorRgb){
        .r = (uint8_t)(((int)a.r * a_pct + (int)b.r * b_pct) / 100),
        .g = (uint8_t)(((int)a.g * a_pct + (int)b.g * b_pct) / 100),
        .b = (uint8_t)(((int)a.b * a_pct + (int)b.b * b_pct) / 100),
    };
}

bool gogh_format_toml(const GoghTheme *theme, char *out, size_t capacity)
{
    char esc_name[THEME_NAME_MAX * 2];
    char esc_author[256];
    char fg[16], bg[16], cur[16], acc[16], sfg[16], sbg[16];
    char pal[16][16];
    ColorRgb sel_bg;
    int n;

    if (!theme || !out || capacity == 0)
        return false;

    escape_toml_str(theme->name, esc_name, sizeof esc_name);
    escape_toml_str(theme->author[0] ? theme->author : "Gogh",
                    esc_author, sizeof esc_author);
    colors_format_hex(theme->foreground, fg, sizeof fg);
    colors_format_hex(theme->background, bg, sizeof bg);
    colors_format_hex(theme->cursor, cur, sizeof cur);
    colors_format_hex(theme->palette[4], acc, sizeof acc);
    colors_format_hex(theme->foreground, sfg, sizeof sfg);
    sel_bg = blend_rgb(theme->background, theme->foreground, 22);
    colors_format_hex(sel_bg, sbg, sizeof sbg);
    for (int i = 0; i < 16; i++)
        colors_format_hex(theme->palette[i], pal[i], sizeof pal[i]);

    n = snprintf(
        out, capacity,
        "# Installed from Gogh (https://github.com/Gogh-Co/Gogh)\n"
        "name = \"%s\"\n"
        "author = \"%s\"\n"
        "variant = \"%s\"\n"
        "\n"
        "[colors]\n"
        "foreground = \"%s\"\n"
        "background = \"%s\"\n"
        "cursor = \"%s\"\n"
        "accent = \"%s\"\n"
        "selection_foreground = \"%s\"\n"
        "selection_background = \"%s\"\n"
        "\n"
        "[colors.normal]\n"
        "black   = \"%s\"\n"
        "red     = \"%s\"\n"
        "green   = \"%s\"\n"
        "yellow  = \"%s\"\n"
        "blue    = \"%s\"\n"
        "magenta = \"%s\"\n"
        "cyan    = \"%s\"\n"
        "white   = \"%s\"\n"
        "\n"
        "[colors.bright]\n"
        "black   = \"%s\"\n"
        "red     = \"%s\"\n"
        "green   = \"%s\"\n"
        "yellow  = \"%s\"\n"
        "blue    = \"%s\"\n"
        "magenta = \"%s\"\n"
        "cyan    = \"%s\"\n"
        "white   = \"%s\"\n",
        esc_name, esc_author,
        strcmp(theme->variant, "light") == 0 ? "light" : "dark",
        fg, bg, cur, acc, sfg, sbg,
        pal[0], pal[1], pal[2], pal[3], pal[4], pal[5], pal[6], pal[7],
        pal[8], pal[9], pal[10], pal[11], pal[12], pal[13], pal[14], pal[15]);
    return n > 0 && (size_t)n < capacity;
}

bool gogh_install_theme(const GoghTheme *theme, const char *dir,
                        bool overwrite, char *out_path, size_t path_cap,
                        bool *out_skipped, char *error, size_t error_cap)
{
    char full[512];
    char toml[2048];
    SDL_PathInfo info;
    SDL_IOStream *stream;
    size_t len;
    int n;

    if (out_skipped)
        *out_skipped = false;
    set_error(error, error_cap, "");
    if (!theme || !dir || !dir[0] || !theme->slug[0]) {
        set_error(error, error_cap, "gogh: invalid theme or destination directory");
        return false;
    }

    SDL_CreateDirectory(dir);
#ifdef _WIN32
    n = snprintf(full, sizeof full, "%s\\%s.toml", dir, theme->slug);
#else
    n = snprintf(full, sizeof full, "%s/%s.toml", dir, theme->slug);
#endif
    if (n <= 0 || (size_t)n >= sizeof full) {
        set_error(error, error_cap, "gogh: destination path too long");
        return false;
    }
    if (out_path && path_cap > 0)
        SDL_strlcpy(out_path, full, path_cap);

    if (!overwrite && SDL_GetPathInfo(full, &info) &&
        info.type == SDL_PATHTYPE_FILE) {
        if (out_skipped)
            *out_skipped = true;
        return true;
    }

    if (!gogh_format_toml(theme, toml, sizeof toml)) {
        set_error(error, error_cap, "gogh: failed to format TOML");
        return false;
    }

    len = strlen(toml);
    stream = SDL_IOFromFile(full, "wb");
    if (!stream) {
        char msg[256];
        snprintf(msg, sizeof msg, "gogh: cannot write '%s'", full);
        set_error(error, error_cap, msg);
        return false;
    }
    if (SDL_WriteIO(stream, toml, len) != len || !SDL_CloseIO(stream)) {
        SDL_CloseIO(stream);
        set_error(error, error_cap, "gogh: write failed");
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* HTTP fetch via curl (with POSIX wget fallback)                            */
/* ------------------------------------------------------------------------- */

static bool run_fetch_tool(const char *const *argv,
                           char **out_buf, size_t *out_len)
{
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_Process *proc;
    SDL_IOStream *out_io;
    char *buf = nullptr;
    size_t len = 0;
    size_t cap = 65536;
    int exit_code = -1;

    if (!props)
        return false;
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER,
                           (void *)argv);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER,
                          SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER,
                          SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER,
                          SDL_PROCESS_STDIO_NULL);

    proc = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!proc)
        return false;

    out_io = SDL_GetProcessOutput(proc);
    buf = (char *)malloc(cap);
    if (!buf || !out_io) {
        free(buf);
        SDL_KillProcess(proc, true);
        SDL_WaitProcess(proc, true, &exit_code);
        SDL_DestroyProcess(proc);
        return false;
    }

    for (;;) {
        if (len + 4096 + 1 > cap) {
            size_t next_cap = cap * 2;
            if (next_cap > GOGH_MAX_CATALOG_BYTES + 1)
                next_cap = GOGH_MAX_CATALOG_BYTES + 1;
            if (next_cap <= cap) {
                free(buf);
                SDL_KillProcess(proc, true);
                SDL_WaitProcess(proc, true, &exit_code);
                SDL_DestroyProcess(proc);
                return false;
            }
            char *grown = (char *)realloc(buf, next_cap);
            if (!grown) {
                free(buf);
                SDL_KillProcess(proc, true);
                SDL_WaitProcess(proc, true, &exit_code);
                SDL_DestroyProcess(proc);
                return false;
            }
            buf = grown;
            cap = next_cap;
        }
        size_t got = SDL_ReadIO(out_io, buf + len, cap - len - 1);
        if (got == 0) {
            if (SDL_GetIOStatus(out_io) == SDL_IO_STATUS_NOT_READY) {
                SDL_Delay(5);
                continue;
            }
            break;
        }
        len += got;
    }
    buf[len] = '\0';
    SDL_WaitProcess(proc, true, &exit_code);
    SDL_DestroyProcess(proc);
    if (exit_code != 0 || len == 0) {
        free(buf);
        return false;
    }
    *out_buf = buf;
    *out_len = len;
    return true;
}

static bool fetch_catalog_json(const char *file_path, const char *url,
                               char **out_buf, size_t *out_len,
                               char *error, size_t error_cap)
{
    if (file_path && file_path[0]) {
        size_t sz = 0;
        char *raw = (char *)SDL_LoadFile(file_path, &sz);
        if (!raw) {
            char msg[256];
            snprintf(msg, sizeof msg, "cannot read catalog file '%s'", file_path);
            set_error(error, error_cap, msg);
            return false;
        }
        char *copy = (char *)malloc(sz + 1);
        if (!copy) {
            SDL_free(raw);
            set_error(error, error_cap, "out of memory");
            return false;
        }
        memcpy(copy, raw, sz);
        copy[sz] = '\0';
        SDL_free(raw);
        *out_buf = copy;
        *out_len = sz;
        return true;
    }

    if (!url || (strncmp(url, "https://", 8) != 0 &&
                 strncmp(url, "http://", 7) != 0)) {
        set_error(error, error_cap, "catalog URL must start with https:// or http://");
        return false;
    }

    {
        const char *curl_argv[] = {
#ifdef _WIN32
            "curl.exe",
#else
            "curl",
#endif
            "-fsSL", "--max-time", "30", "--", url, nullptr
        };
        if (run_fetch_tool(curl_argv, out_buf, out_len))
            return true;
    }
#ifndef _WIN32
    {
        const char *wget_argv[] = {
            "wget", "-qO-", "--timeout=30", "--", url, nullptr
        };
        if (run_fetch_tool(wget_argv, out_buf, out_len))
            return true;
    }
#endif
    set_error(error, error_cap,
              "failed to download Gogh catalog (ensure curl is installed and online)");
    return false;
}

/* ------------------------------------------------------------------------- */
/* Interactive & non-interactive CLI                                         */
/* ------------------------------------------------------------------------- */

static bool contains_ci(const char *haystack, const char *needle)
{
    if (!needle || !needle[0])
        return true;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen)
            return true;
    }
    return false;
}

static int find_gogh_theme(const GoghTheme *themes, int count, const char *query)
{
    char qslug[THEME_NAME_MAX] = "";
    bool has_slug = gogh_slugify(query, qslug, sizeof qslug);

    for (int i = 0; i < count; i++) {
        if (SDL_strcasecmp(themes[i].slug, query) == 0 ||
            SDL_strcasecmp(themes[i].name, query) == 0 ||
            (has_slug && strcmp(themes[i].slug, qslug) == 0))
            return i;
    }
    return -1;
}

static void print_swatch(const GoghTheme *t)
{
    static const int indices[6] = { 1, 2, 3, 4, 5, 6 };
    printf("\x1b[48;2;%u;%u;%um  ",
           (unsigned)t->background.r, (unsigned)t->background.g,
           (unsigned)t->background.b);
    for (int i = 0; i < 6; i++) {
        ColorRgb c = t->palette[indices[i]];
        printf("\x1b[48;2;%u;%u;%um  ", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
    }
    printf("\x1b[0m");
}

static void print_preview(const GoghTheme *t)
{
    printf("\n%s (%s, %s)\n", t->name, t->slug, t->variant);
    if (t->author[0])
        printf("Author: %s\n", t->author);
    printf("Normal: ");
    for (int i = 0; i < 8; i++) {
        ColorRgb c = t->palette[i];
        printf("\x1b[48;2;%u;%u;%um   \x1b[0m", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
    }
    printf("\nBright: ");
    for (int i = 8; i < 16; i++) {
        ColorRgb c = t->palette[i];
        printf("\x1b[48;2;%u;%u;%um   \x1b[0m", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
    }
    printf("\nSample: \x1b[48;2;%u;%u;%um\x1b[38;2;%u;%u;%um  The quick brown fox jumps over the lazy dog  \x1b[0m\n\n",
           (unsigned)t->background.r, (unsigned)t->background.g, (unsigned)t->background.b,
           (unsigned)t->foreground.r, (unsigned)t->foreground.g, (unsigned)t->foreground.b);
}

static int run_gogh_interactive(const GoghTheme *themes, int count,
                                const char *dest_dir, bool overwrite)
{
    int *filtered = (int *)malloc((size_t)(count > 0 ? count : 1) * sizeof(int));
    char filter[128] = "";
    char line[512];
    int installed = 0;
    int skipped = 0;

    if (!filtered)
        return 1;

    for (;;) {
        int fcount = 0;
        for (int i = 0; i < count; i++) {
            if (!filter[0] || contains_ci(themes[i].name, filter) ||
                contains_ci(themes[i].slug, filter))
                filtered[fcount++] = i;
        }

        printf("\nGogh themes (%d/%d)%s%s:\n", fcount, count,
               filter[0] ? " filter=" : "", filter);
        for (int i = 0; i < fcount; i++) {
            const GoghTheme *t = &themes[filtered[i]];
            printf("  %3d) ", i + 1);
            print_swatch(t);
            printf("  %-34s [%s]\n", t->name, t->variant);
        }

        printf("\nEnter numbers/ranges (e.g. 1 4 10-12), name, 'all', '/filter', 'p <N>' preview, or 'q': ");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin))
            break;

        /* Trim newline */
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                           line[len - 1] == ' ' || line[len - 1] == '\t'))
            line[--len] = '\0';
        char *s = line;
        while (*s == ' ' || *s == '\t')
            s++;

        if (!*s || SDL_strcasecmp(s, "q") == 0 || SDL_strcasecmp(s, "quit") == 0)
            break;

        if (*s == '/') {
            SDL_strlcpy(filter, s + 1, sizeof filter);
            continue;
        }
        if ((s[0] == 'p' || s[0] == 'P') && (s[1] == ' ' || s[1] == '\t')) {
            int n = atoi(s + 2);
            if (n >= 1 && n <= fcount)
                print_preview(&themes[filtered[n - 1]]);
            else
                printf("Invalid theme number.\n");
            continue;
        }
        if (SDL_strcasecmp(s, "all") == 0) {
            for (int i = 0; i < fcount; i++) {
                bool was_skipped = false;
                char err[256] = "";
                if (gogh_install_theme(&themes[filtered[i]], dest_dir, overwrite,
                                       nullptr, 0, &was_skipped, err, sizeof err)) {
                    if (was_skipped) skipped++;
                    else installed++;
                } else {
                    fprintf(stderr, "Error installing %s: %s\n",
                            themes[filtered[i]].name, err);
                }
            }
            printf("Installed %d, skipped %d (existing) in %s\n",
                   installed, skipped, dest_dir);
            break;
        }

        /* Try exact name/slug first */
        int exact = find_gogh_theme(themes, count, s);
        if (exact >= 0) {
            bool was_skipped = false;
            char path[512] = "", err[256] = "";
            if (gogh_install_theme(&themes[exact], dest_dir, overwrite,
                                   path, sizeof path, &was_skipped,
                                   err, sizeof err)) {
                if (was_skipped) {
                    skipped++;
                    printf("  skipped (exists): %s (%s)\n", themes[exact].name, path);
                } else {
                    installed++;
                    printf("  installed: %s -> %s\n", themes[exact].name, path);
                }
            } else {
                fprintf(stderr, "  error: %s\n", err);
            }
            continue;
        }

        /* Parse space/comma-separated numbers and N-M ranges */
        int batch_ok = 0;
        char *tok = s;
        while (*tok) {
            while (*tok == ' ' || *tok == '\t' || *tok == ',')
                tok++;
            if (!*tok)
                break;
            char *endp = tok;
            long a = strtol(tok, &endp, 10);
            long b = a;
            if (endp == tok) {
                while (*tok && *tok != ' ' && *tok != '\t' && *tok != ',')
                    tok++;
                continue;
            }
            if (*endp == '-') {
                char *endp2 = endp + 1;
                b = strtol(endp + 1, &endp2, 10);
                if (endp2 > endp + 1)
                    endp = endp2;
            }
            tok = endp;
            if (a > b) {
                long tmp = a; a = b; b = tmp;
            }
            for (long k = a; k <= b; k++) {
                if (k < 1 || k > fcount)
                    continue;
                const GoghTheme *t = &themes[filtered[k - 1]];
                bool was_skipped = false;
                char path[512] = "", err[256] = "";
                if (gogh_install_theme(t, dest_dir, overwrite, path, sizeof path,
                                       &was_skipped, err, sizeof err)) {
                    batch_ok++;
                    if (was_skipped) {
                        skipped++;
                        printf("  skipped (exists): %s\n", t->name);
                    } else {
                        installed++;
                        printf("  installed: %s -> %s\n", t->name, path);
                    }
                } else {
                    fprintf(stderr, "  error (%s): %s\n", t->name, err);
                }
            }
        }
        if (batch_ok == 0)
            printf("No matching themes for '%s'. Use /text to filter or 'q' to quit.\n", s);
    }

    free(filtered);
    printf("Done: %d installed, %d skipped in %s\n", installed, skipped, dest_dir);
    return 0;
}

static void print_themes_usage(void)
{
    printf(
        "Usage:\n"
        "  termica themes list\n"
        "  termica themes gogh [options] [theme-name ...]\n"
        "\n"
        "Gogh options:\n"
        "  -i, --interactive       Launch interactive picker (default when no names given)\n"
        "  -l, --list              List available Gogh themes (non-interactive)\n"
        "  --filter <text>         Filter listed themes by substring\n"
        "  --all                   Install all Gogh themes (non-interactive)\n"
        "  -f, --force             Overwrite existing theme files (default: skip)\n"
        "  --dir <path>            Destination directory (default: primary themes dir)\n"
        "  --file <path>           Load Gogh themes.json from a local file\n"
        "  --url <url>             Override Gogh catalog URL\n"
        "  -h, --help              Show this help\n");
}

static int run_themes_list(void)
{
    ThemeMeta *items = (ThemeMeta *)calloc((size_t)THEME_MAX_LIST, sizeof *items);
    if (!items)
        return 1;
    int count = theme_list(items, THEME_MAX_LIST);
    for (int i = 0; i < count; i++) {
        printf("%-32s  %-6s  %s\n", items[i].id, items[i].variant,
               items[i].source_path[0] ? items[i].source_path : "(built-in)");
    }
    free(items);
    return 0;
}

int theme_cli_main(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "-h") == 0 || strcmp(argv[2], "--help") == 0) {
        print_themes_usage();
        return 0;
    }
    if (strcmp(argv[2], "list") == 0)
        return run_themes_list();
    if (strcmp(argv[2], "gogh") != 0) {
        fprintf(stderr, "Unknown themes subcommand '%s'\n", argv[2]);
        print_themes_usage();
        return 2;
    }

    bool list_only = false;
    bool install_all = false;
    bool force_interactive = false;
    bool overwrite = false;
    const char *filter = "";
    const char *dest_dir_arg = nullptr;
    const char *file_path = nullptr;
    const char *url = GOGH_DEFAULT_URL;
    const char *targets[256];
    int target_count = 0;

    for (int i = 3; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_themes_usage();
            return 0;
        } else if (strcmp(a, "-l") == 0 || strcmp(a, "--list") == 0) {
            list_only = true;
        } else if (strcmp(a, "--all") == 0) {
            install_all = true;
        } else if (strcmp(a, "-i") == 0 || strcmp(a, "--interactive") == 0) {
            force_interactive = true;
        } else if (strcmp(a, "-f") == 0 || strcmp(a, "--force") == 0 ||
                   strcmp(a, "--overwrite") == 0) {
            overwrite = true;
        } else if (strcmp(a, "--filter") == 0 && i + 1 < argc) {
            filter = argv[++i];
        } else if (strcmp(a, "--dir") == 0 && i + 1 < argc) {
            dest_dir_arg = argv[++i];
        } else if (strcmp(a, "--file") == 0 && i + 1 < argc) {
            file_path = argv[++i];
        } else if (strcmp(a, "--url") == 0 && i + 1 < argc) {
            url = argv[++i];
        } else if (a[0] == '-') {
            fprintf(stderr, "Unknown option '%s'\n", a);
            return 2;
        } else if (target_count < 256) {
            targets[target_count++] = a;
        }
    }

    char dest_dir[512] = "";
    if (dest_dir_arg && dest_dir_arg[0]) {
        SDL_strlcpy(dest_dir, dest_dir_arg, sizeof dest_dir);
    } else {
        char dirs[THEME_MAX_DIRS][512];
        if (theme_search_dirs(dirs, THEME_MAX_DIRS) <= 0) {
            fprintf(stderr, "Cannot determine Termica themes directory.\n");
            return 1;
        }
        SDL_strlcpy(dest_dir, dirs[0], sizeof dest_dir);
    }

    char *json = nullptr;
    size_t json_len = 0;
    char err[256] = "";
    if (!fetch_catalog_json(file_path, url, &json, &json_len, err, sizeof err)) {
        fprintf(stderr, "gogh: %s\n", err);
        return 1;
    }

    GoghTheme *themes = nullptr;
    int count = 0;
    if (!gogh_parse_catalog(json, json_len, &themes, &count, err, sizeof err)) {
        free(json);
        fprintf(stderr, "gogh: %s\n", err);
        return 1;
    }
    free(json);

    if (list_only) {
        int shown = 0;
        for (int i = 0; i < count; i++) {
            if (!filter[0] || contains_ci(themes[i].name, filter) ||
                contains_ci(themes[i].slug, filter)) {
                printf("%-36s  %-5s  %s\n", themes[i].slug, themes[i].variant,
                       themes[i].name);
                shown++;
            }
        }
        fprintf(stderr, "Total: %d theme(s)\n", shown);
        free(themes);
        return 0;
    }

    if (force_interactive || (!install_all && target_count == 0)) {
        int rc = run_gogh_interactive(themes, count, dest_dir, overwrite);
        free(themes);
        return rc;
    }

    int installed = 0;
    int skipped = 0;
    int missing = 0;

    if (install_all) {
        for (int i = 0; i < count; i++) {
            bool was_skipped = false;
            if (gogh_install_theme(&themes[i], dest_dir, overwrite,
                                   nullptr, 0, &was_skipped, err, sizeof err)) {
                if (was_skipped) skipped++;
                else installed++;
            } else {
                fprintf(stderr, "Error installing %s: %s\n", themes[i].name, err);
                missing++;
            }
        }
    } else {
        for (int i = 0; i < target_count; i++) {
            int idx = find_gogh_theme(themes, count, targets[i]);
            if (idx < 0) {
                fprintf(stderr, "Gogh theme not found: '%s'\n", targets[i]);
                missing++;
                continue;
            }
            bool was_skipped = false;
            char path[512] = "";
            if (gogh_install_theme(&themes[idx], dest_dir, overwrite,
                                   path, sizeof path, &was_skipped,
                                   err, sizeof err)) {
                if (was_skipped) {
                    skipped++;
                    printf("skipped (exists): %s (%s)\n", themes[idx].slug, path);
                } else {
                    installed++;
                    printf("installed: %s -> %s\n", themes[idx].slug, path);
                }
            } else {
                fprintf(stderr, "Error installing %s: %s\n", themes[idx].name, err);
                missing++;
            }
        }
    }

    printf("Gogh: %d installed, %d skipped in %s\n", installed, skipped, dest_dir);
    free(themes);
    return missing > 0 ? 1 : 0;
}
