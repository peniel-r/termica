/*
 * termica - binary-tree split panes, tabs, and workspaces. See layout.h.
 */
#include "layout.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float clamp_ratio(float r)
{
    if (r < LAYOUT_MIN_RATIO)
        return LAYOUT_MIN_RATIO;
    if (r > LAYOUT_MAX_RATIO)
        return LAYOUT_MAX_RATIO;
    return r;
}

static SplitNode *alloc_leaf(uint32_t pane_id, SplitNode *parent)
{
    SplitNode *node = (SplitNode *)calloc(1, sizeof *node);

    if (!node)
        return NULL;
    node->kind = SPLIT_NODE_LEAF;
    node->ratio = 0.5f;
    node->pane_id = pane_id;
    node->parent = parent;
    return node;
}

static SplitNode *find_leaf(SplitNode *node, uint32_t pane_id)
{
    SplitNode *found;

    if (!node)
        return NULL;
    if (node->kind == SPLIT_NODE_LEAF)
        return node->pane_id == pane_id ? node : NULL;
    found = find_leaf(node->first, pane_id);
    return found ? found : find_leaf(node->second, pane_id);
}

static uint32_t first_leaf_pane_id(const SplitNode *node)
{
    while (node && node->kind == SPLIT_NODE_BRANCH)
        node = node->first ? node->first : node->second;
    return node ? node->pane_id : 0;
}

static void free_pane_record(Layout *l, uint32_t pane_id,
                             LayoutPaneFreeFn free_pane_session, void *ctx)
{
    int i;

    for (i = 0; i < l->pane_count; i++) {
        if (l->panes[i] && l->panes[i]->id == pane_id) {
            Pane *p = l->panes[i];
            int j;

            if (free_pane_session)
                free_pane_session(p, ctx);
            free(p);
            for (j = i; j + 1 < l->pane_count; j++)
                l->panes[j] = l->panes[j + 1];
            l->pane_count--;
            l->panes[l->pane_count] = NULL;
            return;
        }
    }
}

static void free_tree_panes(Layout *l, SplitNode *node,
                            LayoutPaneFreeFn free_pane_session, void *ctx)
{
    if (!node)
        return;
    if (node->kind == SPLIT_NODE_LEAF) {
        free_pane_record(l, node->pane_id, free_pane_session, ctx);
    } else {
        free_tree_panes(l, node->first, free_pane_session, ctx);
        free_tree_panes(l, node->second, free_pane_session, ctx);
    }
}

void layout_free_tree(SplitNode *node)
{
    if (!node)
        return;
    if (node->kind == SPLIT_NODE_BRANCH) {
        layout_free_tree(node->first);
        layout_free_tree(node->second);
    }
    free(node);
}

void layout_init(Layout *l)
{
    if (!l)
        return;
    memset(l, 0, sizeof *l);
    l->next_id = 1;
}

void layout_free(Layout *l, LayoutPaneFreeFn free_pane_session, void *ctx)
{
    int wi;
    int pi;

    if (!l)
        return;
    for (wi = 0; wi < l->workspace_count; wi++) {
        Workspace *ws = l->workspaces[wi];
        int ti;

        if (!ws)
            continue;
        for (ti = 0; ti < ws->tab_count; ti++) {
            Tab *tab = ws->tabs[ti];
            if (!tab)
                continue;
            free_tree_panes(l, tab->root, free_pane_session, ctx);
            layout_free_tree(tab->root);
            free(tab);
        }
        free(ws);
    }
    /* Defensive cleanup of any orphaned panes not attached to a tab tree. */
    for (pi = 0; pi < l->pane_count; pi++) {
        Pane *p = l->panes[pi];
        if (!p)
            continue;
        if (free_pane_session)
            free_pane_session(p, ctx);
        free(p);
    }
    memset(l, 0, sizeof *l);
    l->next_id = 1;
}

Pane *layout_find_pane(const Layout *l, uint32_t pane_id)
{
    int i;

    if (!l || pane_id == 0)
        return NULL;
    for (i = 0; i < l->pane_count; i++) {
        if (l->panes[i] && l->panes[i]->id == pane_id)
            return l->panes[i];
    }
    return NULL;
}

Workspace *layout_active_workspace(const Layout *l)
{
    if (!l || l->workspace_count <= 0)
        return NULL;
    if (l->active_workspace < 0 || l->active_workspace >= l->workspace_count)
        return l->workspaces[0];
    return l->workspaces[l->active_workspace];
}

Tab *layout_active_tab(const Layout *l)
{
    Workspace *ws = layout_active_workspace(l);

    if (!ws || ws->tab_count <= 0)
        return NULL;
    if (ws->active_tab < 0 || ws->active_tab >= ws->tab_count)
        return ws->tabs[0];
    return ws->tabs[ws->active_tab];
}

Pane *layout_active_pane(const Layout *l)
{
    Tab *tab = layout_active_tab(l);

    if (!tab)
        return NULL;
    return layout_find_pane(l, tab->active_pane_id);
}

Workspace *layout_add_workspace(Layout *l, const char *name)
{
    Workspace *ws;

    if (!l || l->next_id == UINT32_MAX || l->workspace_count >= LAYOUT_MAX_WORKSPACES)
        return NULL;
    ws = (Workspace *)calloc(1, sizeof *ws);
    if (!ws)
        return NULL;
    ws->id = l->next_id++;
    if (name && name[0]) {
        snprintf(ws->name, sizeof ws->name, "%s", name);
    } else if (l->workspace_count == 0) {
        snprintf(ws->name, sizeof ws->name, "main");
    } else {
        snprintf(ws->name, sizeof ws->name, "ws-%d", l->workspace_count + 1);
    }
    l->workspaces[l->workspace_count] = ws;
    l->active_workspace = l->workspace_count;
    l->workspace_count++;
    return ws;
}

