/*
 * termica - bounded stack of recently closed tabs (IP-002).
 *
 * Pure layout model: a closed tab is remembered as its split tree, ratios,
 * focus, titles and each pane's working directory and spawn profile, so "reopen closed tab"
 * can rebuild the same layout with fresh shells. Processes and scrollback
 * are not kept; that is the live mux daemon's job.
 */
#ifndef TERMICA_CLOSED_TABS_H
#define TERMICA_CLOSED_TABS_H

#include "layout.h"
#include "spawn_profile.h"

#define CLOSED_TABS_MAX 10

typedef struct ClosedPane {
    char *cwd;                   /* owned; NULL when the shell never said */
    char  title_override[128];
    SpawnProfile profile;        /* owned; empty for the configured shell */
} ClosedPane;

typedef struct ClosedTab {
    uint32_t   workspace_id;     /* where it was; may no longer exist      */
    int        index;            /* its position in that workspace         */
    char       title[128];
    uint8_t    color;            /* IP-202 tab state                       */
    bool       pinned;
    char       icon[LAYOUT_TAB_ICON_MAX];
    SplitNode *root;             /* owned; leaf pane_id is a slot below    */
    int        pane_count;
    int        active_slot;
    int        zoomed_slot;      /* -1 when no pane was zoomed             */
    ClosedPane panes[LAYOUT_MAX_PANES];
} ClosedTab;

typedef struct ClosedTabs {
    ClosedTab *items[CLOSED_TABS_MAX];   /* oldest first */
    int        count;
} ClosedTabs;

/* The working directory a pane reported, or NULL. */
typedef const char *(*ClosedTabsCwdFn)(const Pane *pane, void *ctx);

/* What the pane was started with, or NULL for the configured shell. */
typedef const SpawnProfile *(*ClosedTabsProfileFn)(const Pane *pane, void *ctx);

/* Remember ws->tabs[tab_index] before it is closed. When the stack is full
 * the oldest entry is dropped. False on bad input or allocation failure. */
bool closed_tabs_push(ClosedTabs *stack, const Layout *layout,
                      const Workspace *ws, int tab_index,
                      ClosedTabsCwdFn cwd_of, ClosedTabsProfileFn profile_of,
                      void *ctx);

/* Take the most recent entry; the caller frees it with closed_tab_free.
 * NULL when the stack is empty. */
ClosedTab *closed_tabs_pop(ClosedTabs *stack);

/* Return an entry taken with closed_tabs_pop (a reopen that failed) to the
 * top of the stack. Takes ownership; drops the oldest entry when full. */
void closed_tabs_put_back(ClosedTabs *stack, ClosedTab *tab);

void closed_tab_free(ClosedTab *tab);
void closed_tabs_clear(ClosedTabs *stack);

#endif /* TERMICA_CLOSED_TABS_H */
