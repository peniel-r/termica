/*
 * termica - TOML theme engine.
 *
 * Loads color themes from TOML files in:
 *   Windows: %APPDATA%\termica\themes (fallback to ~/.config/termica/themes)
 *   POSIX:   $XDG_CONFIG_HOME/termica/themes (fallback to ~/.config/termica/themes)
 * with built-in "dark" and "light" presets as final fallback.
 *
 * Strict C23.
 */
#ifndef TERMICA_THEME_H
#define TERMICA_THEME_H

#include "colors.h"

#include <stdbool.h>
#include <stddef.h>

constexpr int    THEME_MAX_DIRS  = 4;
constexpr size_t THEME_MAX_BYTES = 65536;
constexpr int    THEME_NAME_MAX  = COLOR_SCHEME_NAME_MAX;
constexpr int    THEME_MAX_LIST  = 512;

typedef struct ThemeMeta {
    char id[THEME_NAME_MAX];       /* canonical lookup id (filename stem or preset) */
    char name[THEME_NAME_MAX];     /* display name (defaults to id) */
    char author[128];              /* optional author metadata */
    char variant[16];              /* "dark" or "light" */
    char source_path[512];         /* resolved .toml path, or "" for built-in */
} ThemeMeta;

/* Return ordered, deduplicated theme search directories.
 * Windows: %APPDATA%\termica\themes, then %XDG_CONFIG_HOME%\termica\themes
 *          (if set), then %USERPROFILE%\.config\termica\themes /
 *          %HOME%\.config\termica\themes.
 * POSIX:   $XDG_CONFIG_HOME/termica/themes (if set), then
 *          $HOME/.config/termica/themes. */
int theme_search_dirs(char out[][512], int max_dirs);

/* Validate a theme name (rejects empty names, path separators, "..", control
 * characters). Strips an optional ".toml" suffix into `out_stem` when given. */
bool theme_normalize_name(const char *name, char *out_stem, size_t stem_cap);

/* Locate `<name>.toml` across the default theme search directories. */
bool theme_resolve_path(const char *name, char *out_path, size_t capacity);

/* Locate `<name>.toml` across an explicit ordered list of directories. */
bool theme_resolve_path_in_dirs(const char *name,
                                const char *const *dirs, int dir_count,
                                char *out_path, size_t capacity);

/* Parse a TOML theme document into `out_scheme` (and optionally `out_meta`).
 * Inherits unset colors from `variant`/`base` ("dark" by default, or "light"). */
bool theme_parse_toml(const char *text, size_t length, const char *fallback_id,
                      ColorScheme *out_scheme, ThemeMeta *out_meta,
                      char *error, size_t error_cap);

/* Load and parse a specific TOML theme file from disk. */
bool theme_load_file(const char *path, const char *fallback_id,
                     ColorScheme *out_scheme, ThemeMeta *out_meta,
                     char *error, size_t error_cap);

/* Load a theme by name: searches default theme directories first, then
 * falls back to built-in presets ("dark", "default", "light"). */
bool theme_load(const char *name, ColorScheme *out_scheme, ThemeMeta *out_meta,
                char *error, size_t error_cap);

/* Load a theme by name using explicit search directories, then built-in presets. */
bool theme_load_from_dirs(const char *name,
                          const char *const *dirs, int dir_count,
                          ColorScheme *out_scheme, ThemeMeta *out_meta,
                          char *error, size_t error_cap);

/* Enumerate all available themes across default directories plus built-ins,
 * deduplicated by priority order and sorted alphabetically by `id`. */
int theme_list(ThemeMeta *out, int max_count);

/* Enumerate available themes across explicit directories plus built-ins. */
int theme_list_from_dirs(const char *const *dirs, int dir_count,
                         ThemeMeta *out, int max_count);

#endif /* TERMICA_THEME_H */