bool layout_remove_workspace(Layout *l, int ws_index,
                             LayoutPaneFreeFn free_pane_session, void *ctx)
{
    Workspace *ws;
    int ti;
    int i;

    if (!l || ws_index < 0 || ws_index >= l->workspace_count)
        return false;
    ws = l->workspaces[ws_index];
    for (ti = 0; ti < ws->tab_count; ti++) {
        Tab *tab = ws->tabs[ti];
        if (!tab)
            continue;
        free_tree_panes(l, tab->root, free_pane_session, ctx);
        layout_free_tree(tab->root);
        free(tab);
    }
    free(ws);
    for (i = ws_index; i + 1 < l->workspace_count; i++)
        l->workspaces[i] = l->workspaces[i + 1];
    l->workspace_count--;
    l->workspaces[l->workspace_count] = NULL;
    if (l->workspace_count == 0)
        l->active_workspace = 0;
    else if (l->active_workspace >= l->workspace_count)
        l->active_workspace = l->workspace_count - 1;
    else if (ws_index < l->active_workspace)
        l->active_workspace--;
    return true;
}

static bool pane_attached(const Layout *l, uint32_t id)
{
    for (int w = 0; w < l->workspace_count; ++w) {
        const Workspace *ws = l->workspaces[w];
        for (int t = 0; t < ws->tab_count; ++t)
            if (find_leaf(ws->tabs[t]->root, id))
                return true;
    }
    return false;
}

bool layout_discard_unattached_pane(Layout *l, uint32_t id,
                                    LayoutPaneFreeFn release, void *ctx)
{
    if (!l || !layout_find_pane(l, id) || pane_attached(l, id))
        return false;
    free_pane_record(l, id, release, ctx);
    return true;
}

Pane *layout_create_pane(Layout *l, uint32_t forced_id, struct Session *session)
{
    Pane *p;
    uint32_t id;

    if (!l || l->next_id == UINT32_MAX || l->pane_count >= LAYOUT_MAX_PANES)
        return NULL;
    if (forced_id != 0) {
        if (forced_id < l->next_id || forced_id == UINT32_MAX ||
            layout_find_pane(l, forced_id))
            return NULL;
        id = forced_id;
        if (l->next_id <= id)
            l->next_id = id + 1;
    } else {
        id = l->next_id++;
    }
    p = (Pane *)calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->id = id;
    p->session = session;
    l->panes[l->pane_count++] = p;
    return p;
}

Tab *layout_add_tab(Layout *l, Workspace *ws, Pane *initial_pane)
{
    Tab *tab;

    if (!l || !ws || !initial_pane || l->next_id == UINT32_MAX || ws->tab_count >= LAYOUT_MAX_TABS ||
        layout_find_pane(l, initial_pane->id) != initial_pane ||
        pane_attached(l, initial_pane->id))
        return NULL;
    tab = (Tab *)calloc(1, sizeof *tab);
    if (!tab)
        return NULL;
    tab->id = l->next_id++;
    tab->root = alloc_leaf(initial_pane->id, NULL);
    if (!tab->root) {
        free(tab);
        return NULL;
    }
    tab->active_pane_id = initial_pane->id;
    tab->zoomed_pane_id = 0;
    ws->tabs[ws->tab_count] = tab;
    ws->active_tab = ws->tab_count;
    ws->tab_count++;
    return tab;
}

int layout_pinned_count(const Workspace *ws)
{
    int n = 0;

    while (ws && n < ws->tab_count && ws->tabs[n]->pinned)
        n++;
    return n;
}

bool layout_move_tab(Workspace *ws, int from, int to)
{
    Tab *moving;
    Tab *active;
    int pinned;

    if (!ws || from < 0 || from >= ws->tab_count)
        return false;
    pinned = layout_pinned_count(ws);
    if (ws->tabs[from]->pinned && from < pinned) {
        if (to >= pinned)
            to = pinned - 1;
    } else if (to < pinned) {
        to = pinned;
    }
    if (to < 0)
        to = 0;
    if (to >= ws->tab_count)
        to = ws->tab_count - 1;
    if (from == to)
        return true;
    active = ws->active_tab >= 0 && ws->active_tab < ws->tab_count
           ? ws->tabs[ws->active_tab] : NULL;
    moving = ws->tabs[from];
    if (from < to)
        memmove(&ws->tabs[from], &ws->tabs[from + 1],
                (size_t)(to - from) * sizeof ws->tabs[0]);
    else
        memmove(&ws->tabs[to + 1], &ws->tabs[to],
                (size_t)(from - to) * sizeof ws->tabs[0]);
    ws->tabs[to] = moving;
    for (int i = 0; active && i < ws->tab_count; i++)
        if (ws->tabs[i] == active)
            ws->active_tab = i;
    return true;
}

