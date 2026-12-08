/*
 * termica - Gogh (https://github.com/Gogh-Co/Gogh) theme catalog & CLI.
 *
 * Provides `termica themes` CLI subcommands including interactive and
 * non-interactive installation from Gogh's data/themes.json catalog.
 *
 * Strict C23.
 */
#ifndef TERMICA_THEME_GOGH_H
#define TERMICA_THEME_GOGH_H

#include "colors.h"
#include "theme.h"

#include <stdbool.h>
#include <stddef.h>

#define GOGH_DEFAULT_URL \
    "https://raw.githubusercontent.com/Gogh-Co/Gogh/master/data/themes.json"

typedef struct GoghTheme {
    char     slug[THEME_NAME_MAX];
    char     name[THEME_NAME_MAX];
    char     author[128];
    char     variant[16];
    ColorRgb foreground;
    ColorRgb background;
    ColorRgb cursor;
    ColorRgb palette[16];
} GoghTheme;

/* Convert a Gogh display name (e.g. "Tokyo Night Storm") into a safe,
 * lowercase ASCII slug ("tokyo-night-storm"). */
bool gogh_slugify(const char *name, char *out, size_t capacity);

/* Parse a Gogh data/themes.json document into a heap-allocated array.
 * Caller frees `*out_themes` with `free()`. */
bool gogh_parse_catalog(const char *json, size_t length,
                        GoghTheme **out_themes, int *out_count,
                        char *error, size_t error_cap);

/* Render one GoghTheme into Termica's TOML theme format. */
bool gogh_format_toml(const GoghTheme *theme, char *out, size_t capacity);

/* Write `<dir>/<slug>.toml`. If `overwrite` is false and the file already
 * exists, sets `*out_skipped = true` and returns true without modifying it. */
bool gogh_install_theme(const GoghTheme *theme, const char *dir,
                        bool overwrite, char *out_path, size_t path_cap,
                        bool *out_skipped, char *error, size_t error_cap);

/* CLI entry point for `termica themes ...`. */
int theme_cli_main(int argc, char **argv);

#endif /* TERMICA_THEME_GOGH_H */
