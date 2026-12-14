/*
 * termica - independently configured status bars. See statusbar.h.
 *
 * Initial loading uses the legacy tolerant parser. Live reload validates
 * recognized values transactionally, retaining the old bar on errors.
 */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "statusbar.h"

#include "settings.h"
#include "tomlc17.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <pwd.h>
#include <unistd.h>
#endif

#define STATUSBAR_FILE_NAME "statusbar.toml"
#define TOP_BAR_FILE_NAME "top_bar.toml"

/* Longest file we are willing to read. */
#ifndef STATUSBAR_MAX_BYTES
#define STATUSBAR_MAX_BYTES 65536
#endif

/* The spinner is fixed: these are the only frames it shows, and this is the
 * resting icon when the user has not set `[busy] idle`. U+F1807 is a
 * Material Design icon; it lives above U+FFFF so it is drawn uncached, and
 * Symbols Nerd Font Mono supplies it when the bar's face lacks it. */
static const char *const BUSY_FRAMES[] = {
    "\u280B", "\u2819", "\u2839", "\u2838", "\u283C",
    "\u2834", "\u2826", "\u2827", "\u2807", "\u280F"
};
#define BUSY_FRAME_COUNT ((int)(sizeof BUSY_FRAMES / sizeof BUSY_FRAMES[0]))
#define BUSY_IDLE_DEFAULT "󱠇"

/* The resting icon is a Material Design glyph, and Material ink sits in a
 * narrower box than the Font Awesome icons around it (the folder in
 * particular). Scaling it by the folder's ink width / this glyph's ink
 * width, 1039 / 832, makes the two read as the same size. */
#define BUSY_IDLE_SCALE 1.25f

/* ------------------------------------------------------------------------- */
/* Small shared text helpers                                                  */
/* ------------------------------------------------------------------------- */

static void buf_append(char *out, size_t cap, size_t *used, const char *text,
                       size_t length)
{
    if (!out || cap == 0 || *used >= cap)
        return;
    if (length > cap - 1 - *used)
        length = cap - 1 - *used;
    memcpy(out + *used, text, length);
    *used += length;
    out[*used] = '\0';
}

/* `-` and `_` are the same separator, and case does not matter. */
static void fold_key(const char *text, char *out, size_t capacity)
{
    size_t read = 0;
    size_t written = 0;

    if (capacity == 0)
        return;
    for (; text[read] && written + 1 < capacity; read++) {
        char c = text[read];

        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        if (c == '-' || c == '_')
            continue;
        out[written++] = c;
    }
    out[written] = '\0';
}

static bool key_is(const char *key, const char *name)
{
    char folded_key[64];
    char folded_name[64];

    fold_key(key, folded_key, sizeof folded_key);
    fold_key(name, folded_name, sizeof folded_name);
    return strcmp(folded_key, folded_name) == 0;
}

static bool number_value(toml_datum_t value, double *out)
{
    if (value.type == TOML_FP64) {
        *out = value.u.fp64;
        return true;
    }
    if (value.type == TOML_INT64) {
        *out = (double)value.u.int64;
        return true;
    }
    return false;
}

/* Copy a NUL-terminated string datum into a fixed field, rejecting
 * embedded NUL bytes and overlong values. */
