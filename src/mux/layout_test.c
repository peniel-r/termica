/*
 * termica - layout model tests for IP-202 (pins, moves, presets, shapes).
 *
 * Strict C23.
 */
#include "layout.h"

#include <stdio.h>
#include <string.h>

static int check(bool ok, const char *what)
{
    printf("%s  layout: %s\n", ok ? "PASS" : "FAIL", what);
    return !ok;
}

static Tab *add_tab(Layout *l, Workspace *ws)
{
    Pane *p = layout_create_pane(l, 0, nullptr);

    return p ? layout_add_tab(l, ws, p) : nullptr;
}

static Pane *split(Layout *l, Tab *tab, SplitDir dir)
{
    Pane *p = layout_create_pane(l, 0, nullptr);

    return p && layout_split_pane(l, tab, tab->active_pane_id, dir, 0.5f, p) ? p : nullptr;
}

static void order(const Workspace *ws, char *out, size_t cap, Tab *const *named, int count)
{
    size_t len = 0;

    out[0] = '\0';
    for (int i = 0; i < ws->tab_count && len + 2 < cap; i++)
        for (int k = 0; k < count; k++)
            if (ws->tabs[i] == named[k]) {
                out[len++] = (char)('a' + k);
                out[len] = '\0';
            }
}

static int pins_and_moves(void)
{
    Layout l;
    Workspace *ws;
    Tab *t[4];
    char got[8];
    int failures = 0;

    layout_init(&l);
    ws = layout_add_workspace(&l, "w");
    for (int i = 0; i < 4; i++)
        t[i] = add_tab(&l, ws);
    ws->active_tab = 1;   /* b */

    failures += check(layout_set_tab_pinned(ws, 2, true) == 0 && layout_pinned_count(ws) == 1,
                      "pinning a tab moves it to the end of the pinned group");
    order(ws, got, sizeof got, t, 4);
    failures += check(strcmp(got, "cabd") == 0 && ws->tabs[ws->active_tab] == t[1],
                      "pinning keeps the order of the others and the active tab");
    failures += check(layout_set_tab_pinned(ws, 3, true) == 1, "a second pin goes after the first");
    order(ws, got, sizeof got, t, 4);
    failures += check(strcmp(got, "cdab") == 0, "pinned tabs come first");

    layout_move_tab(ws, 3, 0);
    order(ws, got, sizeof got, t, 4);
    failures += check(strcmp(got, "cdba") == 0,
                      "an unpinned tab cannot be moved into the pinned group");
    layout_move_tab(ws, 0, 3);
    order(ws, got, sizeof got, t, 4);
    failures += check(strcmp(got, "dcba") == 0,
                      "a pinned tab cannot be moved past the pinned group");

    failures += check(layout_set_tab_pinned(ws, 0, false) == 1 && layout_pinned_count(ws) == 1,
                      "unpinning moves the tab to the start of the unpinned group");
    order(ws, got, sizeof got, t, 4);
    failures += check(strcmp(got, "cdba") == 0 && ws->tabs[ws->active_tab] == t[1],
                      "unpinning keeps the active tab");

    t[0]->pinned = true;
    layout_normalize_pins(ws);
    order(ws, got, sizeof got, t, 4);
    failures += check(strcmp(got, "cadb") == 0, "normalizing puts loaded pinned tabs first");
    layout_free(&l, nullptr, nullptr);
    return failures;
}

static int pane_moves(void)
{
    Layout l;
    Workspace *ws;
    Tab *one, *two;
    Pane *a, *b;
    int failures = 0;

    layout_init(&l);
    ws = layout_add_workspace(&l, "w");
    one = add_tab(&l, ws);
    a = layout_find_pane(&l, one->active_pane_id);
    b = split(&l, one, SPLIT_LEFT_RIGHT);
    two = add_tab(&l, ws);

    failures += check(b && layout_detach_pane(&l, one, b->id) &&
                      layout_tab_pane_count(one) == 1 && one->active_pane_id == a->id &&
                      layout_find_pane(&l, b->id) == b,
                      "detaching keeps the pane and leaves the tab its sibling");
    failures += check(layout_split_pane(&l, two, two->active_pane_id, SPLIT_LEFT_RIGHT, 0.5f, b) &&
                      layout_tab_pane_count(two) == 2 && two->active_pane_id == b->id,
                      "a detached pane joins another tab");
    failures += check(layout_detach_pane(&l, one, a->id) && one->root == nullptr &&
                      layout_find_pane(&l, a->id) == a,
                      "detaching the only pane empties the tab but keeps the pane");
    {
        Tab *fresh = layout_add_tab(&l, ws, a);

        failures += check(fresh && fresh->active_pane_id == a->id,
                          "a detached pane can start a new tab");
    }
    failures += check(!layout_detach_pane(&l, two, 9999), "detaching an unknown pane fails");
    layout_remove_tab(&l, ws, 0, nullptr, nullptr);
    failures += check(l.pane_count == 3 && ws->tab_count == 2, "removing the emptied tab frees no pane");
    layout_free(&l, nullptr, nullptr);
    return failures;
}

