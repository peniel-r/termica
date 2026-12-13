/*
 * termica - saved layout presets. See layout_presets.h.
 *
 * Strict C23.
 */
#include "layout_presets.h"

#include "layout.h"
#include "tomlc17.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fail(char *error, size_t cap, int line, const char *text)
{
    if (!error || !cap)
        return;
    if (line > 0)
        snprintf(error, cap, "line %d: %s", line, text);
    else
        snprintf(error, cap, "%s", text);
}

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

int layout_presets_find(const LayoutPresets *presets, const char *name)
{
    for (int i = 0; presets && name && i < presets->count; i++)
        if (same_ci(presets->items[i].name, name))
            return i;
    return -1;
}

bool layout_presets_set(LayoutPresets *presets, const char *name, const char *shape,
                        char *error, size_t error_cap)
{
    char reason[128];
    SplitNode *tree;
    int index;
    size_t len = name ? strlen(name) : 0;

    if (error && error_cap)
        error[0] = '\0';
    if (len == 0 || len >= LAYOUT_PRESET_NAME_MAX) {
        fail(error, error_cap, 0, "a preset name needs 1 to 47 characters");
        return false;
    }
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)name[i] < 0x20 || name[i] == 0x7f) {
            fail(error, error_cap, 0, "a preset name cannot contain control characters");
            return false;
        }
    if (!shape || strlen(shape) >= LAYOUT_PRESET_SHAPE_MAX) {
        fail(error, error_cap, 0, "the layout is too large to save");
        return false;
    }
    tree = layout_shape_parse(shape, reason, sizeof reason);
    if (!tree) {
        fail(error, error_cap, 0, reason);
        return false;
    }
    index = layout_presets_find(presets, name);
    if (index < 0) {
        if (presets->count == LAYOUT_PRESETS_MAX) {
            layout_free_tree(tree);
            fail(error, error_cap, 0, "there are already 32 saved layouts");
            return false;
        }
        index = presets->count++;
    }
    snprintf(presets->items[index].name, sizeof presets->items[index].name, "%s", name);
    snprintf(presets->items[index].shape, sizeof presets->items[index].shape, "%s", shape);
    presets->items[index].panes = layout_shape_leaves(tree);
    layout_free_tree(tree);
    return true;
}

bool layout_presets_remove(LayoutPresets *presets, const char *name)
{
    int index = layout_presets_find(presets, name);

    if (index < 0)
        return false;
    memmove(&presets->items[index], &presets->items[index + 1],
            (size_t)(presets->count - index - 1) * sizeof presets->items[0]);
    presets->count--;
    return true;
}

bool layout_presets_parse(const char *text, size_t len, LayoutPresets *out,
                          char *error, size_t error_cap)
{
    toml_result_t doc;
    toml_datum_t list;
    bool ok = false;

    memset(out, 0, sizeof *out);
    if (error && error_cap)
        error[0] = '\0';
    if (!text || len == 0)
        return true;
    if (len > INT_MAX) {
        fail(error, error_cap, 0, "the file is too large");
        return false;
    }
    doc = toml_parse(text, (int)len);
    if (!doc.ok) {
        fail(error, error_cap, 0, doc.errmsg);
        toml_free(doc);
        return false;
    }
    for (int i = 0; i < doc.toptab.u.tab.size; i++)
        if (strcmp(doc.toptab.u.tab.key[i], "preset") != 0) {
            fail(error, error_cap, doc.toptab.u.tab.value[i].lineno, "unknown key");
            goto done;
        }
    list = toml_get(doc.toptab, "preset");
    if (list.type == TOML_UNKNOWN) {
        ok = true;
        goto done;
    }
    if (list.type != TOML_ARRAY) {
        fail(error, error_cap, list.lineno, "presets must be written as [[preset]]");
        goto done;
    }
    for (int i = 0; i < list.u.arr.size; i++) {
        toml_datum_t item = list.u.arr.elem[i];
        toml_datum_t name, shape;
        char reason[160];

        if (item.type != TOML_TABLE) {
            fail(error, error_cap, item.lineno, "each [[preset]] must be a table");
            goto done;
        }
        for (int k = 0; k < item.u.tab.size; k++)
            if (strcmp(item.u.tab.key[k], "name") != 0 && strcmp(item.u.tab.key[k], "shape") != 0) {
                fail(error, error_cap, item.u.tab.value[k].lineno, "unknown key in [[preset]]");
                goto done;
            }
        name = toml_get(item, "name");
        shape = toml_get(item, "shape");
        if (name.type != TOML_STRING || shape.type != TOML_STRING) {
            fail(error, error_cap, item.lineno, "each [[preset]] needs name and shape strings");
            goto done;
        }
        if (layout_presets_find(out, name.u.s) >= 0) {
            fail(error, error_cap, name.lineno, "two presets have the same name");
            goto done;
        }
        if (!layout_presets_set(out, name.u.s, shape.u.s, reason, sizeof reason)) {
            fail(error, error_cap, shape.lineno, reason);
            goto done;
        }
    }
    ok = true;
done:
    toml_free(doc);
    if (!ok)
        memset(out, 0, sizeof *out);
    return ok;
}

