/*
 * termica - TOML theme engine. See theme.h.
 *
 * Strict C23.
 */

#include "theme.h"
#include "tomlc17.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_error(char *error, size_t cap, const char *msg)
{
    if (error && cap > 0)
        SDL_strlcpy(error, msg ? msg : "", cap);
}

static bool paths_equal_norm(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
#ifdef _WIN32
        ca = (char)tolower((unsigned char)ca);
        cb = (char)tolower((unsigned char)cb);
#endif
        if (ca != cb)
            return false;
    }
    while (*a == '/' || *a == '\\') a++;
    while (*b == '/' || *b == '\\') b++;
    return *a == '\0' && *b == '\0';
}

static void push_unique_dir(char out[][512], int *count, int max_dirs,
                            const char *dir)
{
    if (!dir || !dir[0] || *count >= max_dirs)
        return;
    for (int i = 0; i < *count; i++) {
        if (paths_equal_norm(out[i], dir))
            return;
    }
    SDL_strlcpy(out[*count], dir, 512);
    (*count)++;
}

int theme_search_dirs(char out[][512], int max_dirs)
{
    int count = 0;
    char buf[512];
    const char *base;

    if (!out || max_dirs <= 0)
        return 0;

#ifdef _WIN32
    /* Primary: %APPDATA%\termica\themes (AppData/Roaming/termica/themes) */
    base = SDL_getenv("APPDATA");
    if (base && base[0]) {
        int n = snprintf(buf, sizeof buf, "%s\\termica\\themes", base);
        if (n > 0 && (size_t)n < sizeof buf)
            push_unique_dir(out, &count, max_dirs, buf);
    }

    /* Optional XDG override */
    base = SDL_getenv("XDG_CONFIG_HOME");
    if (base && base[0]) {
        int n = snprintf(buf, sizeof buf, "%s\\termica\\themes", base);
        if (n > 0 && (size_t)n < sizeof buf)
            push_unique_dir(out, &count, max_dirs, buf);
    }

    /* Fallback: ~/.config/termica/themes */
    base = SDL_getenv("USERPROFILE");
    if (base && base[0]) {
        int n = snprintf(buf, sizeof buf, "%s\\.config\\termica\\themes", base);
        if (n > 0 && (size_t)n < sizeof buf)
            push_unique_dir(out, &count, max_dirs, buf);
    }
    base = SDL_getenv("HOME");
    if (base && base[0]) {
        int n = snprintf(buf, sizeof buf, "%s\\.config\\termica\\themes", base);
        if (n > 0 && (size_t)n < sizeof buf)
            push_unique_dir(out, &count, max_dirs, buf);
    }
#else
    base = SDL_getenv("XDG_CONFIG_HOME");
    if (base && base[0]) {
        int n = snprintf(buf, sizeof buf, "%s/termica/themes", base);
        if (n > 0 && (size_t)n < sizeof buf)
            push_unique_dir(out, &count, max_dirs, buf);
    }
    base = SDL_getenv("HOME");
    if (base && base[0]) {
        int n = snprintf(buf, sizeof buf, "%s/.config/termica/themes", base);
        if (n > 0 && (size_t)n < sizeof buf)
            push_unique_dir(out, &count, max_dirs, buf);
    }
#endif
    return count;
}

static bool has_toml_suffix(const char *s, size_t len)
{
    if (len <= 5)
        return false;
    const char *ext = s + (len - 5);
    return ext[0] == '.' &&
           tolower((unsigned char)ext[1]) == 't' &&
           tolower((unsigned char)ext[2]) == 'o' &&
           tolower((unsigned char)ext[3]) == 'm' &&
           tolower((unsigned char)ext[4]) == 'l';
}

bool theme_normalize_name(const char *name, char *out_stem, size_t stem_cap)
{
    size_t len;

    if (!name || !name[0])
        return false;
    len = strlen(name);
    if (has_toml_suffix(name, len))
        len -= 5;
    if (len == 0 || len >= (size_t)THEME_NAME_MAX)
        return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':')
            return false;
        if (c == '.' && i + 1 < len && name[i + 1] == '.')
            return false;
    }
    if (out_stem && stem_cap > 0) {
        if (len >= stem_cap)
            return false;
        memcpy(out_stem, name, len);
        out_stem[len] = '\0';
    }
    return true;
}