static int equalize_and_rotate(void)
{
    Layout l;
    Workspace *ws;
    Tab *tab;
    uint32_t a, b, c;
    int failures = 0;

    layout_init(&l);
    ws = layout_add_workspace(&l, "w");
    tab = add_tab(&l, ws);
    a = tab->active_pane_id;
    b = split(&l, tab, SPLIT_LEFT_RIGHT)->id;
    c = split(&l, tab, SPLIT_LEFT_RIGHT)->id;   /* a | (b | c) */

    failures += check(layout_equalize(tab) && tab->root->ratio > 0.32f && tab->root->ratio < 0.34f &&
                      tab->root->second->ratio > 0.49f && tab->root->second->ratio < 0.51f,
                      "equalize gives three side-by-side panes a third each");
    failures += check(layout_rotate_panes(tab, 1) && tab->root->first->pane_id == c &&
                      tab->root->second->first->pane_id == a &&
                      tab->root->second->second->pane_id == b && tab->active_pane_id == c,
                      "rotate moves each pane one position on and focus stays with its pane");
    failures += check(layout_rotate_panes(tab, -1) && tab->root->first->pane_id == a,
                      "rotating back restores the order");
    layout_free(&l, nullptr, nullptr);
    return failures;
}

static int presets_and_shapes(void)
{
    Layout l;
    Workspace *ws;
    Tab *tab;
    SplitNode *shape;
    char text[256], error[128];
    int failures = 0;

    shape = layout_preset_shape(LAYOUT_PRESET_GRID, 4);
    failures += check(shape && layout_shape_format(shape, text, sizeof text) &&
                      strcmp(text, "v(0.50,h(0.50,p,p),h(0.50,p,p))") == 0, "2x2 grid shape");
    layout_free_tree(shape);
    shape = layout_preset_shape(LAYOUT_PRESET_GRID, 5);
    failures += check(shape && layout_shape_leaves(shape) == 5 &&
                      layout_shape_format(shape, text, sizeof text) &&
                      strcmp(text, "v(0.50,h(0.33,p,h(0.50,p,p)),h(0.50,p,p))") == 0,
                      "a grid of five has rows of three and two");
    layout_free_tree(shape);
    shape = layout_preset_shape(LAYOUT_PRESET_MAIN_STACK, 3);
    failures += check(shape && layout_shape_format(shape, text, sizeof text) &&
                      strcmp(text, "h(0.60,p,v(0.50,p,p))") == 0, "main + stack shape");
    layout_free_tree(shape);
    shape = layout_preset_shape(LAYOUT_PRESET_COLUMNS, 3);
    failures += check(shape && layout_shape_format(shape, text, sizeof text) &&
                      strcmp(text, "h(0.33,p,h(0.50,p,p))") == 0, "three columns shape");
    layout_free_tree(shape);

    shape = layout_shape_parse(" h(0.7, p , v(0.4,p,p)) ", error, sizeof error);
    failures += check(shape && layout_shape_leaves(shape) == 3 && shape->dir == SPLIT_LEFT_RIGHT &&
                      shape->second->dir == SPLIT_TOP_BOTTOM && shape->second->ratio < 0.41f,
                      "a saved shape parses");
    layout_init(&l);
    ws = layout_add_workspace(&l, "w");
    tab = add_tab(&l, ws);
    {
        uint32_t a = tab->active_pane_id;
        uint32_t b = split(&l, tab, SPLIT_TOP_BOTTOM)->id;
        uint32_t c = split(&l, tab, SPLIT_TOP_BOTTOM)->id;

        tab->active_pane_id = b;
        tab->zoomed_pane_id = b;
        failures += check(layout_apply_shape(tab, shape) && tab->root->first->pane_id == b &&
                          tab->root->second->first->pane_id == a &&
                          tab->root->second->second->pane_id == c &&
                          tab->active_pane_id == b && tab->zoomed_pane_id == 0 &&
                          tab->root->first->parent == tab->root,
                          "applying a shape puts the focused pane first and keeps the rest in order");
        (void)c;
    }
    layout_free_tree(shape);
    shape = layout_preset_shape(LAYOUT_PRESET_GRID, 4);
    failures += check(!layout_apply_shape(tab, shape), "a shape with a different pane count is refused");
    layout_free_tree(shape);
    layout_free(&l, nullptr, nullptr);

    failures += check(!layout_shape_parse("h(0.95,p,p)", error, sizeof error) &&
                      strstr(error, "between 0.1 and 0.9"), "a share outside 0.1-0.9 is refused");
    failures += check(!layout_shape_parse("h(0.5,p)", error, sizeof error) && error[0],
                      "a split with one side is refused");
    failures += check(!layout_shape_parse("p p", error, sizeof error) && error[0],
                      "trailing text is refused");
    return failures;
}

int layout_selftest(void)
{
    return pins_and_moves() + pane_moves() + equalize_and_rotate() + presets_and_shapes();
}