int layout_set_tab_pinned(Workspace *ws, int index, bool pinned)
{
    Tab *tab;
    int target;

    if (!ws || index < 0 || index >= ws->tab_count)
        return -1;
    tab = ws->tabs[index];
    if (tab->pinned == pinned)
        return index;
    /* Unpinned first, so the tab is outside the pinned run while it moves. */
    target = pinned ? layout_pinned_count(ws) : layout_pinned_count(ws) - 1;
    tab->pinned = false;
    if (pinned) {
        layout_move_tab(ws, index, target);
        for (int i = 0; i < ws->tab_count; i++)
            if (ws->tabs[i] == tab)
                index = i;
        tab->pinned = true;
        return index;
    }
    /* Leaving the pinned run: shift it to just after the other pins. */
    {
        Tab *active = ws->active_tab >= 0 && ws->active_tab < ws->tab_count
                    ? ws->tabs[ws->active_tab] : NULL;

        memmove(&ws->tabs[index], &ws->tabs[index + 1],
                (size_t)(target - index) * sizeof ws->tabs[0]);
        ws->tabs[target] = tab;
        for (int i = 0; active && i < ws->tab_count; i++)
            if (ws->tabs[i] == active)
                ws->active_tab = i;
    }
    return target;
}

void layout_normalize_pins(Workspace *ws)
{
    Tab *order[LAYOUT_MAX_TABS];
    Tab *active;
    int n = 0;

    if (!ws)
        return;
    active = ws->active_tab >= 0 && ws->active_tab < ws->tab_count
           ? ws->tabs[ws->active_tab] : NULL;
    for (int i = 0; i < ws->tab_count; i++)
        if (ws->tabs[i]->pinned)
            order[n++] = ws->tabs[i];
    for (int i = 0; i < ws->tab_count; i++)
        if (!ws->tabs[i]->pinned)
            order[n++] = ws->tabs[i];
    memcpy(ws->tabs, order, (size_t)n * sizeof order[0]);
    for (int i = 0; active && i < n; i++)
        if (ws->tabs[i] == active)
            ws->active_tab = i;
}

bool layout_remove_tab(Layout *l, Workspace *ws, int tab_index,
                       LayoutPaneFreeFn free_pane_session, void *ctx)
{
    Tab *tab;
    int i;

    if (!l || !ws || tab_index < 0 || tab_index >= ws->tab_count)
        return false;
    tab = ws->tabs[tab_index];
    if (tab) {
        free_tree_panes(l, tab->root, free_pane_session, ctx);
        layout_free_tree(tab->root);
        free(tab);
    }
    for (i = tab_index; i + 1 < ws->tab_count; i++)
        ws->tabs[i] = ws->tabs[i + 1];
    ws->tab_count--;
    ws->tabs[ws->tab_count] = NULL;
    if (ws->tab_count == 0)
        ws->active_tab = 0;
    else if (ws->active_tab >= ws->tab_count)
        ws->active_tab = ws->tab_count - 1;
    else if (tab_index < ws->active_tab)
        ws->active_tab--;
    return true;
}

bool layout_split_pane(Layout *l, Tab *tab, uint32_t target_pane_id,
                       SplitDir dir, float ratio, Pane *new_pane)
{
    SplitNode *leaf;
    SplitNode *first;
    SplitNode *second;

    if (!l || !tab || !tab->root || !new_pane ||
        layout_find_pane(l, new_pane->id) != new_pane ||
        pane_attached(l, new_pane->id) ||
        (dir != SPLIT_LEFT_RIGHT && dir != SPLIT_TOP_BOTTOM) || ratio != ratio)
        return false;
    leaf = find_leaf(tab->root, target_pane_id);
    if (!leaf)
        return false;
    first = alloc_leaf(leaf->pane_id, leaf);
    second = alloc_leaf(new_pane->id, leaf);
    if (!first || !second) {
        free(first);
        free(second);
        return false;
    }
    leaf->kind = SPLIT_NODE_BRANCH;
    leaf->dir = dir;
    leaf->ratio = clamp_ratio(ratio);
    leaf->pane_id = 0;
    leaf->first = first;
    leaf->second = second;

    tab->zoomed_pane_id = 0;
    tab->active_pane_id = new_pane->id;
    return true;
}

/* Unlink `leaf` from `tab`'s tree. Returns false when the tab is now empty. */
static bool unlink_leaf(Tab *tab, SplitNode *leaf, uint32_t pane_id)
{
    SplitNode *parent;
    SplitNode *sibling;
    SplitNode *grand;

    parent = leaf->parent;
    if (!parent) {
        free(leaf);
        tab->root = NULL;
        tab->active_pane_id = 0;
        tab->zoomed_pane_id = 0;
        return false;
    }

    sibling = (parent->first == leaf) ? parent->second : parent->first;
    grand = parent->parent;
    if (!grand) {
        tab->root = sibling;
        sibling->parent = NULL;
    } else {
        if (grand->first == parent)
            grand->first = sibling;
        else
            grand->second = sibling;
        sibling->parent = grand;
    }
    free(leaf);
    free(parent);

    if (tab->active_pane_id == pane_id)
        tab->active_pane_id = first_leaf_pane_id(sibling);
    if (tab->zoomed_pane_id == pane_id || layout_tab_pane_count(tab) <= 1)
        tab->zoomed_pane_id = 0;
    return true;
}

bool layout_close_pane(Layout *l, Tab *tab, uint32_t pane_id,
                       LayoutPaneFreeFn free_pane_session, void *ctx)
{
    SplitNode *leaf;

    if (!l || !tab || !tab->root)
        return false;
    leaf = find_leaf(tab->root, pane_id);
    if (!leaf)
        return layout_tab_pane_count(tab) > 0;
    free_pane_record(l, pane_id, free_pane_session, ctx);
    return unlink_leaf(tab, leaf, pane_id);
}

bool layout_detach_pane(Layout *l, Tab *tab, uint32_t pane_id)
{
    SplitNode *leaf;

    if (!l || !tab || !tab->root || !layout_find_pane(l, pane_id))
        return false;
    leaf = find_leaf(tab->root, pane_id);
    if (!leaf)
        return false;
    (void)unlink_leaf(tab, leaf, pane_id);
    return true;
}

