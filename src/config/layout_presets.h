/*
 * termica - saved layout presets, `layout_presets.toml` (IP-202).
 *
 *   [[preset]]
 *   name = "dev"
 *   shape = "h(0.60,p,v(0.50,p,p))"
 *
 * The shape syntax is layout_shape_parse's. Pure: no SDL, no files.
 *
 * Strict C23.
 */
#ifndef TERMICA_LAYOUT_PRESETS_H
#define TERMICA_LAYOUT_PRESETS_H

#include <stdbool.h>
#include <stddef.h>

#define LAYOUT_PRESETS_MAX     32
#define LAYOUT_PRESET_NAME_MAX 48
#define LAYOUT_PRESET_SHAPE_MAX 512

typedef struct LayoutPresetEntry {
    char name[LAYOUT_PRESET_NAME_MAX];
    char shape[LAYOUT_PRESET_SHAPE_MAX];
    int  panes;
} LayoutPresetEntry;

typedef struct LayoutPresets {
    LayoutPresetEntry items[LAYOUT_PRESETS_MAX];
    int               count;
} LayoutPresets;

/* Strict: unknown keys, bad shapes and duplicate names are errors. */
bool layout_presets_parse(const char *text, size_t len, LayoutPresets *out,
                          char *error, size_t error_cap);
/* Malloc'd TOML text. */
char *layout_presets_format(const LayoutPresets *presets);

/* Add or replace by name (case-insensitive). Validates the name (1-47
 * bytes, no control characters) and the shape. */
bool layout_presets_set(LayoutPresets *presets, const char *name, const char *shape,
                        char *error, size_t error_cap);
bool layout_presets_remove(LayoutPresets *presets, const char *name);
int layout_presets_find(const LayoutPresets *presets, const char *name);

int layout_presets_selftest(void);

#endif /* TERMICA_LAYOUT_PRESETS_H */