static void quoted(char *out, size_t cap, size_t *len, const char *s)
{
    if (*len + 1 < cap)
        out[(*len)++] = '"';
    for (; *s && *len + 3 < cap; s++) {
        if (*s == '\\' || *s == '"')
            out[(*len)++] = '\\';
        out[(*len)++] = *s;
    }
    if (*len + 1 < cap)
        out[(*len)++] = '"';
    out[*len] = '\0';
}

char *layout_presets_format(const LayoutPresets *presets)
{
    static const char header[] =
        "# termica: saved layouts (save_layout_preset). Apply one from the\n"
        "# command palette as \"Layout: <name>\". A shape is p (a pane),\n"
        "# h(share,left,right) or v(share,top,bottom).\n";
    size_t cap = sizeof header + (size_t)presets->count *
                 (2 * LAYOUT_PRESET_NAME_MAX + LAYOUT_PRESET_SHAPE_MAX + 64);
    char *out = (char *)malloc(cap);
    size_t len;

    if (!out)
        return nullptr;
    len = (size_t)snprintf(out, cap, "%s", header);
    for (int i = 0; i < presets->count; i++) {
        len += (size_t)snprintf(out + len, cap - len, "\n[[preset]]\nname = ");
        quoted(out, cap, &len, presets->items[i].name);
        len += (size_t)snprintf(out + len, cap - len, "\nshape = ");
        quoted(out, cap, &len, presets->items[i].shape);
        len += (size_t)snprintf(out + len, cap - len, "\n");
    }
    return out;
}

static int check(bool ok, const char *what)
{
    printf("%s  layout presets: %s\n", ok ? "PASS" : "FAIL", what);
    return !ok;
}

int layout_presets_selftest(void)
{
    LayoutPresets p = {0}, back;
    char error[160];
    char *text;
    int failures = 0;

    failures += check(layout_presets_set(&p, "dev \"main\"", "h(0.60,p,v(0.50,p,p))", error,
                                         sizeof error) && p.items[0].panes == 3,
                      "a preset is saved with its pane count");
    failures += check(layout_presets_set(&p, "DEV \"MAIN\"", "h(0.50,p,p)", error, sizeof error) &&
                      p.count == 1 && p.items[0].panes == 2,
                      "saving under an existing name replaces it, case-insensitively");
    failures += check(!layout_presets_set(&p, "bad", "h(0.5,p", error, sizeof error) && error[0] &&
                      !layout_presets_set(&p, "", "p", error, sizeof error),
                      "a bad shape or an empty name is refused");
    layout_presets_set(&p, "solo", "p", error, sizeof error);
    text = layout_presets_format(&p);
    failures += check(text && layout_presets_parse(text, strlen(text), &back, error, sizeof error) &&
                      back.count == 2 && strcmp(back.items[0].name, "DEV \"MAIN\"") == 0 &&
                      strcmp(back.items[0].shape, "h(0.50,p,p)") == 0,
                      "presets round-trip through the file, quotes included");
    free(text);
    {
        static const char bad[] = "[[preset]]\nname = \"x\"\nshape = \"p\"\ncolour = 1\n";
        static const char dup[] = "[[preset]]\nname = \"x\"\nshape = \"p\"\n"
                                  "[[preset]]\nname = \"X\"\nshape = \"p\"\n";

        failures += check(!layout_presets_parse(bad, sizeof bad - 1, &back, error, sizeof error) &&
                          strstr(error, "line 4"), "unknown keys are reported with their line");
        failures += check(!layout_presets_parse(dup, sizeof dup - 1, &back, error, sizeof error),
                          "duplicate names are refused");
    }
    failures += check(layout_presets_remove(&p, "solo") && p.count == 1 &&
                      !layout_presets_remove(&p, "solo"), "a preset can be removed");
    return failures;
}