/* ---- IP-202: equalize, rotate, presets and shapes ------------------------ */

static int axis_weight(const SplitNode *node, SplitDir dir)
{
    if (node->kind == SPLIT_NODE_LEAF || node->dir != dir)
        return 1;
    return axis_weight(node->first, dir) + axis_weight(node->second, dir);
}

static void equalize_node(SplitNode *node)
{
    if (!node || node->kind == SPLIT_NODE_LEAF)
        return;
    int a = axis_weight(node->first, node->dir);
    int b = axis_weight(node->second, node->dir);
    node->ratio = clamp_ratio((float)a / (float)(a + b));
    equalize_node(node->first);
    equalize_node(node->second);
}

bool layout_equalize(Tab *tab)
{
    if (!tab || !tab->root || tab->root->kind == SPLIT_NODE_LEAF)
        return false;
    equalize_node(tab->root);
    return true;
}

static void collect_leaf_nodes(SplitNode *node, SplitNode **out, int *count, int max)
{
    if (!node)
        return;
    if (node->kind == SPLIT_NODE_LEAF) {
        if (*count < max)
            out[(*count)++] = node;
        return;
    }
    collect_leaf_nodes(node->first, out, count, max);
    collect_leaf_nodes(node->second, out, count, max);
}

bool layout_rotate_panes(Tab *tab, int delta)
{
    SplitNode *leaves[LAYOUT_MAX_PANES];
    uint32_t ids[LAYOUT_MAX_PANES];
    int n = 0;

    if (!tab || !tab->root)
        return false;
    collect_leaf_nodes(tab->root, leaves, &n, LAYOUT_MAX_PANES);
    if (n < 2)
        return false;
    delta %= n;
    if (delta < 0)
        delta += n;
    for (int i = 0; i < n; i++)
        ids[(i + delta) % n] = leaves[i]->pane_id;
    for (int i = 0; i < n; i++)
        leaves[i]->pane_id = ids[i];
    return true;
}

int layout_preset_min_panes(LayoutPreset preset)
{
    switch (preset) {
    case LAYOUT_PRESET_GRID:       return 4;
    case LAYOUT_PRESET_MAIN_STACK: return 2;
    case LAYOUT_PRESET_COLUMNS:    return 3;
    default:                       return 1;
    }
}

static SplitNode *branch(SplitDir dir, float ratio, SplitNode *a, SplitNode *b)
{
    SplitNode *node;

    if (!a || !b || !(node = (SplitNode *)calloc(1, sizeof *node))) {
        layout_free_tree(a);
        layout_free_tree(b);
        return NULL;
    }
    node->kind = SPLIT_NODE_BRANCH;
    node->dir = dir;
    node->ratio = clamp_ratio(ratio);
    node->first = a;
    node->second = b;
    a->parent = node;
    b->parent = node;
    return node;
}

/* `count` panes in a row (or column) with equal shares, slots from `slot`. */
static SplitNode *chain(SplitDir dir, int slot, int count)
{
    if (count <= 1)
        return alloc_leaf((uint32_t)slot, NULL);
    return branch(dir, 1.0f / (float)count, alloc_leaf((uint32_t)slot, NULL),
                  chain(dir, slot + 1, count - 1));
}

/* Rows of `per_row` panes; the last row takes what is left. */
static SplitNode *rows_of(int slot, int remaining, int per_row)
{
    int here = remaining < per_row ? remaining : per_row;
    int rows_left = (remaining + per_row - 1) / per_row;

    if (rows_left <= 1)
        return chain(SPLIT_LEFT_RIGHT, slot, here);
    return branch(SPLIT_TOP_BOTTOM, 1.0f / (float)rows_left,
                  chain(SPLIT_LEFT_RIGHT, slot, here),
                  rows_of(slot + here, remaining - here, per_row));
}

SplitNode *layout_preset_shape(LayoutPreset preset, int panes)
{
    int cols = 1;

    if (panes < 1 || panes > LAYOUT_MAX_PANES)
        return NULL;
    switch (preset) {
    case LAYOUT_PRESET_GRID:
        while (cols * cols < panes)
            cols++;
        return rows_of(0, panes, cols);
    case LAYOUT_PRESET_MAIN_STACK:
        if (panes == 1)
            return alloc_leaf(0, NULL);
        return branch(SPLIT_LEFT_RIGHT, 0.6f, alloc_leaf(0, NULL),
                      chain(SPLIT_TOP_BOTTOM, 1, panes - 1));
    case LAYOUT_PRESET_COLUMNS:
        return chain(SPLIT_LEFT_RIGHT, 0, panes);
    default:
        return NULL;
    }
}

int layout_shape_leaves(const SplitNode *shape)
{
    if (!shape)
        return 0;
    if (shape->kind == SPLIT_NODE_LEAF)
        return 1;
    return layout_shape_leaves(shape->first) + layout_shape_leaves(shape->second);
}

SplitNode *layout_tree_clone(const SplitNode *node, SplitNode *parent)
{
    SplitNode *copy;

    if (!node || !(copy = (SplitNode *)calloc(1, sizeof *copy)))
        return NULL;
    copy->kind = node->kind;
    copy->dir = node->dir;
    copy->ratio = node->ratio;
    copy->pane_id = node->pane_id;
    copy->parent = parent;
    if (node->kind == SPLIT_NODE_BRANCH) {
        copy->first = layout_tree_clone(node->first, copy);
        copy->second = layout_tree_clone(node->second, copy);
        if (!copy->first || !copy->second) {
            layout_free_tree(copy);
            return NULL;
        }
    }
    return copy;
}

