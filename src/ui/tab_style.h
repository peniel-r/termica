/*
 * termica - the built-in tab colours and icons (IP-202).
 *
 * Pure data: no SDL. Colour 0 and an empty icon mean "none".
 *
 * Strict C23.
 */
#ifndef TERMICA_TAB_STYLE_H
#define TERMICA_TAB_STYLE_H

#include <stdbool.h>
#include <stdint.h>

#define TAB_COLOR_COUNT 8   /* indexes 1..8 */

typedef struct TabRgb {
    uint8_t r, g, b;
} TabRgb;

/* "none" for 0, NULL past the end. */
const char *tab_color_name(int index);
/* The English label ("Red", "None"), for TR() in the palette. */
const char *tab_color_label(int index);
bool tab_color_rgb(int index, TabRgb *out);
/* By name, case-insensitive; "none" or "" is 0. -1 when unknown. */
int tab_color_parse(const char *name);

int tab_icon_count(void);
const char *tab_icon_name(int index);    /* "rocket", ...       */
const char *tab_icon_glyph(int index);   /* UTF-8, a Nerd Font glyph */
/* The index of an icon by its glyph or name; -1 when it is not built in. */
int tab_icon_find(const char *glyph_or_name);

int tab_style_selftest(void);

#endif /* TERMICA_TAB_STYLE_H */
