/*
 * termica - the built-in tab colours and icons. See tab_style.h.
 *
 * Strict C23.
 */
#include "tab_style.h"
#include "i18n.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const struct {
    const char *name;
    const char *label;   /* shown in the palette; a catalog entry (IP-302) */
    TabRgb      rgb;
} COLORS[TAB_COLOR_COUNT] = {
    { "red",    N_("Red"),    { 247, 118, 142 } },
    { "orange", N_("Orange"), { 255, 158, 100 } },
    { "yellow", N_("Yellow"), { 224, 175, 104 } },
    { "green",  N_("Green"),  { 158, 206, 106 } },
    { "teal",   N_("Teal"),   { 115, 218, 202 } },
    { "blue",   N_("Blue"),   { 122, 162, 247 } },
    { "purple", N_("Purple"), { 187, 154, 247 } },
    { "pink",   N_("Pink"),   { 245, 163, 199 } },
};

/* Font Awesome glyphs from the bundled Symbols Nerd Font. */
static const struct {
    const char *name;
    const char *glyph;
} ICONS[] = {
    { "terminal", "\xEF\x84\xA0" },   /* U+F120 */
    { "code",     "\xEF\x84\xA1" },   /* U+F121 */
    { "server",   "\xEF\x88\xB3" },   /* U+F233 */
    { "database", "\xEF\x87\x80" },   /* U+F1C0 */
    { "globe",    "\xEF\x82\xAC" },   /* U+F0AC */
    { "git",      "\xEF\x87\x93" },   /* U+F1D3 */
    { "bug",      "\xEF\x86\x88" },   /* U+F188 */
    { "flask",    "\xEF\x83\x83" },   /* U+F0C3 */
    { "rocket",   "\xEF\x84\xB5" },   /* U+F135 */
    { "home",     "\xEF\x80\x95" },   /* U+F015 */
    { "star",     "\xEF\x80\x85" },   /* U+F005 */
    { "book",     "\xEF\x80\xAD" },   /* U+F02D */
    { "cloud",    "\xEF\x83\x82" },   /* U+F0C2 */
    { "cog",      "\xEF\x80\x93" },   /* U+F013 */
};

#define ICON_COUNT ((int)(sizeof ICONS / sizeof ICONS[0]))

static bool same_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

const char *tab_color_name(int index)
{
    if (index == 0)
        return "none";
    if (index < 1 || index > TAB_COLOR_COUNT)
        return nullptr;
    return COLORS[index - 1].name;
}

const char *tab_color_label(int index)
{
    if (index == 0)
        return N_("None");
    if (index < 1 || index > TAB_COLOR_COUNT)
        return nullptr;
    return COLORS[index - 1].label;
}

bool tab_color_rgb(int index, TabRgb *out)
{
    if (index < 1 || index > TAB_COLOR_COUNT || !out)
        return false;
    *out = COLORS[index - 1].rgb;
    return true;
}

int tab_color_parse(const char *name)
{
    if (!name || !name[0] || same_ci(name, "none"))
        return 0;
    for (int i = 0; i < TAB_COLOR_COUNT; i++)
        if (same_ci(name, COLORS[i].name))
            return i + 1;
    return -1;
}

int tab_icon_count(void)
{
    return ICON_COUNT;
}

const char *tab_icon_name(int index)
{
    return index >= 0 && index < ICON_COUNT ? ICONS[index].name : nullptr;
}

const char *tab_icon_glyph(int index)
{
    return index >= 0 && index < ICON_COUNT ? ICONS[index].glyph : nullptr;
}

int tab_icon_find(const char *glyph_or_name)
{
    if (!glyph_or_name || !glyph_or_name[0])
        return -1;
    for (int i = 0; i < ICON_COUNT; i++)
        if (strcmp(glyph_or_name, ICONS[i].glyph) == 0 || same_ci(glyph_or_name, ICONS[i].name))
            return i;
    return -1;
}

static int check(bool ok, const char *what)
{
    printf("%s  tab style: %s\n", ok ? "PASS" : "FAIL", what);
    return !ok;
}

int tab_style_selftest(void)
{
    TabRgb rgb;
    int failures = 0;

    failures += check(tab_color_parse("Blue") == 6 && tab_color_rgb(6, &rgb) && rgb.b == 247,
                      "colours parse by name, case-insensitively");
    failures += check(tab_color_parse("none") == 0 && tab_color_parse("") == 0 &&
                      tab_color_parse("mauve") == -1 && !tab_color_rgb(0, &rgb) &&
                      !tab_color_name(9),
                      "none is 0 and unknown colours are refused");
    failures += check(tab_icon_find("rocket") == 8 && tab_icon_find(tab_icon_glyph(8)) == 8 &&
                      tab_icon_find("nope") == -1 && strlen(tab_icon_glyph(0)) == 3,
                      "icons are found by name or glyph");
    return failures;
}