bool layout_apply_shape(Tab *tab, const SplitNode *shape)
{
    SplitNode *old[LAYOUT_MAX_PANES];
    SplitNode *slots[LAYOUT_MAX_PANES];
    uint32_t ids[LAYOUT_MAX_PANES];
    SplitNode *next;
    int n = 0, m = 0, k = 0;

    if (!tab || !tab->root || !shape)
        return false;
    collect_leaf_nodes(tab->root, old, &n, LAYOUT_MAX_PANES);
    if (layout_shape_leaves(shape) != n || !(next = layout_tree_clone(shape, NULL)))
        return false;
    collect_leaf_nodes(next, slots, &m, LAYOUT_MAX_PANES);
    ids[k++] = tab->active_pane_id;
    for (int i = 0; i < n; i++)
        if (old[i]->pane_id != tab->active_pane_id && k < n)
            ids[k++] = old[i]->pane_id;
    if (k != n) {
        layout_free_tree(next);
        return false;
    }
    for (int i = 0; i < m; i++)
        slots[i]->pane_id = ids[i];
    layout_free_tree(tab->root);
    tab->root = next;
    tab->zoomed_pane_id = 0;
    return true;
}

static bool format_node(const SplitNode *node, char *out, size_t cap, size_t *len)
{
    int n;

    if (node->kind == SPLIT_NODE_LEAF)
        n = snprintf(out + *len, cap - *len, "p");
    else
        n = snprintf(out + *len, cap - *len, "%c(%.2f,",
                     node->dir == SPLIT_LEFT_RIGHT ? 'h' : 'v', (double)node->ratio);
    if (n < 0 || (size_t)n >= cap - *len)
        return false;
    *len += (size_t)n;
    if (node->kind == SPLIT_NODE_LEAF)
        return true;
    if (!format_node(node->first, out, cap, len) || *len + 2 >= cap)
        return false;
    out[(*len)++] = ',';
    if (!format_node(node->second, out, cap, len) || *len + 2 >= cap)
        return false;
    out[(*len)++] = ')';
    out[*len] = '\0';
    return true;
}

bool layout_shape_format(const SplitNode *shape, char *out, size_t cap)
{
    size_t len = 0;

    if (!shape || !out || cap < 2)
        return false;
    out[0] = '\0';
    return format_node(shape, out, cap, &len);
}

typedef struct ShapeParser {
    const char *p;
    int         leaves;
    char       *error;
    size_t      error_cap;
} ShapeParser;

static void skip_space(ShapeParser *s)
{
    while (*s->p == ' ' || *s->p == '\t')
        s->p++;
}

static SplitNode *shape_fail(ShapeParser *s, const char *what)
{
    if (s->error && s->error_cap && !s->error[0])
        snprintf(s->error, s->error_cap, "%s", what);
    return NULL;
}

static SplitNode *parse_node(ShapeParser *s, int depth)
{
    char kind;
    char *end;
    double ratio;
    SplitNode *a, *b;

    skip_space(s);
    kind = *s->p;
    if (depth > 32)
        return shape_fail(s, "the layout is nested too deeply");
    if (kind == 'p') {
        s->p++;
        if (++s->leaves > LAYOUT_MAX_PANES)
            return shape_fail(s, "the layout has too many panes");
        return alloc_leaf(0, NULL);
    }
    if (kind != 'h' && kind != 'v')
        return shape_fail(s, "expected p, h( or v(");
    s->p++;
    skip_space(s);
    if (*s->p++ != '(')
        return shape_fail(s, "expected ( after h or v");
    ratio = strtod(s->p, &end);
    if (end == s->p || !(ratio >= LAYOUT_MIN_RATIO - 1e-6 && ratio <= LAYOUT_MAX_RATIO + 1e-6))
        return shape_fail(s, "a split share must be between 0.1 and 0.9");
    s->p = end;
    skip_space(s);
    if (*s->p++ != ',')
        return shape_fail(s, "expected , after the share");
    if (!(a = parse_node(s, depth + 1)))
        return NULL;
    skip_space(s);
    if (*s->p++ != ',') {
        layout_free_tree(a);
        return shape_fail(s, "expected , between the two sides");
    }
    if (!(b = parse_node(s, depth + 1))) {
        layout_free_tree(a);
        return NULL;
    }
    skip_space(s);
    if (*s->p++ != ')') {
        layout_free_tree(a);
        layout_free_tree(b);
        return shape_fail(s, "expected )");
    }
    return branch(kind == 'h' ? SPLIT_LEFT_RIGHT : SPLIT_TOP_BOTTOM, (float)ratio, a, b);
}

SplitNode *layout_shape_parse(const char *text, char *error, size_t error_cap)
{
    ShapeParser s = { text, 0, error, error_cap };
    SplitNode *root;

    if (error && error_cap)
        error[0] = '\0';
    if (!text)
        return shape_fail(&s, "empty layout");
    root = parse_node(&s, 0);
    if (!root)
        return NULL;
    skip_space(&s);
    if (*s.p) {
        layout_free_tree(root);
        return shape_fail(&s, "unexpected text after the layout");
    }
    /* Slots in tree order. */
    {
        SplitNode *leaves[LAYOUT_MAX_PANES];
        int n = 0;

        collect_leaf_nodes(root, leaves, &n, LAYOUT_MAX_PANES);
        for (int i = 0; i < n; i++)
            leaves[i]->pane_id = (uint32_t)i;
    }
    return root;
}