bool theme_resolve_path_in_dirs(const char *name,
                                const char *const *dirs, int dir_count,
                                char *out_path, size_t capacity)
{
    char stem[THEME_NAME_MAX];

    if (!dirs || dir_count <= 0 || !out_path || capacity == 0)
        return false;
    if (!theme_normalize_name(name, stem, sizeof stem))
        return false;

    for (int i = 0; i < dir_count; i++) {
        char candidate[512];
        SDL_PathInfo info;
        int n;

        if (!dirs[i] || !dirs[i][0])
            continue;
#ifdef _WIN32
        n = snprintf(candidate, sizeof candidate, "%s\\%s.toml", dirs[i], stem);
#else
        n = snprintf(candidate, sizeof candidate, "%s/%s.toml", dirs[i], stem);
#endif
        if (n <= 0 || (size_t)n >= sizeof candidate)
            continue;
        if (SDL_GetPathInfo(candidate, &info) && info.type == SDL_PATHTYPE_FILE) {
            if ((size_t)n >= capacity)
                return false;
            memcpy(out_path, candidate, (size_t)n + 1);
            return true;
        }
    }
    return false;
}

bool theme_resolve_path(const char *name, char *out_path, size_t capacity)
{
    char dirs[THEME_MAX_DIRS][512];
    const char *ptrs[THEME_MAX_DIRS];
    int count = theme_search_dirs(dirs, THEME_MAX_DIRS);

    for (int i = 0; i < count; i++)
        ptrs[i] = dirs[i];
    return theme_resolve_path_in_dirs(name, ptrs, count, out_path, capacity);
}

static bool parse_hex_datum(toml_datum_t val, const char *key,
                            ColorRgb *out, char *error, size_t error_cap)
{
    if (val.type != TOML_STRING || !colors_parse_hex(val.u.s, out)) {
        char msg[128];
        snprintf(msg, sizeof msg, "theme: invalid hex color for '%s'", key);
        set_error(error, error_cap, msg);
        return false;
    }
    return true;
}

static int palette_index_by_name(const char *key)
{
    static const char *const names[16] = {
        "black", "red", "green", "yellow",
        "blue", "magenta", "cyan", "white",
        "bright_black", "bright_red", "bright_green", "bright_yellow",
        "bright_blue", "bright_magenta", "bright_cyan", "bright_white"
    };
    for (int i = 0; i < 16; i++) {
        if (strcmp(key, names[i]) == 0)
            return i;
    }
    return -1;
}

static bool apply_ansi_subtable(toml_datum_t tab, int base_idx,
                                ColorScheme *scheme,
                                char *error, size_t error_cap)
{
    static const char *const names[8] = {
        "black", "red", "green", "yellow",
        "blue", "magenta", "cyan", "white"
    };

    if (tab.type != TOML_TABLE) {
        set_error(error, error_cap, "theme: ANSI color subtable must be a table");
        return false;
    }
    for (int i = 0; i < tab.u.tab.size; i++) {
        const char *k = tab.u.tab.key[i];
        toml_datum_t v = tab.u.tab.value[i];
        for (int c = 0; c < 8; c++) {
            if (strcmp(k, names[c]) == 0) {
                ColorRgb rgb = {};
                if (!parse_hex_datum(v, k, &rgb, error, error_cap))
                    return false;
                scheme->palette[base_idx + c] = rgb;
                break;
            }
        }
    }
    return true;
}

