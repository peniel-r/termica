/*
 * termica - bounded stack of recently closed tabs (IP-002). See closed_tabs.h.
 */
#include "closed_tabs.h"

#include <stdlib.h>
#include <string.h>

static int slot_of(Pane *const *members, int count, uint32_t pane_id)
{
    for (int i = 0; i < count; i++)
        if (members[i]->id == pane_id)
            return i;
    return -1;
}

/* Copy a split tree, renaming each leaf's pane id to its member slot. */
static SplitNode *clone_tree(const SplitNode *node, SplitNode *parent,
                             Pane *const *members, int count)
{
    SplitNode *copy;

    if (!node)
        return NULL;
    copy = calloc(1, sizeof *copy);
    if (!copy)
        return NULL;
    copy->kind = node->kind;
    copy->dir = node->dir;
    copy->ratio = node->ratio;
    copy->parent = parent;
    if (node->kind == SPLIT_NODE_LEAF) {
        int slot = slot_of(members, count, node->pane_id);
        if (slot < 0) {
            free(copy);
            return NULL;
        }
        copy->pane_id = (uint32_t)slot;
        return copy;
    }
    copy->first = clone_tree(node->first, copy, members, count);
    copy->second = clone_tree(node->second, copy, members, count);
    if (!copy->first || !copy->second) {
        layout_free_tree(copy);
        return NULL;
    }
    return copy;
}

void closed_tab_free(ClosedTab *tab)
{
    if (!tab)
        return;
    for (int i = 0; i < tab->pane_count; i++) {
        free(tab->panes[i].cwd);
        spawn_profile_free(&tab->panes[i].profile);
    }
    layout_free_tree(tab->root);
    free(tab);
}

bool closed_tabs_push(ClosedTabs *stack, const Layout *layout,
                      const Workspace *ws, int tab_index,
                      ClosedTabsCwdFn cwd_of, ClosedTabsProfileFn profile_of,
                      void *ctx)
{
    Pane *members[LAYOUT_MAX_PANES];
    const Tab *source;
    ClosedTab *tab;
    int count;

    if (!stack || !layout || !ws || tab_index < 0 || tab_index >= ws->tab_count)
        return false;
    source = ws->tabs[tab_index];
    count = layout_collect_tab_panes(layout, source, members, LAYOUT_MAX_PANES);
    if (count <= 0)
        return false;

    tab = calloc(1, sizeof *tab);
    if (!tab)
        return false;
    tab->workspace_id = ws->id;
    tab->index = tab_index;
    memcpy(tab->title, source->title, sizeof tab->title);
    tab->title[sizeof tab->title - 1] = '\0';
    tab->color = source->color;
    tab->pinned = source->pinned;
    memcpy(tab->icon, source->icon, sizeof tab->icon);
    tab->icon[sizeof tab->icon - 1] = '\0';
    tab->pane_count = count;
    tab->active_slot = slot_of(members, count, source->active_pane_id);
    if (tab->active_slot < 0)
        tab->active_slot = 0;
    tab->zoomed_slot = source->zoomed_pane_id
                     ? slot_of(members, count, source->zoomed_pane_id) : -1;
    for (int i = 0; i < count; i++) {
        const char *cwd = cwd_of ? cwd_of(members[i], ctx) : NULL;
        const SpawnProfile *profile = profile_of ? profile_of(members[i], ctx)
                                                 : NULL;

        if (profile && !spawn_profile_copy(&tab->panes[i].profile, profile)) {
            closed_tab_free(tab);
            return false;
        }
        memcpy(tab->panes[i].title_override, members[i]->title_override,
               sizeof tab->panes[i].title_override);
        tab->panes[i].title_override[sizeof tab->panes[i].title_override - 1] = '\0';
        if (cwd && cwd[0]) {
            size_t length = strlen(cwd);
            tab->panes[i].cwd = malloc(length + 1);
            if (!tab->panes[i].cwd) {
                closed_tab_free(tab);
                return false;
            }
            memcpy(tab->panes[i].cwd, cwd, length + 1);
        }
    }
    tab->root = clone_tree(source->root, NULL, members, count);
    if (!tab->root) {
        closed_tab_free(tab);
        return false;
    }

    closed_tabs_put_back(stack, tab);
    return true;
}

ClosedTab *closed_tabs_pop(ClosedTabs *stack)
{
    if (!stack || stack->count == 0)
        return NULL;
    ClosedTab *tab = stack->items[--stack->count];
    stack->items[stack->count] = NULL;
    return tab;
}

void closed_tabs_put_back(ClosedTabs *stack, ClosedTab *tab)
{
    if (!stack || !tab)
        return;
    if (stack->count == CLOSED_TABS_MAX) {
        closed_tab_free(stack->items[0]);
        memmove(stack->items, stack->items + 1,
                (CLOSED_TABS_MAX - 1) * sizeof stack->items[0]);
        stack->count--;
    }
    stack->items[stack->count++] = tab;
}

void closed_tabs_clear(ClosedTabs *stack)
{
    if (!stack)
        return;
    while (stack->count)
        closed_tab_free(closed_tabs_pop(stack));
}