static void assign_pane_rect(Pane *p, int x, int y, int w, int h,
                             int pad, int card_radius,
                             int cell_w, int cell_h)
{
    int cols;
    int rows;
    int left;
    int right;
    int top;
    int bottom;
    int avail_w;
    int avail_h;

    if (!p)
        return;
    if (w <= 0 || h <= 0)
        return;
    p->x = x;
    p->y = y;
    p->w = w;
    p->h = h;
    p->visible = true;

    if (pad < 0)
        pad = 0;

    left = right = top = bottom = pad;
    if (left + right >= w)
        left = right = 0;
    if (top + bottom >= h)
        top = bottom = 0;
    avail_w = w - left - right;
    avail_h = h - top - bottom;
    if (avail_w < 1)
        avail_w = 1;
    if (avail_h < 1)
        avail_h = 1;

    p->grid_left = x + left;
    p->grid_top = y + top;
    p->content_w = avail_w;
    p->content_h = avail_h;
    p->card_radius = card_radius;

    if (cell_w > 0 && cell_h > 0) {
        cols = avail_w / cell_w;
        rows = avail_h / cell_h;
        if (cols < 1)
            cols = 1;
        if (rows < 1)
            rows = 1;
    } else {
        cols = 80;
        rows = 24;
    }
    p->columns = cols;
    p->rows = rows;
}

static void hide_tree_panes(const Layout *l, SplitNode *node)
{
    if (!node)
        return;
    node->div_x = node->div_y = node->div_w = node->div_h = 0;
    node->div_span = 0;
    if (node->kind == SPLIT_NODE_LEAF) {
        Pane *p = layout_find_pane(l, node->pane_id);
        if (p) {
            p->visible = false;
            p->x = p->y = p->w = p->h = 0;
            p->content_w = p->content_h = 0;
            p->card_radius = 0;
        }
        return;
    }
    hide_tree_panes(l, node->first);
    hide_tree_panes(l, node->second);
}

static void compute_node(const Layout *l, SplitNode *node, int x, int y,
                         int w, int h, int gutter_px, int inner_pad,
                         int card_radius, int cell_w, int cell_h,
                         uint32_t focus)
{
    if (!node)
        return;
    if (w <= 0 || h <= 0)
        return;
    if (node->kind == SPLIT_NODE_LEAF) {
        Pane *p = layout_find_pane(l, node->pane_id);
        node->div_x = node->div_y = node->div_w = node->div_h = 0;
        assign_pane_rect(p, x, y, w, h, inner_pad, card_radius,
                         cell_w, cell_h);
        return;
    }

    int extent = node->dir == SPLIT_LEFT_RIGHT ? w : h;
    if (extent < 2) {
        SplitNode *shown = find_leaf(node->second, focus) ? node->second : node->first;
        compute_node(l, shown, x, y, w, h, gutter_px, inner_pad,
                     card_radius, cell_w, cell_h, focus);
        return;
    }
    if (gutter_px < 0)
        gutter_px = 0;
    int max_gutter = extent - 2;
    if (max_gutter < 0)
        max_gutter = 0;
    if (gutter_px > max_gutter)
        gutter_px = max_gutter;
    node->div_span = extent - gutter_px;

    if (node->dir == SPLIT_LEFT_RIGHT) {
        int usable = w - gutter_px;
        int first_w;
        int second_w;

        first_w = (int)((float)usable * clamp_ratio(node->ratio) + 0.5f);
        if (first_w < 1)
            first_w = 1;
        if (first_w >= usable)
            first_w = usable - 1;
        second_w = usable - first_w;

        node->div_x = x + first_w;
        node->div_y = y;
        node->div_w = gutter_px;
        node->div_h = h;

        compute_node(l, node->first, x, y, first_w, h, gutter_px, inner_pad,
                     card_radius, cell_w, cell_h, focus);
        compute_node(l, node->second, x + first_w + gutter_px, y, second_w,
                     h, gutter_px, inner_pad, card_radius,
                     cell_w, cell_h, focus);
    } else {
        int usable = h - gutter_px;
        int first_h;
        int second_h;

        first_h = (int)((float)usable * clamp_ratio(node->ratio) + 0.5f);
        if (first_h < 1)
            first_h = 1;
        if (first_h >= usable)
            first_h = usable - 1;
        second_h = usable - first_h;

        node->div_x = x;
        node->div_y = y + first_h;
        node->div_w = w;
        node->div_h = gutter_px;

        compute_node(l, node->first, x, y, w, first_h, gutter_px, inner_pad,
                     card_radius, cell_w, cell_h, focus);
        compute_node(l, node->second, x, y + first_h + gutter_px, w,
                     second_h, gutter_px, inner_pad, card_radius,
                     cell_w, cell_h, focus);
    }
}