static bool apply_colors_table(toml_datum_t tab, ColorScheme *scheme,
                               char *error, size_t error_cap)
{
    /* Pass 1: palette array first so individual named overrides win. */
    toml_datum_t pal = toml_get(tab, "palette");
    if (pal.type != TOML_UNKNOWN) {
        if (pal.type != TOML_ARRAY) {
            set_error(error, error_cap, "theme: colors.palette must be an array");
            return false;
        }
        if (pal.u.arr.size > 16) {
            set_error(error, error_cap, "theme: colors.palette exceeds 16 entries");
            return false;
        }
        for (int i = 0; i < pal.u.arr.size; i++) {
            ColorRgb rgb = {};
            if (!parse_hex_datum(pal.u.arr.elem[i], "palette", &rgb,
                                 error, error_cap))
                return false;
            scheme->palette[i] = rgb;
        }
    }

    /* Pass 2: subtables and flat keys. */
    for (int i = 0; i < tab.u.tab.size; i++) {
        const char *key = tab.u.tab.key[i];
        toml_datum_t val = tab.u.tab.value[i];

        if (strcmp(key, "palette") == 0) {
            continue;
        } else if (strcmp(key, "normal") == 0) {
            if (!apply_ansi_subtable(val, 0, scheme, error, error_cap))
                return false;
        } else if (strcmp(key, "bright") == 0) {
            if (!apply_ansi_subtable(val, 8, scheme, error, error_cap))
                return false;
        } else if (strcmp(key, "primary") == 0) {
            if (val.type != TOML_TABLE) {
                set_error(error, error_cap, "theme: colors.primary must be a table");
                return false;
            }
            for (int j = 0; j < val.u.tab.size; j++) {
                const char *pk = val.u.tab.key[j];
                toml_datum_t pv = val.u.tab.value[j];
                if (strcmp(pk, "foreground") == 0) {
                    if (!parse_hex_datum(pv, "primary.foreground",
                                         &scheme->foreground, error, error_cap))
                        return false;
                } else if (strcmp(pk, "background") == 0) {
                    if (!parse_hex_datum(pv, "primary.background",
                                         &scheme->background, error, error_cap))
                        return false;
                }
            }
        } else if (strcmp(key, "cursor") == 0 && val.type == TOML_TABLE) {
            for (int j = 0; j < val.u.tab.size; j++) {
                const char *ck = val.u.tab.key[j];
                toml_datum_t cv = val.u.tab.value[j];
                if (strcmp(ck, "cursor") == 0 || strcmp(ck, "background") == 0) {
                    if (!parse_hex_datum(cv, "cursor.cursor",
                                         &scheme->cursor, error, error_cap))
                        return false;
                }
            }
        } else if (strcmp(key, "selection") == 0) {
            if (val.type != TOML_TABLE) {
                set_error(error, error_cap, "theme: colors.selection must be a table");
                return false;
            }
            for (int j = 0; j < val.u.tab.size; j++) {
                const char *sk = val.u.tab.key[j];
                toml_datum_t sv = val.u.tab.value[j];
                if (strcmp(sk, "foreground") == 0 || strcmp(sk, "text") == 0) {
                    if (!parse_hex_datum(sv, "selection.foreground",
                                         &scheme->selection_fg, error, error_cap))
                        return false;
                    scheme->has_selection_fg = true;
                } else if (strcmp(sk, "background") == 0) {
                    if (!parse_hex_datum(sv, "selection.background",
                                         &scheme->selection_bg, error, error_cap))
                        return false;
                    scheme->has_selection_bg = true;
                }
            }
        } else if (strcmp(key, "foreground") == 0) {
            if (!parse_hex_datum(val, key, &scheme->foreground, error, error_cap))
                return false;
        } else if (strcmp(key, "background") == 0) {
            if (!parse_hex_datum(val, key, &scheme->background, error, error_cap))
                return false;
        } else if (strcmp(key, "cursor") == 0) {
            if (!parse_hex_datum(val, key, &scheme->cursor, error, error_cap))
                return false;
        } else if (strcmp(key, "selection_foreground") == 0 ||
                   strcmp(key, "selection_fg") == 0) {
            if (!parse_hex_datum(val, key, &scheme->selection_fg, error, error_cap))
                return false;
            scheme->has_selection_fg = true;
        } else if (strcmp(key, "selection_background") == 0 ||
                   strcmp(key, "selection_bg") == 0) {
            if (!parse_hex_datum(val, key, &scheme->selection_bg, error, error_cap))
                return false;
            scheme->has_selection_bg = true;
        } else if (strcmp(key, "accent") == 0) {
            if (!parse_hex_datum(val, key, &scheme->accent, error, error_cap))
                return false;
            scheme->has_accent = true;
        } else {
            int idx = palette_index_by_name(key);
            if (idx >= 0) {
                if (!parse_hex_datum(val, key, &scheme->palette[idx],
                                     error, error_cap))
                    return false;
            }
        }
    }
    return true;
}