static bool set_string(char *dst, size_t capacity, const char *src, int length)
{
    if (!dst || capacity == 0 || !src || length < 0)
        return false;
    if ((size_t)length >= capacity || memchr(src, '\0', (size_t)length))
        return false;
    memcpy(dst, src, (size_t)length);
    dst[length] = '\0';
    return true;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool parse_color(const char *text, SDL_Color *out)
{
    int r;
    int g;
    int b;

    if (!text || text[0] != '#' || strlen(text) < 7)
        return false;
    r = (hex_digit(text[1]) << 4) | hex_digit(text[2]);
    g = (hex_digit(text[3]) << 4) | hex_digit(text[4]);
    b = (hex_digit(text[5]) << 4) | hex_digit(text[6]);
    if (hex_digit(text[1]) < 0 || hex_digit(text[2]) < 0 ||
        hex_digit(text[3]) < 0 || hex_digit(text[4]) < 0 ||
        hex_digit(text[5]) < 0 || hex_digit(text[6]) < 0)
        return false;
    out->r = (Uint8)r;
    out->g = (Uint8)g;
    out->b = (Uint8)b;
    out->a = 255;
    return true;
}

bool statusbar_style_parse(const char *text, StatusbarStyle *out)
{
    const char *p = text ? text : "";
    bool any = false;

    memset(out, 0, sizeof *out);
    while (*p) {
        char token[64];
        size_t used = 0;

        while (*p == ' ')
            p++;
        if (!*p)
            break;
        while (*p && *p != ' ' && used + 1 < sizeof token)
            token[used++] = *p++;
        token[used] = '\0';

        if (strcmp(token, "bold") == 0) {
            out->bold = true;
            any = true;
        } else if (strcmp(token, "italic") == 0) {
            out->italic = true;
            any = true;
        } else if (strcmp(token, "underline") == 0) {
            out->underline = true;
            any = true;
        } else if (strcmp(token, "dim") == 0) {
            out->dim = true;
            any = true;
        } else if (strncmp(token, "fg:", 3) == 0) {
            if (parse_color(token + 3, &out->fg)) {
                out->has_fg = true;
                any = true;
            }
        } else if (strncmp(token, "bg:", 3) == 0) {
            if (parse_color(token + 3, &out->bg)) {
                out->has_bg = true;
                any = true;
            }
        }
    }
    return any;
}

/* ------------------------------------------------------------------------- */
/* Defaults                                                                   */
/* ------------------------------------------------------------------------- */

static void set_module_defaults(Statusbar *sb)
{
    StatusbarModule *m;
    int index;

    for (index = 0; index < STATUSBAR_MODULE_COUNT; index++) {
        m = &sb->modules[index];
        snprintf(m->format, sizeof m->format, "%s", "[$symbol$value]($style)");
        m->symbol[0] = '\0';
        m->style[0] = '\0';
        memset(&m->parsed_style, 0, sizeof m->parsed_style);
    }

    /* These defaults mirror the shipped statusbar.toml sample exactly, so
     * the bar looks the same with no config file at all. */

    m = &sb->modules[STATUSBAR_DIRECTORY];
    snprintf(m->format, sizeof m->format, "%s", "[$symbol $value]($style)");
    snprintf(m->symbol, sizeof m->symbol, "%s", "\uF07C");
    snprintf(m->style, sizeof m->style, "%s", "fg:#9ccfd8 bold");
    m->truncation_length = 1;
    snprintf(m->home_symbol, sizeof m->home_symbol, "%s", "\uF015");

    m = &sb->modules[STATUSBAR_GIT_BRANCH];
    snprintf(m->format, sizeof m->format, "%s", "[$symbol $value]($style)");
    snprintf(m->symbol, sizeof m->symbol, "%s", "\uE725");
    snprintf(m->style, sizeof m->style, "%s", "fg:#c4a7e7 bold");

    m = &sb->modules[STATUSBAR_GIT_STATUS];
    snprintf(m->format, sizeof m->format, "%s", "[$value]($style)");
    snprintf(m->style, sizeof m->style, "%s", "fg:#ebcb8b");
    snprintf(m->ahead, sizeof m->ahead, "%s", "\u21E1 ");
    snprintf(m->behind, sizeof m->behind, "%s", "\u21E3 ");
    snprintf(m->diverged, sizeof m->diverged, "%s", "\u21D5 ");
    snprintf(m->dirty, sizeof m->dirty, "%s", "\uF044 ");
    snprintf(m->clean, sizeof m->clean, "%s", "\u2713 ");
    snprintf(m->conflicted, sizeof m->conflicted, "%s", "= ");

    m = &sb->modules[STATUSBAR_CMD_STATUS];
    snprintf(m->format, sizeof m->format, "%s", "[$symbol]($style)");
    snprintf(m->style_success, sizeof m->style_success, "%s",
             "fg:#a3be8c");
    snprintf(m->style_failure, sizeof m->style_failure, "%s",
             "fg:#bf616a");
    snprintf(m->symbol_success, sizeof m->symbol_success, "%s", "\u2713");
    snprintf(m->symbol_failure, sizeof m->symbol_failure, "%s", "\u2717");

    m = &sb->modules[STATUSBAR_CMD_DURATION];
    snprintf(m->style, sizeof m->style, "%s", "fg:#ebcb8b");
    m->min_time_ms = 0;

    m = &sb->modules[STATUSBAR_TIME];
    snprintf(m->symbol, sizeof m->symbol, "%s", "\U000F0954 ");
    snprintf(m->style, sizeof m->style, "%s", "fg:#d8dee9");
    snprintf(m->time_format, sizeof m->time_format, "%s", "%H:%M");

    m = &sb->modules[STATUSBAR_BUSY];
    snprintf(m->style, sizeof m->style, "%s", "fg:#F54F2E");
    snprintf(m->format, sizeof m->format, "%s", "[$symbol]($style)");
    /* The frames and the resting icon are constants; an empty `idle` means
     * "use the fixed resting icon". Only `[busy] idle` overrides it. */
    m->idle[0] = '\0';

    m = &sb->modules[STATUSBAR_CAVA];
    snprintf(m->format, sizeof m->format, "%s", "[$value]($style)");
    snprintf(m->style, sizeof m->style, "%s", "fg:#88c0d0");
    m->bars = 12;
    m->framerate = 30;
    m->hide_when_silent = false;
    snprintf(m->bar_chars, sizeof m->bar_chars, "%s",
             "\u2581\u2582\u2583\u2584\u2585\u2586\u2587\u2588");
    m->bar_style = STATUSBAR_CAVA_GLYPHS;
    m->bar_width = 2;
    m->bar_gap = 3;
    m->bar_height = 0;
    m->cava_path[0] = '\0';

    m = &sb->modules[STATUSBAR_USER];
    snprintf(m->style, sizeof m->style, "%s", "fg:#9ccfd8");

    m = &sb->modules[STATUSBAR_HOSTNAME];
    snprintf(m->style, sizeof m->style, "%s", "fg:#c4a7e7");

    m = &sb->modules[STATUSBAR_RAM];
    snprintf(m->symbol, sizeof m->symbol, "%s", "RAM ");
    snprintf(m->style, sizeof m->style, "%s", "fg:#9ccfd8");

    m = &sb->modules[STATUSBAR_CPU];
    snprintf(m->symbol, sizeof m->symbol, "%s", "CPU ");
    snprintf(m->style, sizeof m->style, "%s", "fg:#ebcb8b");

    m = &sb->modules[STATUSBAR_DISK];
    snprintf(m->symbol, sizeof m->symbol, "%s", "Disk ");
    snprintf(m->style, sizeof m->style, "%s", "fg:#c4a7e7");
    m->path[0] = '\0';

    m = &sb->modules[STATUSBAR_COPILOT];
    snprintf(m->symbol, sizeof m->symbol, "%s", "Copilot ");
    snprintf(m->style, sizeof m->style, "%s", "fg:#9ece6a");
    snprintf(m->style_warning, sizeof m->style_warning, "%s", "fg:#e0af68");
    snprintf(m->style_critical, sizeof m->style_critical, "%s", "fg:#f7768e bold");
    m->warn_percent = 25;
    m->critical_percent = 10;
    m->path[0] = '\0';

    /* IP-101: the active pane's most urgent OSC 7501 record. */
    m = &sb->modules[STATUSBAR_PROGRAM_STATUS];
    snprintf(m->style, sizeof m->style, "%s", "fg:#9ccfd8");
    snprintf(m->style_warning, sizeof m->style_warning, "%s", "fg:#e0af68 bold");
    snprintf(m->style_critical, sizeof m->style_critical, "%s", "fg:#f7768e bold");
}

void statusbar_default(Statusbar *sb)
{
    memset(sb, 0, sizeof *sb);
    sb->font[0] = '\0';
    sb->point_size = 11.0f;
    snprintf(sb->format, sizeof sb->format, "%s", "$directory");
    snprintf(sb->center_format, sizeof sb->center_format, "%s",
             "$git_branch $git_status");
    snprintf(sb->right_format, sizeof sb->right_format, "%s",
             "$program_status $cmd_duration $cmd_status $time  $busy");
    set_module_defaults(sb);

    /* Resolve the style strings written above. */
    for (int index = 0; index < STATUSBAR_MODULE_COUNT; index++) {
        StatusbarModule *m = &sb->modules[index];

        statusbar_style_parse(m->style, &m->parsed_style);
    }
    statusbar_style_parse(sb->modules[STATUSBAR_CMD_STATUS].style_success,
                          &sb->modules[STATUSBAR_CMD_STATUS].parsed_success);
    statusbar_style_parse(sb->modules[STATUSBAR_CMD_STATUS].style_failure,
                          &sb->modules[STATUSBAR_CMD_STATUS].parsed_failure);
    statusbar_style_parse(sb->modules[STATUSBAR_COPILOT].style_warning,
                          &sb->modules[STATUSBAR_COPILOT].parsed_warning);
    statusbar_style_parse(sb->modules[STATUSBAR_COPILOT].style_critical,
                          &sb->modules[STATUSBAR_COPILOT].parsed_critical);
    statusbar_style_parse(sb->modules[STATUSBAR_PROGRAM_STATUS].style_warning,
                          &sb->modules[STATUSBAR_PROGRAM_STATUS].parsed_warning);
    statusbar_style_parse(sb->modules[STATUSBAR_PROGRAM_STATUS].style_critical,
                          &sb->modules[STATUSBAR_PROGRAM_STATUS].parsed_critical);
}

/* ------------------------------------------------------------------------- */
/* Parsing                                                                    */
/* ------------------------------------------------------------------------- */

static bool apply_font(Statusbar *sb, toml_datum_t table)
{
    bool changed = false;
    int index;

    for (index = 0; index < table.u.tab.size; index++) {
        const char *key = table.u.tab.key[index];
        toml_datum_t value = table.u.tab.value[index];

        if ((key_is(key, "face") || key_is(key, "path")) &&
            value.type == TOML_STRING) {
            if (set_string(sb->font, sizeof sb->font, value.u.str.ptr,
                           value.u.str.len))
                changed = true;
        } else if (key_is(key, "size")) {
            double number;

            if (number_value(value, &number) && isfinite(number) &&
                number >= 9.0 && number <= 200.0) {
                sb->point_size = (float)number;
                changed = true;
            }
        }
    }
    return changed;
}

static int module_id(const char *name)
{
    if (key_is(name, "directory"))
        return STATUSBAR_DIRECTORY;
    if (key_is(name, "git_branch"))
        return STATUSBAR_GIT_BRANCH;
    if (key_is(name, "git_status"))
        return STATUSBAR_GIT_STATUS;
    if (key_is(name, "cmd_status"))
        return STATUSBAR_CMD_STATUS;
    if (key_is(name, "cmd_duration"))
        return STATUSBAR_CMD_DURATION;
    if (key_is(name, "time"))
        return STATUSBAR_TIME;
    if (key_is(name, "busy"))
        return STATUSBAR_BUSY;
    if (key_is(name, "cava"))
        return STATUSBAR_CAVA;
    if (key_is(name, "user"))
        return STATUSBAR_USER;
    if (key_is(name, "hostname"))
        return STATUSBAR_HOSTNAME;
    if (key_is(name, "ram"))
        return STATUSBAR_RAM;
    if (key_is(name, "cpu"))
        return STATUSBAR_CPU;
    if (key_is(name, "disk"))
        return STATUSBAR_DISK;
    if (key_is(name, "copilot"))
        return STATUSBAR_COPILOT;
    if (key_is(name, "program_status"))
        return STATUSBAR_PROGRAM_STATUS;
    return -1;
}

static bool apply_module(Statusbar *sb, int id, toml_datum_t table)
{
    StatusbarModule *m = &sb->modules[id];
    bool changed = false;
    int index;

    for (index = 0; index < table.u.tab.size; index++) {
        const char *key = table.u.tab.key[index];
        toml_datum_t value = table.u.tab.value[index];

        if (key_is(key, "format") && value.type == TOML_STRING) {
            if (set_string(m->format, sizeof m->format, value.u.str.ptr,
                           value.u.str.len))
                changed = true;
        } else if (key_is(key, "symbol") && value.type == TOML_STRING &&
                   id != STATUSBAR_BUSY) {
            /* [busy] symbol is fixed; only idle is configurable there. */
            if (set_string(m->symbol, sizeof m->symbol, value.u.str.ptr,
                           value.u.str.len))
                changed = true;
        } else if (key_is(key, "style") && value.type == TOML_STRING) {
            if (set_string(m->style, sizeof m->style, value.u.str.ptr,
                           value.u.str.len)) {
                statusbar_style_parse(m->style, &m->parsed_style);
                changed = true;
            }
        } else if ((id == STATUSBAR_RAM || id == STATUSBAR_DISK ||
                    id == STATUSBAR_COPILOT) &&
                   key_is(key, "display") && value.type == TOML_STRING) {
            if (key_is(value.u.str.ptr, "both")) {
                m->display = STATUSBAR_DISPLAY_BOTH;
                changed = true;
            } else if (key_is(value.u.str.ptr, "percent") ||
                       key_is(value.u.str.ptr, "percentage")) {
                m->display = STATUSBAR_DISPLAY_PERCENT;
                changed = true;
            } else if (key_is(value.u.str.ptr, "quantity") ||
                       key_is(value.u.str.ptr, "quantities")) {
                m->display = STATUSBAR_DISPLAY_QUANTITY;
                changed = true;
            }
        } else if ((id == STATUSBAR_DISK || id == STATUSBAR_COPILOT) &&
                   key_is(key, "path") && value.type == TOML_STRING) {
            if (set_string(m->path, sizeof m->path, value.u.str.ptr,
                           value.u.str.len))
                changed = true;
        } else if (id == STATUSBAR_COPILOT || id == STATUSBAR_PROGRAM_STATUS) {
            if (key_is(key, "style_warning") && value.type == TOML_STRING) {
                if (set_string(m->style_warning, sizeof m->style_warning,
                               value.u.str.ptr, value.u.str.len)) {
                    statusbar_style_parse(m->style_warning, &m->parsed_warning);
                    changed = true;
                }
            } else if (key_is(key, "style_critical") && value.type == TOML_STRING) {
                if (set_string(m->style_critical, sizeof m->style_critical,
                               value.u.str.ptr, value.u.str.len)) {
                    statusbar_style_parse(m->style_critical, &m->parsed_critical);
                    changed = true;
                }
            } else if (key_is(key, "warn_percent")) {
                double number;
                if (number_value(value, &number) && isfinite(number) &&
                    number >= 0.0 && number <= 100.0) {
                    m->warn_percent = (int)number;
                    changed = true;
                }
            } else if (key_is(key, "critical_percent")) {
                double number;
                if (number_value(value, &number) && isfinite(number) &&
                    number >= 0.0 && number <= 100.0) {
                    m->critical_percent = (int)number;
                    changed = true;
                }
            }
        } else if (id == STATUSBAR_DIRECTORY &&
                   key_is(key, "truncation_length")) {
            double number;

            if (number_value(value, &number) && isfinite(number) &&
                number >= 0.0 && number <= 64.0) {
                m->truncation_length = (int)number;
                changed = true;
            }
        } else if (id == STATUSBAR_DIRECTORY &&
                   key_is(key, "home_symbol") && value.type == TOML_STRING) {
            if (set_string(m->home_symbol, sizeof m->home_symbol,
                           value.u.str.ptr, value.u.str.len))
                changed = true;
        } else if (id == STATUSBAR_GIT_STATUS && value.type == TOML_STRING) {
            const char *keys[] = { "ahead", "behind", "diverged", "dirty",
                                   "clean", "conflicted" };
            char *dst[] = { m->ahead, m->behind, m->diverged, m->dirty,
                            m->clean, m->conflicted };
            size_t cap[] = { sizeof m->ahead, sizeof m->behind,
                             sizeof m->diverged, sizeof m->dirty,
                             sizeof m->clean, sizeof m->conflicted };
            int k;

            for (k = 0; k < 6; k++) {
                if (key_is(key, keys[k])) {
                    if (set_string(dst[k], cap[k], value.u.str.ptr,
                                   value.u.str.len))
                        changed = true;
                    break;
                }
            }
        } else if (id == STATUSBAR_CMD_STATUS) {
            if (key_is(key, "style_success") && value.type == TOML_STRING) {
                if (set_string(m->style_success, sizeof m->style_success,
                               value.u.str.ptr, value.u.str.len)) {
                    statusbar_style_parse(m->style_success,
                                          &m->parsed_success);
                    changed = true;
                }
            } else if (key_is(key, "style_failure") &&
                       value.type == TOML_STRING) {
                if (set_string(m->style_failure, sizeof m->style_failure,
                               value.u.str.ptr, value.u.str.len)) {
                    statusbar_style_parse(m->style_failure,
                                          &m->parsed_failure);
                    changed = true;
                }
            } else if (key_is(key, "symbol_success") &&
                       value.type == TOML_STRING) {
                if (set_string(m->symbol_success, sizeof m->symbol_success,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            } else if (key_is(key, "symbol_failure") &&
                       value.type == TOML_STRING) {
                if (set_string(m->symbol_failure, sizeof m->symbol_failure,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            }
        } else if (id == STATUSBAR_CMD_DURATION &&
                   key_is(key, "min_time")) {
            double number;

            if (number_value(value, &number) && isfinite(number) &&
                number >= 0.0 && number <= 3600000.0) {
                m->min_time_ms = (int)number;
                changed = true;
            }
        } else if (id == STATUSBAR_TIME &&
                   key_is(key, "time_format") && value.type == TOML_STRING) {
            if (set_string(m->time_format, sizeof m->time_format,
                           value.u.str.ptr, value.u.str.len))
                changed = true;
        } else if (id == STATUSBAR_BUSY &&
                   key_is(key, "idle") && value.type == TOML_STRING) {
            if (set_string(m->idle, sizeof m->idle, value.u.str.ptr,
                           value.u.str.len))
                changed = true;
        } else if (id == STATUSBAR_CAVA) {
            if (key_is(key, "bars")) {
                double number;

                if (number_value(value, &number) && isfinite(number) &&
                    number >= 2.0 && number <= 64.0) {
                    m->bars = (int)number;
                    changed = true;
                }
            } else if (key_is(key, "framerate")) {
                double number;

                if (number_value(value, &number) && isfinite(number) &&
                    number >= 5.0 && number <= 120.0) {
                    m->framerate = (int)number;
                    changed = true;
                }
            } else if (key_is(key, "hide_when_silent") &&
                       value.type == TOML_BOOLEAN) {
                m->hide_when_silent = value.u.boolean;
                changed = true;
            } else if (key_is(key, "bar_chars") &&
                       value.type == TOML_STRING && value.u.str.len > 0) {
                if (set_string(m->bar_chars, sizeof m->bar_chars,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            } else if (key_is(key, "bar_style") &&
                       value.type == TOML_STRING) {
                if (value.u.str.len == 6 &&
                    strncmp(value.u.str.ptr, "glyphs", 6) == 0) {
                    m->bar_style = STATUSBAR_CAVA_GLYPHS;
                    changed = true;
                } else if (value.u.str.len == 4 &&
                           strncmp(value.u.str.ptr, "bars", 4) == 0) {
                    m->bar_style = STATUSBAR_CAVA_BARS;
                    changed = true;
                } else if (value.u.str.len == 8 &&
                           strncmp(value.u.str.ptr, "centered", 8) == 0) {
                    m->bar_style = STATUSBAR_CAVA_CENTERED;
                    changed = true;
                }
            } else if (key_is(key, "bar_width")) {
                double number;

                if (number_value(value, &number) && isfinite(number) &&
                    number >= 1.0 && number <= 16.0) {
                    m->bar_width = (int)number;
                    changed = true;
                }
            } else if (key_is(key, "bar_gap")) {
                double number;

                if (number_value(value, &number) && isfinite(number) &&
                    number >= 0.0 && number <= 16.0) {
                    m->bar_gap = (int)number;
                    changed = true;
                }
            } else if (key_is(key, "bar_height")) {
                double number;

                if (number_value(value, &number) && isfinite(number) &&
                    number >= 0.0 && number <= (double)STATUSBAR_HEIGHT_MAX) {
                    m->bar_height = (int)number;
                    changed = true;
                }
            } else if (key_is(key, "cava_path") &&
                       value.type == TOML_STRING) {
                if (set_string(m->cava_path, sizeof m->cava_path,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            }
        }
    }
    return changed;
}

static int clamp_bar_height(int64_t value)
{
    if (value < 0)
        return -1;
    if (value > STATUSBAR_HEIGHT_MAX)
        return STATUSBAR_HEIGHT_MAX;
    return (int)value;
}

static int clamp_image_width(int64_t value)
{
    if (value < 0)
        return -1;
    if (value > STATUSBAR_IMAGE_WIDTH_MAX)
        return STATUSBAR_IMAGE_WIDTH_MAX;
    return (int)value;
}

static int find_or_add_image(Statusbar *sb, const char *name)
{
    int i;

    if (!sb || !name || !name[0])
        return -1;
    for (i = 0; i < sb->image_count; i++) {
        if (key_is(sb->images[i].name, name))
            return i;
    }
    if (sb->image_count >= STATUSBAR_MAX_IMAGES)
        return -1;
    i = sb->image_count++;
    memset(&sb->images[i], 0, sizeof sb->images[i]);
    SDL_strlcpy(sb->images[i].name, name, sizeof sb->images[i].name);
    return i;
}

static bool apply_image_entry(Statusbar *sb, const char *img_name,
                              toml_datum_t table)
{
    int idx;
    int i;
    bool changed = false;

    if (table.type != TOML_TABLE)
        return false;
    idx = find_or_add_image(sb, img_name);
    if (idx < 0)
        return false;
    for (i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        toml_datum_t value = table.u.tab.value[i];
        StatusbarImage *img = &sb->images[idx];

        if (key_is(key, "path") && value.type == TOML_STRING) {
            if (set_string(img->path, sizeof img->path,
                           value.u.str.ptr, value.u.str.len))
                changed = true;
        } else if (key_is(key, "height") && value.type == TOML_INT64) {
            int clamped = clamp_bar_height(value.u.int64);
            if (clamped >= 0) {
                img->height = clamped;
                changed = true;
            }
        } else if (key_is(key, "width") && value.type == TOML_INT64) {
            int clamped = clamp_image_width(value.u.int64);
            if (clamped >= 0) {
                img->width = clamped;
                changed = true;
            }
        } else if (key_is(key, "scale_mode") && value.type == TOML_STRING) {
            if (key_is(value.u.s, "linear")) {
                img->scale_mode = STATUSBAR_SCALE_LINEAR;
                changed = true;
            } else if (key_is(value.u.s, "nearest")) {
                img->scale_mode = STATUSBAR_SCALE_NEAREST;
                changed = true;
            }
        }
    }
    return changed;
}

static bool apply_images(Statusbar *sb, toml_datum_t table)
{
    int i;
    bool changed = false;

    if (table.type != TOML_TABLE)
        return false;
    for (i = 0; i < table.u.tab.size; i++) {
        if (apply_image_entry(sb, table.u.tab.key[i], table.u.tab.value[i]))
            changed = true;
    }
    return changed;
}
static void init_custom_module_defaults(StatusbarCustomModule *cm,
                                        const char *name)
{
    memset(cm, 0, sizeof *cm);
    if (name)
        SDL_strlcpy(cm->name, name, sizeof cm->name);
    snprintf(cm->format, sizeof cm->format, "%s", "[$symbol$value]($style)");
    snprintf(cm->style_warning, sizeof cm->style_warning, "%s", "fg:#e0af68");
    snprintf(cm->style_critical, sizeof cm->style_critical, "%s", "fg:#f7768e bold");
    statusbar_style_parse(cm->style_warning, &cm->parsed_warning);
    statusbar_style_parse(cm->style_critical, &cm->parsed_critical);
    cm->display = STATUSBAR_DISPLAY_BOTH;
}

static int find_or_add_custom(Statusbar *sb, const char *name)
{
    int i;

    if (!sb || !name || !name[0])
        return -1;
    for (i = 0; i < sb->custom_count; i++) {
        if (key_is(sb->custom[i].name, name))
            return i;
    }
    if (sb->custom_count >= STATUSBAR_MAX_CUSTOM)
        return -1;
    i = sb->custom_count++;
    init_custom_module_defaults(&sb->custom[i], name);
    return i;
}

bool statusbar_seed_custom(Statusbar *sb, const StatusbarCustomModule *defaults)
{
    int idx;

    if (!sb || !defaults || !defaults->name[0])
        return false;
    idx = find_or_add_custom(sb, defaults->name);
    if (idx < 0)
        return false;
    sb->custom[idx] = *defaults;
    statusbar_style_parse(sb->custom[idx].style, &sb->custom[idx].parsed_style);
    statusbar_style_parse(sb->custom[idx].style_warning,
                          &sb->custom[idx].parsed_warning);
    statusbar_style_parse(sb->custom[idx].style_critical,
                          &sb->custom[idx].parsed_critical);
    return true;
}

static bool apply_custom_entry(Statusbar *sb, const char *mod_name,
                               toml_datum_t table)
{
    int idx;
    int i;
    bool changed = false;

    if (table.type != TOML_TABLE)
        return false;
    idx = find_or_add_custom(sb, mod_name);
    if (idx < 0)
        return false;
    for (i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        toml_datum_t value = table.u.tab.value[i];
        StatusbarCustomModule *cm = &sb->custom[idx];

        if (key_is(key, "format") && value.type == TOML_STRING) {
            if (set_string(cm->format, sizeof cm->format,
                           value.u.str.ptr, value.u.str.len))
                changed = true;
        } else if (key_is(key, "symbol") && value.type == TOML_STRING) {
            if (set_string(cm->symbol, sizeof cm->symbol,
                           value.u.str.ptr, value.u.str.len))
                changed = true;
        } else if (key_is(key, "style") && value.type == TOML_STRING) {
            if (set_string(cm->style, sizeof cm->style,
                           value.u.str.ptr, value.u.str.len)) {
                statusbar_style_parse(cm->style, &cm->parsed_style);
                changed = true;
            }
        } else if (key_is(key, "style_warning") && value.type == TOML_STRING) {
            if (set_string(cm->style_warning, sizeof cm->style_warning,
                           value.u.str.ptr, value.u.str.len)) {
                statusbar_style_parse(cm->style_warning, &cm->parsed_warning);
                changed = true;
            }
        } else if (key_is(key, "style_critical") && value.type == TOML_STRING) {
            if (set_string(cm->style_critical, sizeof cm->style_critical,
                           value.u.str.ptr, value.u.str.len)) {
                statusbar_style_parse(cm->style_critical, &cm->parsed_critical);
                changed = true;
            }
        } else if (key_is(key, "display") && value.type == TOML_STRING) {
            if (key_is(value.u.str.ptr, "both")) {
                cm->display = STATUSBAR_DISPLAY_BOTH;
                changed = true;
            } else if (key_is(value.u.str.ptr, "percent") ||
                       key_is(value.u.str.ptr, "percentage")) {
                cm->display = STATUSBAR_DISPLAY_PERCENT;
                changed = true;
            } else if (key_is(value.u.str.ptr, "quantity") ||
                       key_is(value.u.str.ptr, "quantities")) {
                cm->display = STATUSBAR_DISPLAY_QUANTITY;
                changed = true;
            }
        }
    }
    return changed;
}

static bool apply_customs(Statusbar *sb, toml_datum_t table)
{
    int i;
    bool changed = false;

    if (table.type != TOML_TABLE)
        return false;
    for (i = 0; i < table.u.tab.size; i++) {
        if (apply_custom_entry(sb, table.u.tab.key[i], table.u.tab.value[i]))
            changed = true;
    }
    return changed;
}


static bool apply_table(Statusbar *sb, const char *name, toml_datum_t table)
{
    int id;

    if (table.type != TOML_TABLE)
        return false;
    if (key_is(name, "font"))
        return apply_font(sb, table);
    if (key_is(name, "image"))
        return apply_images(sb, table);
    if (key_is(name, "custom"))
        return apply_customs(sb, table);
    id = module_id(name);
    if (id >= 0)
        return apply_module(sb, id, table);
    return false;
}

static bool parse_toml(Statusbar *sb, const char *text, size_t length,
                       char *error, size_t error_capacity)
{
    toml_result_t document;
    bool changed = false;
    int index;

    if (error && error_capacity)
        error[0] = '\0';
    if (!sb || !text || length > (size_t)INT_MAX)
        return false;

    document = toml_parse(text, (int)length);
    if (!document.ok) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "%s", document.errmsg);
        toml_free(document);
        return false;
    }
    if (document.toptab.type == TOML_TABLE) {
        for (index = 0; index < document.toptab.u.tab.size; index++) {
            const char *key = document.toptab.u.tab.key[index];
            toml_datum_t value = document.toptab.u.tab.value[index];

            if (key_is(key, "format") && value.type == TOML_STRING) {
                if (set_string(sb->format, sizeof sb->format,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            } else if (key_is(key, "center_format") &&
                       value.type == TOML_STRING) {
                if (set_string(sb->center_format, sizeof sb->center_format,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            } else if (key_is(key, "right_format") &&
                       value.type == TOML_STRING) {
                if (set_string(sb->right_format, sizeof sb->right_format,
                               value.u.str.ptr, value.u.str.len))
                    changed = true;
            } else if (key_is(key, "height") && value.type == TOML_INT64) {
                int clamped = clamp_bar_height(value.u.int64);
                if (clamped >= 0) {
                    sb->height = clamped;
                    changed = true;
                }
            } else if (apply_table(sb, key, value)) {
                changed = true;
            }
        }
    }
    toml_free(document);
    return changed;
}

bool statusbar_parse_toml(Statusbar *sb, const char *text, size_t length)
{
    return parse_toml(sb, text, length, NULL, 0);
}

static bool statusbar_known_key(int id, const char *key)
{
    if (key_is(key, "format") || key_is(key, "style")) return true;
    if (key_is(key, "symbol")) return id != STATUSBAR_BUSY;
    if (id == STATUSBAR_DIRECTORY)
        return key_is(key, "truncation_length") || key_is(key, "home_symbol");
    if (id == STATUSBAR_GIT_STATUS)
        return key_is(key, "ahead") || key_is(key, "behind") ||
               key_is(key, "diverged") || key_is(key, "dirty") ||
               key_is(key, "clean") || key_is(key, "conflicted");
    if (id == STATUSBAR_CMD_STATUS)
        return key_is(key, "style_success") || key_is(key, "style_failure") ||
               key_is(key, "symbol_success") || key_is(key, "symbol_failure");
    if (id == STATUSBAR_CMD_DURATION) return key_is(key, "min_time");
    if (id == STATUSBAR_TIME) return key_is(key, "time_format");
    if (id == STATUSBAR_BUSY) return key_is(key, "idle");
    if (id == STATUSBAR_RAM) return key_is(key, "display");
    if (id == STATUSBAR_DISK) return key_is(key, "path") || key_is(key, "display");
    if (id == STATUSBAR_COPILOT)
        return key_is(key, "path") || key_is(key, "display") ||
               key_is(key, "style_warning") || key_is(key, "style_critical") ||
               key_is(key, "warn_percent") || key_is(key, "critical_percent");
    if (id == STATUSBAR_PROGRAM_STATUS)
        return key_is(key, "style_warning") || key_is(key, "style_critical");
    if (id == STATUSBAR_CAVA)
        return key_is(key, "bars") || key_is(key, "framerate") ||
               key_is(key, "hide_when_silent") || key_is(key, "bar_chars") ||
               key_is(key, "bar_style") || key_is(key, "bar_width") ||
               key_is(key, "bar_gap") || key_is(key, "bar_height") ||
               key_is(key, "cava_path");
    return false;
}

static bool valid_style(const char *text)
{
    const char *p = text;
    while (*p) {
        char token[64];
        size_t n = 0;
        StatusbarStyle style;
        while (*p == ' ') p++;
        if (!*p) break;
        while (*p && *p != ' ') {
            if (n + 1 >= sizeof token) return false;
            token[n++] = *p++;
        }
        token[n] = '\0';
        if (!statusbar_style_parse(token, &style)) return false;
    }
    return true;
}

bool statusbar_overlay_toml(Statusbar *sb, const char *text, size_t length,
                            char *error, size_t error_capacity)
{
    toml_result_t document;
    Statusbar candidate;
    int i, j;
    if (error && error_capacity) error[0] = '\0';
    if (!sb || !text || length > STATUSBAR_MAX_BYTES) {
        if (error && error_capacity) snprintf(error, error_capacity, "invalid or oversized statusbar settings");
        return false;
    }
    document = toml_parse(text, (int)length);
    if (!document.ok) {
        if (error && error_capacity) snprintf(error, error_capacity, "%s", document.errmsg);
        toml_free(document);
        return false;
    }
    candidate = *sb;
    for (i = 0; i < document.toptab.u.tab.size; i++) {
        const char *name = document.toptab.u.tab.key[i];
        toml_datum_t value = document.toptab.u.tab.value[i];
        int id = module_id(name);
        bool font = key_is(name, "font");
        char *dst = NULL;
        size_t cap = 0;
        if (key_is(name, "format")) { dst = candidate.format; cap = sizeof candidate.format; }
        else if (key_is(name, "center_format")) { dst = candidate.center_format; cap = sizeof candidate.center_format; }
        else if (key_is(name, "right_format")) { dst = candidate.right_format; cap = sizeof candidate.right_format; }
        if (dst) {
            if (value.type != TOML_STRING || !set_string(dst, cap, value.u.str.ptr, value.u.str.len))
                goto invalid;
        } else if (key_is(name, "height")) {
            int clamped;
            if (value.type != TOML_INT64)
                goto invalid;
            clamped = clamp_bar_height(value.u.int64);
            if (clamped < 0)
                goto invalid;
            candidate.height = clamped;
        } else if (key_is(name, "image")) {
            int k;
            if (value.type != TOML_TABLE)
                goto invalid;
            for (k = 0; k < value.u.tab.size; k++) {
                const char *img_name = value.u.tab.key[k];
                toml_datum_t img_tab = value.u.tab.value[k];
                if (img_tab.type != TOML_TABLE ||
                    find_or_add_image(&candidate, img_name) < 0) {
                    if (error && error_capacity)
                        snprintf(error, error_capacity, "invalid image.%s", img_name);
                    toml_free(document);
                    return false;
                }
                for (j = 0; j < img_tab.u.tab.size; j++) {
                    const char *key = img_tab.u.tab.key[j];
                    toml_datum_t one = img_tab;
                    bool known = key_is(key, "path") || key_is(key, "height") ||
                                 key_is(key, "width") || key_is(key, "scale_mode");
                    if (!known) continue;
                    one.u.tab.size = 1;
                    one.u.tab.key = &img_tab.u.tab.key[j];
                    one.u.tab.value = &img_tab.u.tab.value[j];
                    if (!apply_image_entry(&candidate, img_name, one)) {
                        if (error && error_capacity)
                            snprintf(error, error_capacity, "invalid image.%s.%s",
                                     img_name, key);
                        toml_free(document);
                        return false;
                    }
                }
            }
        } else if (key_is(name, "custom")) {
            int k;
            if (value.type != TOML_TABLE)
                goto invalid;
            for (k = 0; k < value.u.tab.size; k++) {
                const char *mod_name = value.u.tab.key[k];
                toml_datum_t mod_tab = value.u.tab.value[k];
                if (mod_tab.type != TOML_TABLE ||
                    find_or_add_custom(&candidate, mod_name) < 0) {
                    if (error && error_capacity)
                        snprintf(error, error_capacity, "invalid custom.%s", mod_name);
                    toml_free(document);
                    return false;
                }
                for (j = 0; j < mod_tab.u.tab.size; j++) {
                    const char *key = mod_tab.u.tab.key[j];
                    toml_datum_t one = mod_tab;
                    bool is_style = key_is(key, "style") ||
                                    key_is(key, "style_warning") ||
                                    key_is(key, "style_critical");
                    bool known = key_is(key, "format") || key_is(key, "symbol") ||
                                 is_style || key_is(key, "display");
                    if (!known) continue;
                    one.u.tab.size = 1;
                    one.u.tab.key = &mod_tab.u.tab.key[j];
                    one.u.tab.value = &mod_tab.u.tab.value[j];
                    if (!apply_custom_entry(&candidate, mod_name, one) ||
                        (is_style && !valid_style(mod_tab.u.tab.value[j].u.s))) {
                        if (error && error_capacity)
                            snprintf(error, error_capacity, "invalid custom.%s.%s",
                                     mod_name, key);
                        toml_free(document);
                        return false;
                    }
                }
            }
        } else if (font || id >= 0) {
            if (value.type != TOML_TABLE) goto invalid;
            for (j = 0; j < value.u.tab.size; j++) {
                const char *key = value.u.tab.key[j];
                toml_datum_t one = value;
                bool known = font ? (key_is(key, "face") || key_is(key, "path") ||
                                     key_is(key, "size")) : statusbar_known_key(id, key);
                if (!known) continue;
                one.u.tab.size = 1;
                one.u.tab.key = &value.u.tab.key[j];
                one.u.tab.value = &value.u.tab.value[j];
                if (!apply_table(&candidate, name, one) ||
                    ((!font && (key_is(key, "style") || key_is(key, "style_success") ||
                                 key_is(key, "style_failure") ||
                                 key_is(key, "style_warning") ||
                                 key_is(key, "style_critical"))) &&
                     !valid_style(value.u.tab.value[j].u.s))) {
                    if (error && error_capacity) snprintf(error, error_capacity, "invalid %s.%s", name, key);
                    toml_free(document);
                    return false;
                }
            }
        }
        continue;
invalid:
        if (error && error_capacity) snprintf(error, error_capacity, "invalid %s", name);
        toml_free(document);
        return false;
    }
    toml_free(document);
    *sb = candidate;
    return true;
}

bool statusbar_reload_text(Statusbar *sb, const char *text, size_t length,
                           bool *changed, char *error, size_t error_capacity)
{
    Statusbar candidate;
    if (changed) *changed = false;
    if (!sb) {
        if (error && error_capacity) snprintf(error, error_capacity, "invalid statusbar settings");
        return false;
    }
    statusbar_default(&candidate);
    if (!statusbar_overlay_toml(&candidate, text, length, error, error_capacity))
        return false;
    if (changed) *changed = memcmp(sb, &candidate, sizeof candidate) != 0;
    *sb = candidate;
    return true;
}

static bool bar_reload(const char *name, Statusbar *sb, bool *changed,
                       char *error, size_t error_capacity)
{
    char path[512];
    char *text;
    size_t length;
    bool ok;
    if (changed) *changed = false;
    if (!sb) {
        if (error && error_capacity) snprintf(error, error_capacity, "invalid %s settings", name);
        return false;
    }
    if (!config_path(name, path, sizeof path) || !(text = SDL_LoadFile(path, &length))) {
        if (error && error_capacity) snprintf(error, error_capacity, "cannot read %s", name);
        return false;
    }
    if (length > STATUSBAR_MAX_BYTES) {
        SDL_free(text);
        if (error && error_capacity) snprintf(error, error_capacity, "%s: file is too large", name);
        return false;
    }
    ok = statusbar_reload_text(sb, text, length, changed, error, error_capacity);
    SDL_free(text);
    return ok;
}

bool statusbar_reload(Statusbar *sb, bool *changed,
                      char *error, size_t error_capacity)
{
    return bar_reload(STATUSBAR_FILE_NAME, sb, changed, error, error_capacity);
}

bool top_bar_reload(Statusbar *sb, bool *changed,
                    char *error, size_t error_capacity)
{
    return bar_reload(TOP_BAR_FILE_NAME, sb, changed, error, error_capacity);
}

/* ------------------------------------------------------------------------- */
/* Formatting                                                                 */
/* ------------------------------------------------------------------------- */

static void escape_toml_string(const char *text, char *out, size_t capacity)
{
    size_t used = 0;

    if (capacity == 0)
        return;
    out[0] = '\0';
    while (*text) {
        unsigned char c = (unsigned char)*text++;
        const char *piece = NULL;
        char escape[8];
        char one[2];

        switch (c) {
        case '\\': piece = "\\\\"; break;
        case '"':  piece = "\\\""; break;
        case '\b': piece = "\\b"; break;
        case '\t': piece = "\\t"; break;
        case '\n': piece = "\\n"; break;
        case '\f': piece = "\\f"; break;
        case '\r': piece = "\\r"; break;
        default:
            if (c < 0x20 || c == 0x7f) {
                snprintf(escape, sizeof escape, "\\u%04X", (unsigned)c);
                piece = escape;
            }
            break;
        }
        if (!piece) {
            one[0] = (char)c;
            one[1] = '\0';
            piece = one;
        }
        buf_append(out, capacity, &used, piece, strlen(piece));
    }
}

static void format_float(double value, char *out, size_t capacity)
{
    size_t length;

    if (capacity == 0)
        return;
    snprintf(out, capacity, "%g", value);
    length = strlen(out);
    if (strchr(out, '.') || strchr(out, 'e') || strchr(out, 'E'))
        return;
    if (length + 2 >= capacity)
        return;
    out[length++] = '.';
    out[length++] = '0';
    out[length] = '\0';
}

static void append_kv_string(char *out, size_t cap, size_t *used,
                             const char *key, const char *value)
{
    char escaped[1024];
    char line[1100];

    escape_toml_string(value, escaped, sizeof escaped);
    snprintf(line, sizeof line, "%s = \"%s\"\n", key, escaped);
    buf_append(out, cap, used, line, strlen(line));
}

static void append_kv_int(char *out, size_t cap, size_t *used,
                          const char *key, int value)
{
    char line[64];

    snprintf(line, sizeof line, "%s = %d\n", key, value);
    buf_append(out, cap, used, line, strlen(line));
}

static void append_module_table(char *out, size_t cap, size_t *used,
                                const char *name, const StatusbarModule *m,
                                bool with_symbol)
{
    char line[256];

    snprintf(line, sizeof line, "\n[%s]\n", name);
    buf_append(out, cap, used, line, strlen(line));
    append_kv_string(out, cap, used, "format", m->format);
    if (with_symbol)
        append_kv_string(out, cap, used, "symbol", m->symbol);
    append_kv_string(out, cap, used, "style", m->style);
}

void statusbar_format(const Statusbar *sb, char *out, size_t capacity)
{
    const StatusbarModule *m;
    char size[32];
    size_t used = 0;

    if (!out || capacity == 0)
        return;
    out[0] = '\0';
    if (!sb)
        return;

    format_float((double)sb->point_size, size, sizeof size);

    buf_append(out, capacity, &used, "# termica status bar\n",
               sizeof "# termica status bar\n" - 1);

    {
        char escaped[1024];
        char line[1100];

        escape_toml_string(sb->format, escaped, sizeof escaped);
        snprintf(line, sizeof line, "\nformat = \"%s\"\n", escaped);
        buf_append(out, capacity, &used, line, strlen(line));
        if (sb->center_format[0]) {
            char center[1024];

            escape_toml_string(sb->center_format, center, sizeof center);
            snprintf(line, sizeof line, "center_format = \"%s\"\n", center);
            buf_append(out, capacity, &used, line, strlen(line));
        }
        if (sb->right_format[0]) {
            char right[1024];

            escape_toml_string(sb->right_format, right, sizeof right);
            snprintf(line, sizeof line, "right_format = \"%s\"\n", right);
            buf_append(out, capacity, &used, line, strlen(line));
        }
        if (sb->height > 0)
            append_kv_int(out, capacity, &used, "height", sb->height);
    }

    {
        char escaped[1024];
        char line[1100];

        escape_toml_string(sb->font, escaped, sizeof escaped);
        snprintf(line, sizeof line, "\n[font]\nface = \"%s\"\nsize = %s\n",
                 escaped, size);
        buf_append(out, capacity, &used, line, strlen(line));
    }

    m = &sb->modules[STATUSBAR_DIRECTORY];
    append_module_table(out, capacity, &used, "directory", m, true);
    append_kv_int(out, capacity, &used, "truncation_length",
                  m->truncation_length);
    append_kv_string(out, capacity, &used, "home_symbol", m->home_symbol);

    append_module_table(out, capacity, &used, "git_branch",
                        &sb->modules[STATUSBAR_GIT_BRANCH], true);

    m = &sb->modules[STATUSBAR_GIT_STATUS];
    append_module_table(out, capacity, &used, "git_status", m, true);
    append_kv_string(out, capacity, &used, "ahead", m->ahead);
    append_kv_string(out, capacity, &used, "behind", m->behind);
    append_kv_string(out, capacity, &used, "diverged", m->diverged);
    append_kv_string(out, capacity, &used, "dirty", m->dirty);
    append_kv_string(out, capacity, &used, "clean", m->clean);
    append_kv_string(out, capacity, &used, "conflicted", m->conflicted);

    m = &sb->modules[STATUSBAR_CMD_STATUS];
    append_module_table(out, capacity, &used, "cmd_status", m, true);
    append_kv_string(out, capacity, &used, "style_success", m->style_success);
    append_kv_string(out, capacity, &used, "style_failure", m->style_failure);
    append_kv_string(out, capacity, &used, "symbol_success", m->symbol_success);
    append_kv_string(out, capacity, &used, "symbol_failure", m->symbol_failure);

    m = &sb->modules[STATUSBAR_CMD_DURATION];
    append_module_table(out, capacity, &used, "cmd_duration", m, true);
    append_kv_int(out, capacity, &used, "min_time", m->min_time_ms);

    m = &sb->modules[STATUSBAR_TIME];
    append_module_table(out, capacity, &used, "time", m, true);
    append_kv_string(out, capacity, &used, "time_format", m->time_format);

    /* The spinner frames and the resting icon are constants; the only thing
     * written here is an `idle` override, and only when the user set one. */
    m = &sb->modules[STATUSBAR_BUSY];
    append_module_table(out, capacity, &used, "busy", m, false);
    if (m->idle[0])
        append_kv_string(out, capacity, &used, "idle", m->idle);

    m = &sb->modules[STATUSBAR_CAVA];
    append_module_table(out, capacity, &used, "cava", m, true);
    append_kv_int(out, capacity, &used, "bars", m->bars);
    append_kv_int(out, capacity, &used, "framerate", m->framerate);
    {
        const char *b = m->hide_when_silent
                            ? "hide_when_silent = true\n"
                            : "hide_when_silent = false\n";
        buf_append(out, capacity, &used, b, strlen(b));
    }
    append_kv_string(out, capacity, &used, "bar_chars", m->bar_chars);
    {
        static const char *const cava_style_names[] = {
            "glyphs", "bars", "centered"
        };
        int si = (int)m->bar_style;
        if (si < 0 || si > 2)
            si = 0;
        append_kv_string(out, capacity, &used, "bar_style",
                         cava_style_names[si]);
    }
    append_kv_int(out, capacity, &used, "bar_width", m->bar_width);
    append_kv_int(out, capacity, &used, "bar_gap", m->bar_gap);
    append_kv_int(out, capacity, &used, "bar_height", m->bar_height);
    if (m->cava_path[0])
        append_kv_string(out, capacity, &used, "cava_path", m->cava_path);

    append_module_table(out, capacity, &used, "user",
                        &sb->modules[STATUSBAR_USER], true);
    append_module_table(out, capacity, &used, "hostname",
                        &sb->modules[STATUSBAR_HOSTNAME], true);
    static const char *const display_names[] = { "both", "percent", "quantity" };
    append_module_table(out, capacity, &used, "ram",
                        &sb->modules[STATUSBAR_RAM], true);
    append_kv_string(out, capacity, &used, "display",
                     display_names[sb->modules[STATUSBAR_RAM].display]);
    append_module_table(out, capacity, &used, "cpu",
                        &sb->modules[STATUSBAR_CPU], true);
    append_module_table(out, capacity, &used, "disk",
                        &sb->modules[STATUSBAR_DISK], true);
    append_kv_string(out, capacity, &used, "path",
                     sb->modules[STATUSBAR_DISK].path);
    append_kv_string(out, capacity, &used, "display",
                     display_names[sb->modules[STATUSBAR_DISK].display]);
    append_module_table(out, capacity, &used, "copilot",
                        &sb->modules[STATUSBAR_COPILOT], true);
    append_kv_string(out, capacity, &used, "display",
                     display_names[sb->modules[STATUSBAR_COPILOT].display]);
    append_kv_string(out, capacity, &used, "style_warning",
                     sb->modules[STATUSBAR_COPILOT].style_warning);
    append_kv_string(out, capacity, &used, "style_critical",
                     sb->modules[STATUSBAR_COPILOT].style_critical);
    append_kv_int(out, capacity, &used, "warn_percent",
                  sb->modules[STATUSBAR_COPILOT].warn_percent);
    append_kv_int(out, capacity, &used, "critical_percent",
                  sb->modules[STATUSBAR_COPILOT].critical_percent);
    append_kv_string(out, capacity, &used, "path",
                     sb->modules[STATUSBAR_COPILOT].path);
    append_module_table(out, capacity, &used, "program_status",
                        &sb->modules[STATUSBAR_PROGRAM_STATUS], true);
    append_kv_string(out, capacity, &used, "style_warning",
                     sb->modules[STATUSBAR_PROGRAM_STATUS].style_warning);
    append_kv_string(out, capacity, &used, "style_critical",
                     sb->modules[STATUSBAR_PROGRAM_STATUS].style_critical);
    {
        int idx;
        for (idx = 0; idx < sb->image_count; idx++) {
            const StatusbarImage *img = &sb->images[idx];
            char header[128];

            snprintf(header, sizeof header, "\n[image.%s]\n", img->name);
            buf_append(out, capacity, &used, header, strlen(header));
            append_kv_string(out, capacity, &used, "path", img->path);
            if (img->height > 0)
                append_kv_int(out, capacity, &used, "height", img->height);
            if (img->width > 0)
                append_kv_int(out, capacity, &used, "width", img->width);
            append_kv_string(out, capacity, &used, "scale_mode",
                             img->scale_mode == STATUSBAR_SCALE_NEAREST
                                 ? "nearest" : "linear");
        }
    }
    {
        int idx;
        for (idx = 0; idx < sb->custom_count; idx++) {
            const StatusbarCustomModule *cm = &sb->custom[idx];
            char header[128];

            snprintf(header, sizeof header, "\n[custom.%s]\n", cm->name);
            buf_append(out, capacity, &used, header, strlen(header));
            append_kv_string(out, capacity, &used, "format", cm->format);
            append_kv_string(out, capacity, &used, "symbol", cm->symbol);
            append_kv_string(out, capacity, &used, "style", cm->style);
            append_kv_string(out, capacity, &used, "style_warning",
                             cm->style_warning);
            append_kv_string(out, capacity, &used, "style_critical",
                             cm->style_critical);
            append_kv_string(out, capacity, &used, "display",
                             display_names[cm->display]);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Loading                                                                    */
/* ------------------------------------------------------------------------- */

bool statusbar_path(char *out, size_t capacity)
{
    return config_path(STATUSBAR_FILE_NAME, out, capacity);
}

bool top_bar_path(char *out, size_t capacity)
{
    return config_path(TOP_BAR_FILE_NAME, out, capacity);
}

static bool bar_load(const char *name, Statusbar *sb)
{
    char path[512];
    char error[200];
    SDL_PathInfo info;
    char *contents;
    size_t length = 0;
    bool parsed;

    if (!sb)
        return false;
    statusbar_default(sb);
    if (!config_path(name, path, sizeof path))
        return false;

    config_create_directory(path);
    if (!SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE)
        return false;
    contents = (char *)SDL_LoadFile(path, &length);
    if (!contents)
        return false;
    if (length > STATUSBAR_MAX_BYTES) {
        SDL_free(contents);
        fprintf(stderr, "%s: %s: file is too large\n", name, path);
        return false;
    }

    parsed = parse_toml(sb, contents, length, error, sizeof error);
    SDL_free(contents);
    if (error[0])
        fprintf(stderr, "%s: %s: %s\n", name, path, error);
    return parsed;
}

bool statusbar_load(Statusbar *sb)
{
    return bar_load(STATUSBAR_FILE_NAME, sb);
}

bool top_bar_load(Statusbar *sb)
{
    return bar_load(TOP_BAR_FILE_NAME, sb);
}

void statusbar_identity(char *user, size_t user_capacity,
                        char *hostname, size_t hostname_capacity)
{
    if (user_capacity)
        user[0] = '\0';
    if (hostname_capacity)
        hostname[0] = '\0';
#ifdef _WIN32
    {
        wchar_t name[257];
        DWORD length = (DWORD)(sizeof name / sizeof name[0]);
        if (user_capacity && GetUserNameW(name, &length)) {
            int bytes = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0,
                                            NULL, NULL);
            if (bytes > 0 && (size_t)bytes <= user_capacity)
                WideCharToMultiByte(CP_UTF8, 0, name, -1, user, bytes, NULL, NULL);
        }
        length = (DWORD)(sizeof name / sizeof name[0]);
        if (hostname_capacity &&
            GetComputerNameExW(ComputerNameDnsHostname, name, &length)) {
            int bytes = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0,
                                            NULL, NULL);
            if (bytes > 0 && (size_t)bytes <= hostname_capacity)
                WideCharToMultiByte(CP_UTF8, 0, name, -1, hostname, bytes,
                                    NULL, NULL);
        }
    }
#else
    if (user_capacity) {
        struct passwd account;
        struct passwd *found = NULL;
        long suggested = sysconf(_SC_GETPW_R_SIZE_MAX);
        size_t size = suggested > 0 ? (size_t)suggested : 16384;
        char *scratch = NULL;
        int result;
        do {
            char *next = realloc(scratch, size);
            if (!next) {
                free(scratch);
                scratch = NULL;
                break;
            }
            scratch = next;
            result = getpwuid_r(geteuid(), &account, scratch, size, &found);
            if (result == 0 && found && strlen(found->pw_name) < user_capacity)
                SDL_strlcpy(user, found->pw_name, user_capacity);
            size *= 2;
        } while (result == ERANGE);
        free(scratch);
    }
    if (hostname_capacity) {
        char name[256];
        if (gethostname(name, sizeof name) == 0 &&
            memchr(name, '\0', sizeof name) && strlen(name) < hostname_capacity)
            SDL_strlcpy(hostname, name, hostname_capacity);
    }
#endif
}


/* ------------------------------------------------------------------------- */
/* Pure helpers                                                               */
/* ------------------------------------------------------------------------- */

/* Windows path matching is case-insensitive; POSIX paths are not. */
static char canon_home_char(char c)
{
#ifdef _WIN32
    if (c == '/')
        c = '\\';
    if (c >= 'A' && c <= 'Z')
        c = (char)(c + 32);
#endif
    return c;
}

static bool path_separator(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

void statusbar_shorten_path(const Statusbar *sb, const char *path, char *out,
                            size_t capacity)
{
    const StatusbarModule *dir = sb ? &sb->modules[STATUSBAR_DIRECTORY] : NULL;
    const char *home_symbol = dir ? dir->home_symbol : "";
    const char *home = NULL;
    int trunc = dir ? dir->truncation_length : 0;
    const char *comp_start[64];
    const char *comp_end[64];
    int ncomp = 0;
    int first_out = 0;   /* components covered by home_symbol */
    size_t used = 0;
    const char *p;
    int i;

    if (!out || capacity == 0)
        return;
    out[0] = '\0';
    if (!path || !path[0])
        return;

    /* Split components using the platform's path separators. The result
     * retains the path's own separators and drops a trailing separator. */
    for (p = path; *p && ncomp < 64; ) {
        const char *start;

        while (path_separator(*p))
            p++;
        if (!*p)
            break;
        start = p;
        while (*p && !path_separator(*p))
            p++;
        comp_start[ncomp] = start;
        comp_end[ncomp] = p;
        ncomp++;
    }
    if (ncomp == 0) {
        buf_append(out, capacity, &used, path, strlen(path));   /* a bare root */
        return;
    }

    /* Replace the leading home components using native case rules. */
#ifdef _WIN32
    home = SDL_getenv("USERPROFILE");
    if (!home || !home[0])
#endif
        home = SDL_getenv("HOME");
    if (home && home[0] && home_symbol[0]) {
        const char *hc[64];
        int hl[64];
        int hn = 0;
        int matched = 1;

        for (p = home; *p && hn < 64; ) {
            const char *start;

            while (path_separator(*p))
                p++;
            if (!*p)
                break;
            start = p;
            while (*p && !path_separator(*p))
                p++;
            hc[hn] = start;
            hl[hn] = (int)(p - start);
            hn++;
        }
        if (hn > 0 && hn <= ncomp) {
            for (i = 0; i < hn && matched; i++) {
                int j;

                if (comp_end[i] - comp_start[i] != hl[i]) {
                    matched = 0;
                    break;
                }
                for (j = 0; j < hl[i]; j++) {
                    if (canon_home_char(comp_start[i][j]) !=
                        canon_home_char(hc[i][j])) {
                        matched = 0;
                        break;
                    }
                }
            }
            if (matched) {
                first_out = hn;
                buf_append(out, capacity, &used, home_symbol,
                           strlen(home_symbol));
            }
        }
    }

    /* Keep the last `trunc` of the remaining components (all when 0). */
    {
        int keep_from = first_out;
        int remaining = ncomp - first_out;

        if (trunc > 0 && remaining > trunc)
            keep_from = ncomp - trunc;

        if (keep_from < ncomp) {
            const char *begin = comp_start[keep_from];
            size_t length;

            /* Rejoin the home symbol with the separator following it. */
            if (first_out > 0 && begin > path && path_separator(begin[-1]))
                begin--;
#ifndef _WIN32
            else if (first_out == 0 && keep_from == 0 && path[0] == '/')
                begin = path;
#endif
            length = (size_t)(comp_end[ncomp - 1] - begin);
            buf_append(out, capacity, &used, begin, length);
        }
    }
}

void statusbar_format_duration(uint64_t ms, char *out, size_t capacity)
{
    if (!out || capacity == 0)
        return;
    out[0] = '\0';
    if (ms < 1000)
        snprintf(out, capacity, "%llums", (unsigned long long)ms);
    else if (ms < 60000)
        snprintf(out, capacity, "%llus", (unsigned long long)(ms / 1000));
    else
        snprintf(out, capacity, "%llum %llus",
                 (unsigned long long)(ms / 60000),
                 (unsigned long long)((ms % 60000) / 1000));
}

bool statusbar_format_time(const char *format, char *out, size_t capacity)
{
    time_t now;
    struct tm local;

    if (!out || capacity == 0)
        return false;
    out[0] = '\0';
    if (!format || !format[0])
        return false;

    now = time(NULL);
#ifdef _WIN32
    if (localtime_s(&local, &now) != 0)
        return false;
#else
    if (!localtime_r(&now, &local))
        return false;
#endif
    return strftime(out, capacity, format, &local) > 0;
}

static void append_field(char *out, size_t cap, size_t *used,
                         const char *glyph, int count)
{
    char text[64];

    if (!glyph || count <= 0)
        return;
    if (count == 1)
        snprintf(text, sizeof text, "%s", glyph);
    else
        snprintf(text, sizeof text, "%s%d", glyph, count);
    buf_append(out, cap, used, text, strlen(text));
}

void statusbar_git_status_text(const Statusbar *sb, int ahead, int behind,
                               int dirty, int conflicted, bool clean,
                               char *out, size_t capacity)
{
    const StatusbarModule *m = &sb->modules[STATUSBAR_GIT_STATUS];
    size_t used = 0;

    if (!out || capacity == 0)
        return;
    out[0] = '\0';

    if (ahead > 0 && behind > 0) {
        append_field(out, capacity, &used, m->diverged, 1);
    } else {
        append_field(out, capacity, &used, m->ahead, ahead);
        append_field(out, capacity, &used, m->behind, behind);
    }
    append_field(out, capacity, &used, m->conflicted, conflicted);
    append_field(out, capacity, &used, m->dirty, dirty);
    if (used == 0 && clean)
        append_field(out, capacity, &used, m->clean, 1);
}

static void usage_bytes(char *out, size_t capacity, uint64_t bytes)
{
    static const char *const units[] = { "B", "KB", "MB", "GB", "TB", "PB", "EB" };
    double amount = (double)bytes;
    size_t unit = 0;

    while (unit + 1 < sizeof units / sizeof units[0] && amount >= 1000.0) {
        amount /= 1000.0;
        unit++;
    }
    /* Keep rounding from displaying 1000.0 of a smaller unit. */
    if (unit && unit + 1 < sizeof units / sizeof units[0] && amount >= 999.95) {
        amount /= 1000.0;
        unit++;
    }
    snprintf(out, capacity, unit ? "%.1f %s" : "%.0f %s", amount, units[unit]);
}

void statusbar_usage(StatusbarUsage *out, uint64_t used, uint64_t total,
                     uint64_t available)
{
    memset(out, 0, sizeof *out);
    if (!total || used > total || available > total)
        return;
    usage_bytes(out->used, sizeof out->used, used);
    usage_bytes(out->total, sizeof out->total, total);
    usage_bytes(out->free, sizeof out->free, available);
    snprintf(out->percentage, sizeof out->percentage, "%.1f%%",
             100.0 * (double)used / (double)total);
    snprintf(out->quantity, sizeof out->quantity, "%s/%s",
             out->used, out->total);
    snprintf(out->value, sizeof out->value, "%s/%s (%s)",
             out->used, out->total, out->percentage);
}

void statusbar_cpu_usage(StatusbarUsage *out, double percent)
{
    memset(out, 0, sizeof *out);
    if (!isfinite(percent) || percent < 0.0 || percent > 100.0)
        return;
    snprintf(out->percentage, sizeof out->percentage, "%.1f%%", percent);
    snprintf(out->value, sizeof out->value, "%s", out->percentage);
}

int statusbar_busy_frames(char frames[][8], int max_frames)
{
    int count = 0;
    int index;

    if (!frames || max_frames <= 0)
        return 0;
    for (index = 0; index < BUSY_FRAME_COUNT && count < max_frames; index++) {
        snprintf(frames[count], 8, "%s", BUSY_FRAMES[index]);
        count++;
    }
    return count;
}

const char *statusbar_busy_idle_default(void)
{
    return BUSY_IDLE_DEFAULT;
}

float statusbar_busy_idle_scale(void)
{
    return BUSY_IDLE_SCALE;
}

static bool format_contains_module(const char *fmt, StatusbarModuleId id)
{
    const char *p = fmt ? fmt : "";

    while (*p) {
        if (*p == '$') {
            char name[32];
            size_t n = 0;
            const char *q = p + 1;

            while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                   (*q >= '0' && *q <= '9') || *q == '_') {
                if (n + 1 < sizeof name)
                    name[n++] = *q;
                q++;
            }
            name[n] = '\0';
            if (n > 0 && module_id(name) == (int)id)
                return true;
            p = q;
        } else {
            p++;
        }
    }
    return false;
}

bool statusbar_uses_module(const Statusbar *sb, StatusbarModuleId id)
{
    if (!sb || id < 0 || id >= STATUSBAR_MODULE_COUNT)
        return false;
    return format_contains_module(sb->format, id) ||
           format_contains_module(sb->center_format, id) ||
           format_contains_module(sb->right_format, id);
}
static bool format_contains_custom(const char *fmt, const char *target)
{
    const char *p = fmt ? fmt : "";

    while (*p) {
        if (*p == '$') {
            char name[32];
            size_t n = 0;
            const char *q = p + 1;

            while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                   (*q >= '0' && *q <= '9') || *q == '_') {
                if (n + 1 < sizeof name)
                    name[n++] = *q;
                q++;
            }
            name[n] = '\0';
            if (key_is(name, "custom") && *q == '.') {
                char mod_name[64];
                size_t m = 0;

                q++;
                while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                       (*q >= '0' && *q <= '9') || *q == '_' || *q == '-') {
                    if (m + 1 < sizeof mod_name)
                        mod_name[m++] = *q;
                    q++;
                }
                mod_name[m] = '\0';
                if (m > 0 && key_is(mod_name, target))
                    return true;
            }
            p = q;
        } else {
            p++;
        }
    }
    return false;
}

bool statusbar_uses_custom(const Statusbar *sb, const char *name)
{
    if (!sb || !name || !name[0])
        return false;
    return format_contains_custom(sb->format, name) ||
           format_contains_custom(sb->center_format, name) ||
           format_contains_custom(sb->right_format, name);
}


static int cava_extract_glyphs(const Statusbar *sb, char glyphs[32][8])
{
    const char *src = (sb && sb->modules[STATUSBAR_CAVA].bar_chars[0])
                          ? sb->modules[STATUSBAR_CAVA].bar_chars
                          : "\u2581\u2582\u2583\u2584\u2585\u2586\u2587\u2588";
    const char *p = src;
    int count = 0;

    while (*p && count < 32) {
        Uint32 cp = SDL_StepUTF8(&p, NULL);
        char *end;

        if (!cp)
            break;
        end = SDL_UCS4ToUTF8(cp, glyphs[count]);
        *end = '\0';
        count++;
    }
    if (count < 2) {
        static const char *const fallback[2] = { "\u2581", "\u2588" };
        snprintf(glyphs[0], 8, "%s", fallback[0]);
        snprintf(glyphs[1], 8, "%s", fallback[1]);
        return 2;
    }
    return count;
}

int statusbar_cava_glyph_count(const Statusbar *sb)
{
    char glyphs[32][8];
    return cava_extract_glyphs(sb, glyphs);
}

int statusbar_cava_max_level(const Statusbar *sb)
{
    if (sb && sb->modules[STATUSBAR_CAVA].bar_style != STATUSBAR_CAVA_GLYPHS)
        return 100;
    return statusbar_cava_glyph_count(sb) - 1;
}

void statusbar_cava_format_bars(const Statusbar *sb,
                                const uint8_t *levels, int count,
                                char *out, size_t capacity)
{
    char glyphs[32][8];
    int glyph_count;
    size_t used = 0;
    int i;

    if (!out || capacity == 0)
        return;
    out[0] = '\0';
    if (!levels || count <= 0)
        return;

    glyph_count = cava_extract_glyphs(sb, glyphs);
    for (i = 0; i < count; i++) {
        int idx = (int)levels[i];
        size_t len;

        if (idx < 0)
            idx = 0;
        if (idx >= glyph_count)
            idx = glyph_count - 1;
        len = strlen(glyphs[idx]);
        if (used + len >= capacity)
            break;
        memcpy(out + used, glyphs[idx], len);
        used += len;
    }
    out[used] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Rendering                                                                  */
/* ------------------------------------------------------------------------- */

typedef struct RenderOut {
    char *buf;
    size_t cap;
    size_t used;
    StatusbarRun *runs;
    int max_runs;
    int run_count;
} RenderOut;

static StatusbarStyle bar_default_style(void)
{
    StatusbarStyle style;

    /* Unstyled runs inherit the grid's default foreground at draw time. */
    memset(&style, 0, sizeof style);
    return style;
}

static StatusbarStyle module_style(const StatusbarModule *module,
                                   const StatusbarModuleValue *value)
{
    if (value && value->style)
        return *value->style;
    return module->parsed_style;
}

static void render_append(RenderOut *out, const char *text, size_t length,
                          StatusbarStyle style, float scale)
{
    if (!out || !out->buf || out->cap == 0 || length == 0)
        return;
    if (out->used + length >= out->cap)
        length = out->cap - 1 - out->used;
    if (length == 0)
        return;
    memcpy(out->buf + out->used, text, length);
    if (out->runs && out->run_count < out->max_runs) {
        out->runs[out->run_count].start = (int)out->used;
        out->runs[out->run_count].length = (int)length;
        out->runs[out->run_count].style = style;
        out->runs[out->run_count].scale = scale;
        out->runs[out->run_count].image_index = -1;
        out->runs[out->run_count].cava_bars = false;
        out->run_count++;
    }
    out->used += length;
    out->buf[out->used] = '\0';
}

static bool render_append_image(RenderOut *out, int image_index)
{
    if (!out || !out->runs || out->run_count >= out->max_runs ||
        image_index < 0)
        return false;
    out->runs[out->run_count].start = (int)out->used;
    out->runs[out->run_count].length = 0;
    out->runs[out->run_count].style = bar_default_style();
    out->runs[out->run_count].scale = 1.0f;
    out->runs[out->run_count].image_index = image_index;
    out->runs[out->run_count].cava_bars = false;
    out->run_count++;
    return true;
}

static bool render_append_cava(RenderOut *out, StatusbarStyle style)
{
    if (!out || !out->runs || out->run_count >= out->max_runs)
        return false;
    out->runs[out->run_count].start = (int)out->used;
    out->runs[out->run_count].length = 0;
    out->runs[out->run_count].style = style;
    out->runs[out->run_count].scale = 1.0f;
    out->runs[out->run_count].image_index = -1;
    out->runs[out->run_count].cava_bars = true;
    out->run_count++;
    return true;
}

static void substitute(const char *text, size_t length, const char *symbol,
                       const char *content, const StatusbarUsage *usage,
                       char *out, size_t capacity)
{
    size_t used = 0;
    const char *p = text;
    const char *end = text + length;

    if (capacity == 0)
        return;
    out[0] = '\0';
    while (p < end) {
        const char *q = p;
        const char *replacement = NULL;
        size_t token_length;
        if (*p == '$') {
            q++;
            while (q < end && ((*q >= 'a' && *q <= 'z') ||
                              (*q >= 'A' && *q <= 'Z') ||
                              (*q >= '0' && *q <= '9') || *q == '_'))
                q++;
        }
        token_length = (size_t)(q - p);
        if (token_length == 7 && strncmp(p, "$symbol", 7) == 0)
            replacement = symbol;
        else if (token_length == 6 && strncmp(p, "$value", 6) == 0)
            replacement = content;
        else if (usage) {
            if (token_length == 11 && strncmp(p, "$percentage", 11) == 0)
                replacement = usage->percentage;
            else if (token_length == 5 && strncmp(p, "$used", 5) == 0)
                replacement = usage->used;
            else if (token_length == 6 && strncmp(p, "$total", 6) == 0)
                replacement = usage->total;
            else if (token_length == 5 && strncmp(p, "$free", 5) == 0)
                replacement = usage->free;
        }
        if (replacement) {
            buf_append(out, capacity, &used, replacement, strlen(replacement));
            p = q;
        } else {
            buf_append(out, capacity, &used, p, 1);
            p++;
        }
    }
}

static bool emit_segment_with_cava(RenderOut *out, const char *text,
                                   size_t length, const char *symbol,
                                   StatusbarStyle style, float scale)
{
    const char *p = text;
    const char *end = text + length;
    const char *chunk = text;
    bool emitted = false;

    while (p < end) {
        if (*p == '$' && (size_t)(end - p) >= 6 &&
            strncmp(p, "$value", 6) == 0 &&
            (p + 6 == end || !((p[6] >= 'a' && p[6] <= 'z') ||
                               (p[6] >= 'A' && p[6] <= 'Z') ||
                               (p[6] >= '0' && p[6] <= '9') ||
                               p[6] == '_'))) {
            if (p > chunk) {
                char substituted[512];
                substitute(chunk, (size_t)(p - chunk), symbol, "", NULL,
                           substituted, sizeof substituted);
                if (substituted[0]) {
                    render_append(out, substituted, strlen(substituted),
                                  style, scale);
                    emitted = true;
                }
            }
            if (render_append_cava(out, style))
                emitted = true;
            p += 6;
            chunk = p;
        } else {
            p++;
        }
    }
    if (end > chunk) {
        char substituted[512];
        substitute(chunk, (size_t)(end - chunk), symbol, "", NULL,
                   substituted, sizeof substituted);
        if (substituted[0]) {
            render_append(out, substituted, strlen(substituted), style, scale);
            emitted = true;
        }
    }
    return emitted;
}

static bool render_module(const StatusbarModule *module,
                          const StatusbarModuleValue *value,
                          bool native_cava, RenderOut *out)
{
    const char *template_ = module->format[0] ? module->format
                                              : "[$symbol$value]($style)";
    const char *symbol;
    const char *content;

    /* A module with no data at all collapses completely. Without this, a
     * configured symbol renders on its own: git_branch's default glyph would
     * otherwise be shown outside a repository, where there is no branch. */
    if (!native_cava && value && !value->value && !value->symbol)
        return false;
    if (value && value->usage && !value->usage->value[0])
        return false;

    symbol = value && value->symbol ? value->symbol : module->symbol;
    content = value && value->value ? value->value : "";
    if (value && value->usage) {
        if (module->display == STATUSBAR_DISPLAY_PERCENT &&
            value->usage->percentage[0])
            content = value->usage->percentage;
        else if (module->display == STATUSBAR_DISPLAY_QUANTITY &&
                 value->usage->quantity[0])
            content = value->usage->quantity;
    }
    StatusbarStyle mod_style = module_style(module, value);
    StatusbarStyle plain = bar_default_style();
    float scale = value && value->scale > 0.0f ? value->scale : 1.0f;
    bool emitted = false;
    const char *p = template_;

    while (*p) {
        if (*p == '[') {
            const char *close = strchr(p + 1, ']');

            if (!close) {
                if (native_cava)
                    emitted |= emit_segment_with_cava(out, p, strlen(p),
                                                      symbol, plain, scale);
                else {
                    render_append(out, p, strlen(p), plain, scale);
                    emitted = true;
                }
                return emitted;
            }
            {
                size_t inner_len = (size_t)(close - (p + 1));
                StatusbarStyle style = plain;
                const char *after = close + 1;

                if (*after == '(') {
                    const char *sc = strchr(after + 1, ')');

                    if (sc) {
                        char spec[64];
                        size_t spec_len = (size_t)(sc - (after + 1));

                        if (spec_len >= sizeof spec)
                            spec_len = sizeof spec - 1;
                        memcpy(spec, after + 1, spec_len);
                        spec[spec_len] = '\0';
                        after = sc + 1;

                        if (strcmp(spec, "$style") == 0 ||
                            strcmp(spec, "style") == 0)
                            style = mod_style;
                        else
                            statusbar_style_parse(spec, &style);
                    }
                }
                if (native_cava) {
                    if (emit_segment_with_cava(out, p + 1, inner_len, symbol,
                                               style, scale))
                        emitted = true;
                } else {
                    char substituted[512];

                    substitute(p + 1, inner_len, symbol, content,
                               value ? value->usage : NULL, substituted,
                               sizeof substituted);
                    if (substituted[0]) {
                        render_append(out, substituted, strlen(substituted),
                                      style, scale);
                        emitted = true;
                    }
                }
                p = after;
                continue;
            }
        } else {
            const char *start = p;

            while (*p && *p != '[')
                p++;
            if (p > start) {
                if (native_cava) {
                    if (emit_segment_with_cava(out, start, (size_t)(p - start),
                                               symbol, plain, scale))
                        emitted = true;
                } else {
                    char substituted[512];
                    substitute(start, (size_t)(p - start), symbol, content,
                               value ? value->usage : NULL, substituted,
                               sizeof substituted);
                    if (substituted[0]) {
                        render_append(out, substituted, strlen(substituted), plain, scale);
                        emitted = true;
                    }
                }
            }
        }
    }
    return emitted;
}

static const StatusbarModuleValue *state_value(const StatusbarState *state,
                                               int id)
{
    switch (id) {
    case STATUSBAR_DIRECTORY: return &state->directory;
    case STATUSBAR_GIT_BRANCH: return &state->git_branch;
    case STATUSBAR_GIT_STATUS: return &state->git_status;
    case STATUSBAR_CMD_STATUS: return &state->cmd_status;
    case STATUSBAR_CMD_DURATION: return &state->cmd_duration;
    case STATUSBAR_TIME: return &state->time;
    case STATUSBAR_BUSY: return &state->busy;
    case STATUSBAR_CAVA: return &state->cava;
    case STATUSBAR_USER: return &state->user;
    case STATUSBAR_HOSTNAME: return &state->hostname;
    case STATUSBAR_RAM: return &state->ram;
    case STATUSBAR_CPU: return &state->cpu;
    case STATUSBAR_DISK: return &state->disk;
    case STATUSBAR_COPILOT: return &state->copilot;
    case STATUSBAR_PROGRAM_STATUS: return &state->program_status;
    default: return NULL;
    }
}
static bool render_custom_module(const Statusbar *sb,
                                 const StatusbarState *state,
                                 const char *mod_name, RenderOut *out)
{
    const StatusbarCustomValue *cv = NULL;
    const StatusbarCustomModule *cm = NULL;
    StatusbarCustomModule fallback;
    StatusbarModule mod_view;
    StatusbarModuleValue val_view;
    int i;

    if (!sb || !state || !mod_name || !mod_name[0])
        return false;
    for (i = 0; i < state->custom_count; i++) {
        if (key_is(state->custom[i].name, mod_name)) {
            cv = &state->custom[i];
            break;
        }
    }
    if (!cv || !cv->active)
        return false;

    for (i = 0; i < sb->custom_count; i++) {
        if (key_is(sb->custom[i].name, mod_name)) {
            cm = &sb->custom[i];
            break;
        }
    }
    if (!cm) {
        init_custom_module_defaults(&fallback, mod_name);
        cm = &fallback;
    }

    memset(&mod_view, 0, sizeof mod_view);
    SDL_strlcpy(mod_view.format, cm->format, sizeof mod_view.format);
    SDL_strlcpy(mod_view.symbol, cm->symbol, sizeof mod_view.symbol);
    SDL_strlcpy(mod_view.style, cm->style, sizeof mod_view.style);
    mod_view.parsed_style = cm->parsed_style;
    mod_view.display = cm->display;

    memset(&val_view, 0, sizeof val_view);
    if (cv->value[0])
        val_view.value = cv->value;
    if (cv->has_symbol && cv->symbol[0])
        val_view.symbol = cv->symbol;
    if (cv->has_usage) {
        val_view.usage = &cv->usage;
        if (!val_view.value && cv->usage.value[0])
            val_view.value = cv->usage.value;
    }
    if (cv->has_style_override)
        val_view.style = &cv->parsed_override;
    else if (cv->severity == 2)
        val_view.style = &cm->parsed_critical;
    else if (cv->severity == 1)
        val_view.style = &cm->parsed_warning;

    return render_module(&mod_view, &val_view, false, out);
}


int statusbar_render(const Statusbar *sb, const StatusbarState *state,
                     const char *format, char *out, size_t out_capacity,
                     StatusbarRun *runs, int max_runs)
{
    RenderOut ro;
    const char *p = format ? format : "";

    memset(&ro, 0, sizeof ro);
    ro.buf = out;
    ro.cap = out_capacity;
    ro.runs = runs;
    ro.max_runs = max_runs;
    if (out && out_capacity)
        out[0] = '\0';

    while (*p) {
        if (*p == '$') {
            char name[32];
            size_t n = 0;
            const char *q = p + 1;

            while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                   (*q >= '0' && *q <= '9') || *q == '_') {
                if (n + 1 < sizeof name)
                    name[n++] = *q;
                q++;
            }
            name[n] = '\0';
            if (n == 0) {
                render_append(&ro, p, 1, bar_default_style(), 1.0f);
                p++;
                continue;
            }
            {
                bool rendered = false;

                if (key_is(name, "image") && *q == '.') {
                    char img_name[64];
                    size_t m = 0;
                    int idx;

                    q++;
                    while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                           (*q >= '0' && *q <= '9') || *q == '_' || *q == '-') {
                        if (m + 1 < sizeof img_name)
                            img_name[m++] = *q;
                        q++;
                    }
                    img_name[m] = '\0';
                    for (idx = 0; idx < sb->image_count; idx++) {
                        if (key_is(sb->images[idx].name, img_name) &&
                            sb->images[idx].path[0]) {
                            rendered = render_append_image(&ro, idx);
                            break;
                        }
                    }
                } else if (key_is(name, "custom") && *q == '.') {
                    char custom_name[64];
                    size_t m = 0;

                    q++;
                    while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                           (*q >= '0' && *q <= '9') || *q == '_' || *q == '-') {
                        if (m + 1 < sizeof custom_name)
                            custom_name[m++] = *q;
                        q++;
                    }
                    custom_name[m] = '\0';
                    if (m > 0)
                        rendered = render_custom_module(sb, state, custom_name, &ro);
                } else {
                    int id = module_id(name);
                    if (id >= 0) {
                        bool native_cava =
                            id == STATUSBAR_CAVA &&
                            sb->modules[id].bar_style != STATUSBAR_CAVA_GLYPHS;
                        if (native_cava &&
                            (!state || !state->cava_levels ||
                             state->cava_level_count <= 0)) {
                            rendered = false;
                        } else {
                            rendered = render_module(&sb->modules[id],
                                                     state_value(state, id),
                                                     native_cava, &ro);
                        }
                    }
                }
                if (!rendered && *q == ' ')
                    q++;
                p = q;
            }
        } else {
            const char *start = p;

            while (*p && *p != '$')
                p++;
            if (p > start)
                render_append(&ro, start, (size_t)(p - start),
                              bar_default_style(), 1.0f);
        }
    }
    return ro.run_count;
}

/* ------------------------------------------------------------------------- */
/* Copilot budget snapshot reader                                            */
/* ------------------------------------------------------------------------- */

static const char *copilot_find_key(const char *json, size_t len, const char *key)
{
    char needle[64];
    int nlen = snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *p;
    const char *end = json + len;

    if (nlen <= 0 || (size_t)nlen >= sizeof needle)
        return NULL;
    p = strstr(json, needle);
    if (!p || p >= end)
        return NULL;
    p += nlen;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    if (p >= end || *p != ':')
        return NULL;
    p++;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p < end ? p : NULL;
}

static bool copilot_json_num(const char *json, size_t len, const char *key,
                             double *out)
{
    const char *p = copilot_find_key(json, len, key);
    char *endptr = NULL;
    double v;

    if (!p)
        return false;
    v = strtod(p, &endptr);
    if (!endptr || endptr == p || !isfinite(v))
        return false;
    *out = v;
    return true;
}

static bool copilot_json_bool(const char *json, size_t len, const char *key,
                              bool *out)
{
    const char *p = copilot_find_key(json, len, key);
    if (!p)
        return false;
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool copilot_json_str(const char *json, size_t len, const char *key,
                             char *out, size_t cap)
{
    const char *p = copilot_find_key(json, len, key);
    const char *end = json + len;
    size_t i = 0;

    if (!p || *p != '"' || !out || cap == 0)
        return false;
    p++;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end)
            p++;
        if (i + 1 < cap)
            out[i++] = *p;
        p++;
    }
    out[i] = '\0';
    return true;
}

bool statusbar_copilot_parse_json(const char *json, size_t length,
                                  int warn_pct, int crit_pct,
                                  StatusbarUsage *out, int *out_severity)
{
    double rem = -1.0;
    double ent = 0.0;
    double pct = -1.0;
    bool unlimited = false;
    char err_msg[128] = "";

    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (out_severity)
        *out_severity = 0;
    if (!json || length == 0)
        return false;

    (void)copilot_json_str(json, length, "error", err_msg, sizeof err_msg);
    if (err_msg[0]) {
        snprintf(out->value, sizeof out->value, "auth");
        if (out_severity)
            *out_severity = 1;
        return true;
    }

    (void)copilot_json_bool(json, length, "unlimited", &unlimited);
    if (unlimited) {
        snprintf(out->value, sizeof out->value, "\xE2\x88\x9E");
        snprintf(out->percentage, sizeof out->percentage, "100%%");
        snprintf(out->free, sizeof out->free, "\xE2\x88\x9E");
        snprintf(out->total, sizeof out->total, "\xE2\x88\x9E");
        snprintf(out->used, sizeof out->used, "0");
        snprintf(out->quantity, sizeof out->quantity, "\xE2\x88\x9E");
        return true;
    }

    if (!copilot_json_num(json, length, "remaining", &rem) ||
        !copilot_json_num(json, length, "entitlement", &ent) ||
        ent <= 0.0 || rem < 0.0)
        return false;

    if (!copilot_json_num(json, length, "percent_remaining", &pct) || pct < 0.0)
        pct = (100.0 * rem) / ent;
    if (pct > 100.0)
        pct = 100.0;

    long long rem_i = (long long)(rem + 0.5);
    long long ent_i = (long long)(ent + 0.5);
    long long used_i = ent_i >= rem_i ? (ent_i - rem_i) : 0;

    snprintf(out->free, sizeof out->free, "%lld", rem_i);
    snprintf(out->used, sizeof out->used, "%lld", used_i);
    snprintf(out->total, sizeof out->total, "%lld", ent_i);
    snprintf(out->quantity, sizeof out->quantity, "%lld/%lld", rem_i, ent_i);
    snprintf(out->percentage, sizeof out->percentage, "%.0f%%", pct);
    snprintf(out->value, sizeof out->value, "%lld/%lld (%.0f%%)",
             rem_i, ent_i, pct);

    if (out_severity) {
        if (pct <= (double)crit_pct)
            *out_severity = 2;
        else if (pct <= (double)warn_pct)
            *out_severity = 1;
        else
            *out_severity = 0;
    }
    return true;
}

bool statusbar_copilot_read_file(const char *custom_path,
                                 int warn_pct, int crit_pct,
                                 StatusbarUsage *out, int *out_severity)
{
    char path[512];
    char buf[4096];
    FILE *fp;
    size_t n;

    if (custom_path && custom_path[0]) {
        snprintf(path, sizeof path, "%s", custom_path);
    } else {
        if (!config_path("integrations/copilot/copilot-usage.json",
                         path, sizeof path))
            return false;
    }

    fp = fopen(path, "rb");
    if (!fp)
        return false;
    n = fread(buf, 1, sizeof buf - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    return statusbar_copilot_parse_json(buf, n, warn_pct, crit_pct, out, out_severity);
}