void layout_compute_ex(const Layout *l, Tab *tab, int area_x, int area_y,
                       int area_w, int area_h, int divider_px,
                       int cell_w, int cell_h,
                       const LayoutPaneStyle *style)
{
    int inner_pad;
    int gutter_px;
    int card_radius;
    bool split;
    bool cards;

    if (!l || !tab || !tab->root)
        return;
    split = tab->root->kind == SPLIT_NODE_BRANCH;
    cards = split && style && style->cards;
    if (cards) {
        gutter_px = style->gutter_px;
        inner_pad = style->padding_px;
        card_radius = style->corner_radius;
    } else {
        gutter_px = divider_px;
        inner_pad = split ? 4 : 0;
        card_radius = 0;
    }
    if (gutter_px < 1 && !cards)
        gutter_px = 1;
    hide_tree_panes(l, tab->root);

    if (tab->zoomed_pane_id != 0) {
        Pane *zoomed = layout_find_pane(l, tab->zoomed_pane_id);
        if (zoomed && find_leaf(tab->root, tab->zoomed_pane_id)) {
            assign_pane_rect(zoomed, area_x, area_y, area_w, area_h,
                             cards ? inner_pad : 0, card_radius,
                             cell_w, cell_h);
            return;
        }
        tab->zoomed_pane_id = 0;
    }

    compute_node(l, tab->root, area_x, area_y, area_w, area_h,
                 gutter_px, inner_pad, card_radius,
                 cell_w, cell_h, tab->active_pane_id);
}

void layout_compute(const Layout *l, Tab *tab, int area_x, int area_y,
                    int area_w, int area_h, int divider_px,
                    int cell_w, int cell_h)
{
    layout_compute_ex(l, tab, area_x, area_y, area_w, area_h, divider_px,
                      cell_w, cell_h, NULL);
}

static uint32_t find_neighbor(const Layout *l, const Tab *tab,
                              uint32_t pane_id, FocusDir dir)
{
    Pane *cur;
    Pane *panes[LAYOUT_MAX_PANES];
    int count;
    int cur_cx, cur_cy;
    uint32_t best_id = 0;
    int best_primary = INT_MAX;
    int best_secondary = INT_MAX;
    int i;

    if (!l || !tab || tab->zoomed_pane_id != 0)
        return 0;
    cur = layout_find_pane(l, pane_id);
    if (!cur || !cur->visible)
        return 0;
    cur_cx = cur->x + cur->w / 2;
    cur_cy = cur->y + cur->h / 2;
    count = layout_collect_tab_panes(l, tab, panes, LAYOUT_MAX_PANES);

    for (i = 0; i < count; i++) {
        Pane *cand = panes[i];
        int overlap = 0;
        int primary = 0;
        int secondary = 0;
        int cand_cx, cand_cy;

        if (!cand || !cand->visible || cand->id == pane_id)
            continue;
        cand_cx = cand->x + cand->w / 2;
        cand_cy = cand->y + cand->h / 2;

        if (dir == FOCUS_LEFT || dir == FOCUS_RIGHT) {
            int y0 = cur->y > cand->y ? cur->y : cand->y;
            int y1 = (cur->y + cur->h) < (cand->y + cand->h)
                         ? (cur->y + cur->h) : (cand->y + cand->h);
            overlap = y1 - y0;
            if (overlap <= 0)
                continue;
            if (dir == FOCUS_LEFT) {
                if (cand->x + cand->w > cur->x + 1)
                    continue;
                primary = cur->x - (cand->x + cand->w);
            } else {
                if (cand->x < cur->x + cur->w - 1)
                    continue;
                primary = cand->x - (cur->x + cur->w);
            }
            if (primary < 0)
                primary = 0;
            secondary = abs(cand_cy - cur_cy);
        } else {
            int x0 = cur->x > cand->x ? cur->x : cand->x;
            int x1 = (cur->x + cur->w) < (cand->x + cand->w)
                         ? (cur->x + cur->w) : (cand->x + cand->w);
            overlap = x1 - x0;
            if (overlap <= 0)
                continue;
            if (dir == FOCUS_UP) {
                if (cand->y + cand->h > cur->y + 1)
                    continue;
                primary = cur->y - (cand->y + cand->h);
            } else {
                if (cand->y < cur->y + cur->h - 1)
                    continue;
                primary = cand->y - (cur->y + cur->h);
            }
            if (primary < 0)
                primary = 0;
            secondary = abs(cand_cx - cur_cx);
        }

        if (primary < best_primary ||
            (primary == best_primary && secondary < best_secondary)) {
            best_primary = primary;
            best_secondary = secondary;
            best_id = cand->id;
        }
    }
    return best_id;
}

uint32_t layout_focus_direction(const Layout *l, Tab *tab, FocusDir dir)
{
    uint32_t target = find_neighbor(l, tab, tab ? tab->active_pane_id : 0, dir);

    if (target != 0)
        tab->active_pane_id = target;
    return target;
}

bool layout_resize_pane(Tab *tab, uint32_t pane_id, FocusDir dir, float delta)
{
    SplitNode *node;
    SplitDir axis;
    float signed_delta;

    if (!tab || !tab->root || tab->zoomed_pane_id != 0 || delta <= 0.0f)
        return false;
    node = find_leaf(tab->root, pane_id);
    if (!node)
        return false;

    axis = (dir == FOCUS_LEFT || dir == FOCUS_RIGHT)
               ? SPLIT_LEFT_RIGHT : SPLIT_TOP_BOTTOM;
    while (node->parent) {
        SplitNode *p = node->parent;
        if (p->dir == axis) {
            /* Shifting divider in `dir`: Right/Down adds +delta, Left/Up subtracts -delta. */
            float next_ratio;

            signed_delta = (dir == FOCUS_RIGHT || dir == FOCUS_DOWN)
                               ? delta : -delta;
            next_ratio = clamp_ratio(p->ratio + signed_delta);
            if (next_ratio == p->ratio)
                return false;
            p->ratio = next_ratio;
            return true;
        }
        node = p;
    }
    return false;
}

static void collect_leaves(SplitNode *node, SplitNode **out, int max_out,
                           int *count)
{
    if (!node || *count >= max_out)
        return;
    if (node->kind == SPLIT_NODE_LEAF) {
        out[(*count)++] = node;
        return;
    }
    collect_leaves(node->first, out, max_out, count);
    collect_leaves(node->second, out, max_out, count);
}