static void read_meta_from_table(toml_datum_t tab, ThemeMeta *meta,
                                 char *base_variant, size_t var_cap)
{
    toml_datum_t v;

    if (tab.type != TOML_TABLE)
        return;
    v = toml_get(tab, "name");
    if (v.type == TOML_STRING && v.u.s[0])
        SDL_strlcpy(meta->name, v.u.s, sizeof meta->name);
    v = toml_get(tab, "author");
    if (v.type == TOML_STRING && v.u.s[0])
        SDL_strlcpy(meta->author, v.u.s, sizeof meta->author);
    v = toml_get(tab, "variant");
    if (v.type == TOML_STRING && v.u.s[0])
        SDL_strlcpy(base_variant, v.u.s, var_cap);
    v = toml_get(tab, "base");
    if (v.type == TOML_STRING && v.u.s[0])
        SDL_strlcpy(base_variant, v.u.s, var_cap);
}

bool theme_parse_toml(const char *text, size_t length, const char *fallback_id,
                      ColorScheme *out_scheme, ThemeMeta *out_meta,
                      char *error, size_t error_cap)
{
    toml_result_t doc;
    ColorScheme candidate = {};
    ThemeMeta meta = {};
    char base_variant[16] = "dark";
    toml_datum_t colors_tab;
    toml_datum_t meta_tab;

    set_error(error, error_cap, "");
    if (!text || !out_scheme) {
        set_error(error, error_cap, "theme: invalid arguments");
        return false;
    }
    if (length > THEME_MAX_BYTES || length > (size_t)INT_MAX) {
        set_error(error, error_cap, "theme: file exceeds maximum size");
        return false;
    }

    doc = toml_parse(text, (int)length);
    if (!doc.ok || doc.toptab.type != TOML_TABLE) {
        char msg[256];
        snprintf(msg, sizeof msg, "theme: TOML parse error: %s",
                 doc.errmsg[0] ? doc.errmsg : "invalid document");
        set_error(error, error_cap, msg);
        toml_free(doc);
        return false;
    }

    if (fallback_id && fallback_id[0]) {
        SDL_strlcpy(meta.id, fallback_id, sizeof meta.id);
        SDL_strlcpy(meta.name, fallback_id, sizeof meta.name);
    }

    read_meta_from_table(doc.toptab, &meta, base_variant, sizeof base_variant);
    meta_tab = toml_get(doc.toptab, "meta");
    if (meta_tab.type == TOML_TABLE)
        read_meta_from_table(meta_tab, &meta, base_variant, sizeof base_variant);

    if (strcmp(base_variant, "dark") != 0 &&
        strcmp(base_variant, "light") != 0 &&
        strcmp(base_variant, "default") != 0) {
        set_error(error, error_cap, "theme: variant/base must be 'dark' or 'light'");
        toml_free(doc);
        return false;
    }
    if (strcmp(base_variant, "default") == 0)
        SDL_strlcpy(base_variant, "dark", sizeof base_variant);

    colors_preset(&candidate, base_variant);
    SDL_strlcpy(meta.variant, base_variant, sizeof meta.variant);

    colors_tab = toml_get(doc.toptab, "colors");
    if (colors_tab.type != TOML_UNKNOWN) {
        if (colors_tab.type != TOML_TABLE) {
            set_error(error, error_cap, "theme: [colors] must be a table");
            toml_free(doc);
            return false;
        }
        if (!apply_colors_table(colors_tab, &candidate, error, error_cap)) {
            toml_free(doc);
            return false;
        }
    } else {
        /* Allow flat top-level color keys when [colors] is omitted. */
        if (!apply_colors_table(doc.toptab, &candidate, error, error_cap)) {
            toml_free(doc);
            return false;
        }
    }

    if (meta.id[0])
        SDL_strlcpy(candidate.scheme_name, meta.id, sizeof candidate.scheme_name);
    else if (meta.name[0])
        SDL_strlcpy(candidate.scheme_name, meta.name, sizeof candidate.scheme_name);
    candidate.custom = true;

    toml_free(doc);
    *out_scheme = candidate;
    if (out_meta)
        *out_meta = meta;
    return true;
}