bool layout_swap_pane(Tab *tab, uint32_t pane_id, int delta)
{
    SplitNode *leaves[LAYOUT_MAX_PANES];
    int count = 0;
    int idx = -1;
    int target;
    uint32_t tmp;
    int i;

    if (!tab || !tab->root || tab->zoomed_pane_id != 0)
        return false;
    collect_leaves(tab->root, leaves, LAYOUT_MAX_PANES, &count);
    if (count <= 1)
        return false;
    for (i = 0; i < count; i++) {
        if (leaves[i]->pane_id == pane_id) {
            idx = i;
            break;
        }
    }
    if (idx < 0)
        return false;
    target = (idx + delta) % count;
    if (target < 0)
        target += count;
    if (target == idx)
        return false;
    tmp = leaves[idx]->pane_id;
    leaves[idx]->pane_id = leaves[target]->pane_id;
    leaves[target]->pane_id = tmp;
    return true;
}

bool layout_swap_direction(const Layout *l, Tab *tab, uint32_t pane_id,
                           FocusDir dir)
{
    uint32_t other_id = find_neighbor(l, tab, pane_id, dir);
    SplitNode *a;
    SplitNode *b;
    uint32_t tmp;

    if (other_id == 0)
        return false;
    a = find_leaf(tab->root, pane_id);
    b = find_leaf(tab->root, other_id);
    if (!a || !b)
        return false;
    tmp = a->pane_id;
    a->pane_id = b->pane_id;
    b->pane_id = tmp;
    return true;
}

bool layout_toggle_zoom(Tab *tab)
{
    if (!tab || !tab->root)
        return false;
    if (tab->zoomed_pane_id != 0) {
        tab->zoomed_pane_id = 0;
        return false;
    }
    if (layout_tab_pane_count(tab) <= 1 || tab->active_pane_id == 0)
        return false;
    tab->zoomed_pane_id = tab->active_pane_id;
    return true;
}

static int count_leaves(const SplitNode *node)
{
    if (!node)
        return 0;
    if (node->kind == SPLIT_NODE_LEAF)
        return 1;
    return count_leaves(node->first) + count_leaves(node->second);
}

int layout_tab_pane_count(const Tab *tab)
{
    return tab ? count_leaves(tab->root) : 0;
}

static Pane *pane_at_node(const Layout *l, const SplitNode *node, int px, int py)
{
    Pane *p;

    if (!node)
        return NULL;
    if (node->kind == SPLIT_NODE_LEAF) {
        p = layout_find_pane(l, node->pane_id);
        if (p && p->visible && px >= p->x && px < p->x + p->w &&
            py >= p->y && py < p->y + p->h)
            return p;
        return NULL;
    }
    p = pane_at_node(l, node->first, px, py);
    return p ? p : pane_at_node(l, node->second, px, py);
}

Pane *layout_pane_at(const Layout *l, const Tab *tab, int px, int py)
{
    if (!l || !tab || !tab->root)
        return NULL;
    if (tab->zoomed_pane_id != 0) {
        Pane *p = layout_find_pane(l, tab->zoomed_pane_id);
        if (p && p->visible && px >= p->x && px < p->x + p->w &&
            py >= p->y && py < p->y + p->h)
            return p;
        return NULL;
    }
    return pane_at_node(l, tab->root, px, py);
}

static SplitNode *divider_at_node(SplitNode *node, int px, int py, int slop_px)
{
    SplitNode *hit;

    if (!node || node->kind == SPLIT_NODE_LEAF)
        return NULL;
    /* A live divider can have zero thickness, but still has a drag span. */
    if (node->div_span > 0) {
        int x0 = node->div_x - (node->dir == SPLIT_LEFT_RIGHT ? slop_px : 0);
        int x1 = node->div_x + node->div_w +
                 (node->dir == SPLIT_LEFT_RIGHT ? slop_px : 0);
        int y0 = node->div_y - (node->dir == SPLIT_TOP_BOTTOM ? slop_px : 0);
        int y1 = node->div_y + node->div_h +
                 (node->dir == SPLIT_TOP_BOTTOM ? slop_px : 0);
        if (px >= x0 && px < x1 && py >= y0 && py < y1)
            return node;
    }
    hit = divider_at_node(node->first, px, py, slop_px);
    return hit ? hit : divider_at_node(node->second, px, py, slop_px);
}

SplitNode *layout_divider_at(const Tab *tab, int px, int py, int slop_px)
{
    if (!tab || !tab->root || tab->zoomed_pane_id != 0)
        return NULL;
    if (slop_px < 0)
        slop_px = 0;
    return divider_at_node(tab->root, px, py, slop_px);
}

static void collect_panes_node(const Layout *l, const SplitNode *node,
                               Pane **out, int max_out, int *count)
{
    if (!node || *count >= max_out)
        return;
    if (node->kind == SPLIT_NODE_LEAF) {
        Pane *p = layout_find_pane(l, node->pane_id);
        if (p)
            out[(*count)++] = p;
        return;
    }
    collect_panes_node(l, node->first, out, max_out, count);
    collect_panes_node(l, node->second, out, max_out, count);
}

int layout_collect_tab_panes(const Layout *l, const Tab *tab,
                             Pane **out, int max_out)
{
    int count = 0;

    if (!l || !tab || !tab->root || !out || max_out <= 0)
        return 0;
    collect_panes_node(l, tab->root, out, max_out, &count);
    return count;
}