bool theme_load_file(const char *path, const char *fallback_id,
                     ColorScheme *out_scheme, ThemeMeta *out_meta,
                     char *error, size_t error_cap)
{
    size_t length = 0;
    char *text;
    ThemeMeta meta = {};
    bool ok;

    set_error(error, error_cap, "");
    if (!path || !path[0] || !out_scheme) {
        set_error(error, error_cap, "theme: missing file path");
        return false;
    }
    text = (char *)SDL_LoadFile(path, &length);
    if (!text) {
        char msg[256];
        snprintf(msg, sizeof msg, "theme: cannot read '%s'", path);
        set_error(error, error_cap, msg);
        return false;
    }
    ok = theme_parse_toml(text, length, fallback_id, out_scheme, &meta,
                          error, error_cap);
    SDL_free(text);
    if (!ok)
        return false;
    SDL_strlcpy(meta.source_path, path, sizeof meta.source_path);
    if (out_meta)
        *out_meta = meta;
    return true;
}

bool theme_load_from_dirs(const char *name,
                          const char *const *dirs, int dir_count,
                          ColorScheme *out_scheme, ThemeMeta *out_meta,
                          char *error, size_t error_cap)
{
    char stem[THEME_NAME_MAX];
    char path[512];

    set_error(error, error_cap, "");
    if (!name || !name[0] || !out_scheme) {
        set_error(error, error_cap, "theme: empty theme name");
        return false;
    }

    if (theme_normalize_name(name, stem, sizeof stem) &&
        dirs && dir_count > 0 &&
        theme_resolve_path_in_dirs(stem, dirs, dir_count, path, sizeof path)) {
        return theme_load_file(path, stem, out_scheme, out_meta,
                               error, error_cap);
    }

    if (colors_preset(out_scheme, name)) {
        if (out_meta) {
            *out_meta = (ThemeMeta){};
            SDL_strlcpy(out_meta->id, out_scheme->scheme_name, sizeof out_meta->id);
            SDL_strlcpy(out_meta->name,
                        strcmp(out_scheme->scheme_name, "light") == 0 ? "Light" : "Dark",
                        sizeof out_meta->name);
            SDL_strlcpy(out_meta->variant, out_scheme->scheme_name,
                        sizeof out_meta->variant);
        }
        return true;
    }

    {
        char msg[256];
        snprintf(msg, sizeof msg, "theme '%s' not found", name);
        set_error(error, error_cap, msg);
    }
    return false;
}

bool theme_load(const char *name, ColorScheme *out_scheme, ThemeMeta *out_meta,
                char *error, size_t error_cap)
{
    char dirs[THEME_MAX_DIRS][512];
    const char *ptrs[THEME_MAX_DIRS];
    int count = theme_search_dirs(dirs, THEME_MAX_DIRS);

    for (int i = 0; i < count; i++)
        ptrs[i] = dirs[i];
    return theme_load_from_dirs(name, ptrs, count, out_scheme, out_meta,
                                error, error_cap);
}

typedef struct ThemeListCtx {
    ThemeMeta *out;
    int        count;
    int        max_count;
} ThemeListCtx;

static bool id_equals_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool list_has_id(const ThemeListCtx *ctx, const char *id)
{
    for (int i = 0; i < ctx->count; i++) {
        if (id_equals_ci(ctx->out[i].id, id))
            return true;
    }
    return false;
}

static SDL_EnumerationResult SDLCALL enum_theme_cb(void *userdata,
                                                   const char *dirname,
                                                   const char *fname)
{
    ThemeListCtx *ctx = (ThemeListCtx *)userdata;
    size_t flen;
    char stem[THEME_NAME_MAX];
    char full[512];
    SDL_PathInfo info;
    ColorScheme ignored = {};
    ThemeMeta meta = {};
    int n;

    if (!fname || !fname[0] || ctx->count >= ctx->max_count)
        return ctx->count >= ctx->max_count ? SDL_ENUM_SUCCESS : SDL_ENUM_CONTINUE;

    flen = strlen(fname);
    if (!has_toml_suffix(fname, flen))
        return SDL_ENUM_CONTINUE;
    if (!theme_normalize_name(fname, stem, sizeof stem))
        return SDL_ENUM_CONTINUE;
    if (list_has_id(ctx, stem))
        return SDL_ENUM_CONTINUE;

    /* `dirname` from SDL_EnumerateDirectory ends with a path separator. */
    size_t dlen = strlen(dirname);
    bool has_sep = dlen > 0 && (dirname[dlen - 1] == '/' || dirname[dlen - 1] == '\\');
#ifdef _WIN32
    n = snprintf(full, sizeof full, "%s%s%s", dirname, has_sep ? "" : "\\", fname);
#else
    n = snprintf(full, sizeof full, "%s%s%s", dirname, has_sep ? "" : "/", fname);
#endif
    if (n <= 0 || (size_t)n >= sizeof full)
        return SDL_ENUM_CONTINUE;
    if (!SDL_GetPathInfo(full, &info) || info.type != SDL_PATHTYPE_FILE)
        return SDL_ENUM_CONTINUE;

    if (theme_load_file(full, stem, &ignored, &meta, nullptr, 0)) {
        ctx->out[ctx->count++] = meta;
    }
    return SDL_ENUM_CONTINUE;
}

static int compare_theme_meta(const void *a, const void *b)
{
    const ThemeMeta *ta = (const ThemeMeta *)a;
    const ThemeMeta *tb = (const ThemeMeta *)b;
    const unsigned char *pa = (const unsigned char *)ta->id;
    const unsigned char *pb = (const unsigned char *)tb->id;

    while (*pa && *pb) {
        int ca = tolower(*pa);
        int cb = tolower(*pb);
        if (ca != cb)
            return ca - cb;
        pa++;
        pb++;
    }
    return (int)*pa - (int)*pb;
}

int theme_list_from_dirs(const char *const *dirs, int dir_count,
                         ThemeMeta *out, int max_count)
{
    ThemeListCtx ctx = { .out = out, .count = 0, .max_count = max_count };
    static const char *const builtins[2] = { "dark", "light" };
    static const char *const builtin_names[2] = { "Dark", "Light" };

    if (!out || max_count <= 0)
        return 0;

    if (dirs && dir_count > 0) {
        for (int i = 0; i < dir_count && ctx.count < ctx.max_count; i++) {
            SDL_PathInfo info;
            if (!dirs[i] || !dirs[i][0])
                continue;
            if (SDL_GetPathInfo(dirs[i], &info) && info.type == SDL_PATHTYPE_DIRECTORY)
                (void)SDL_EnumerateDirectory(dirs[i], enum_theme_cb, &ctx);
        }
    }

    for (int b = 0; b < 2 && ctx.count < ctx.max_count; b++) {
        if (!list_has_id(&ctx, builtins[b])) {
            ThemeMeta m = {};
            SDL_strlcpy(m.id, builtins[b], sizeof m.id);
            SDL_strlcpy(m.name, builtin_names[b], sizeof m.name);
            SDL_strlcpy(m.variant, builtins[b], sizeof m.variant);
            ctx.out[ctx.count++] = m;
        }
    }

    if (ctx.count > 1)
        qsort(ctx.out, (size_t)ctx.count, sizeof(ThemeMeta), compare_theme_meta);
    return ctx.count;
}

int theme_list(ThemeMeta *out, int max_count)
{
    char dirs[THEME_MAX_DIRS][512];
    const char *ptrs[THEME_MAX_DIRS];
    int count = theme_search_dirs(dirs, THEME_MAX_DIRS);

    for (int i = 0; i < count; i++)
        ptrs[i] = dirs[i];
    return theme_list_from_dirs(ptrs, count, out, max_count);
}
