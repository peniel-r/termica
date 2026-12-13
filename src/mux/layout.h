/*
 * termica - binary-tree split panes, tabs, and workspaces.
 *
 * Pure layout model with no SDL window or PTY dependency so it can run
 * identically inside the GUI app, the headless mux server, and --selftest.
 *
 * Strict C99.
 */

#ifndef TERMICA_LAYOUT_H
#define TERMICA_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAYOUT_MAX_WORKSPACES 16
#define LAYOUT_MAX_TABS       16
#define LAYOUT_MAX_PANES      64
#define LAYOUT_MIN_RATIO      0.10f
#define LAYOUT_MAX_RATIO      0.90f

struct Session;

typedef enum {
    SPLIT_LEFT_RIGHT = 0, /* vertical divider: first on left, second on right */
    SPLIT_TOP_BOTTOM = 1  /* horizontal divider: first on top, second on bottom */
} SplitDir;

typedef enum {
    FOCUS_LEFT = 0,
    FOCUS_RIGHT,
    FOCUS_UP,
    FOCUS_DOWN
} FocusDir;

typedef struct Pane {
    uint32_t        id;
    struct Session *session;
    int             x;
    int             y;
    int             w;
    int             h;
    int             grid_left;
    int             grid_top;
    int             content_w;  /* terminal content width inside the card */
    int             content_h;  /* terminal content height inside the card */
    int             card_radius;/* rounded card corner radius, 0 when flat */
    int             columns;
    int             rows;
    bool            visible;
    char            title_override[128];
} Pane;

typedef enum {
    SPLIT_NODE_LEAF = 0,
    SPLIT_NODE_BRANCH = 1
} SplitNodeKind;

typedef struct SplitNode {
    SplitNodeKind     kind;
    SplitDir          dir;
    float             ratio;
    struct SplitNode *first;
    struct SplitNode *second;
    struct SplitNode *parent;
    uint32_t          pane_id;
    int               div_x;
    int               div_y;
    int               div_w;
    int               div_h;
    int               div_span;  /* split-axis space excluding divider */
} SplitNode;

#define LAYOUT_TAB_ICON_MAX 16

typedef struct Tab {
    uint32_t   id;
    char       title[128];   /* the user's name for the tab; "" = automatic */
    SplitNode *root;
    uint32_t   active_pane_id;
    uint32_t   zoomed_pane_id;
    /* IP-202 */
    uint8_t    color;        /* 0 = none, else a tab_style colour index     */
    bool       pinned;       /* pinned tabs come first in their workspace   */
    bool       unsynced;     /* mux client: made here, no daemon id yet     */
    char       icon[LAYOUT_TAB_ICON_MAX];  /* UTF-8; "" = none              */
} Tab;

typedef struct Workspace {
    uint32_t id;
    char     name[64];
    Tab     *tabs[LAYOUT_MAX_TABS];
    int      tab_count;
    int      active_tab;
} Workspace;

typedef struct Layout {
    Workspace *workspaces[LAYOUT_MAX_WORKSPACES];
    int        workspace_count;
    int        active_workspace;
    Pane      *panes[LAYOUT_MAX_PANES];
    int        pane_count;
    uint32_t   next_id;
} Layout;

typedef void (*LayoutPaneFreeFn)(Pane *pane, void *ctx);

/* Optional pane presentation metrics. `layout_compute` keeps the legacy flat
 * split geometry; `layout_compute_ex` uses this to reserve space for rounded
 * cards and gutters. All values are in pixels. */
typedef struct LayoutPaneStyle {
    bool cards;
    int  gutter_px;
    int  padding_px;
    int  corner_radius;
} LayoutPaneStyle;

void layout_init(Layout *l);
void layout_free(Layout *l, LayoutPaneFreeFn free_pane_session, void *ctx);

Pane *layout_find_pane(const Layout *l, uint32_t pane_id);
Workspace *layout_active_workspace(const Layout *l);
Tab *layout_active_tab(const Layout *l);
Pane *layout_active_pane(const Layout *l);

Workspace *layout_add_workspace(Layout *l, const char *name);
bool layout_remove_workspace(Layout *l, int ws_index,
                             LayoutPaneFreeFn free_pane_session, void *ctx);

Tab *layout_add_tab(Layout *l, Workspace *ws, Pane *initial_pane);
bool layout_remove_tab(Layout *l, Workspace *ws, int tab_index,
                       LayoutPaneFreeFn free_pane_session, void *ctx);

/* Move ws->tabs[from] to position `to` (clamped), shifting the tabs between.
 * The active tab stays the same tab. A tab stays on its side of the
 * pinned/unpinned boundary: `to` is clamped to that group. */
bool layout_move_tab(Workspace *ws, int from, int to);

/* The number of pinned tabs, which are always ws->tabs[0..n-1]. */
int layout_pinned_count(const Workspace *ws);

/* Pin or unpin ws->tabs[index], moving it to the end of the pinned group or
 * the start of the unpinned one. Returns its new index, or -1. */
int layout_set_tab_pinned(Workspace *ws, int index, bool pinned);

/* Restore the pinned-first order after loading tabs from elsewhere. The
 * order within each group is kept. */
void layout_normalize_pins(Workspace *ws);

/* Allocate a Pane and register it in `l`. If `forced_id != 0`, uses that ID
 * (fails if already present) and advances `l->next_id` past it. */
Pane *layout_create_pane(Layout *l, uint32_t forced_id, struct Session *session);

/* Roll back a registered pane that has not been linked into a tab. */
bool layout_discard_unattached_pane(Layout *l, uint32_t id,
                                    LayoutPaneFreeFn release, void *ctx);

/* Split `target_pane_id` inside `tab` along `dir` at `ratio`, inserting
 * `new_pane` as the second child and making it active. */
bool layout_split_pane(Layout *l, Tab *tab, uint32_t target_pane_id,
                       SplitDir dir, float ratio, Pane *new_pane);

/* Close `pane_id` in `tab`, freeing its session via `free_pane_session`.
 * Returns true if the tab still has at least one pane, false if the tab is
 * now empty (caller should remove the tab). */
bool layout_close_pane(Layout *l, Tab *tab, uint32_t pane_id,
                       LayoutPaneFreeFn free_pane_session, void *ctx);

/* Take `pane_id` out of `tab`'s tree without freeing the pane, so it can be
 * added to another tab (layout_add_tab / layout_split_pane). The tab's root
 * becomes NULL when it was the only pane: the caller removes that tab. */
bool layout_detach_pane(Layout *l, Tab *tab, uint32_t pane_id);

/* Give every pane in each run of same-direction splits an equal share. */
bool layout_equalize(Tab *tab);

/* Cycle the panes through the tab's positions: +1 moves each pane to the
 * next position in tree order, -1 to the previous. Splits stay as they are. */
bool layout_rotate_panes(Tab *tab, int delta);

typedef enum {
    LAYOUT_PRESET_GRID = 0,     /* 2x2, then rows of a near-square grid */
    LAYOUT_PRESET_MAIN_STACK,   /* one large pane left, the rest stacked */
    LAYOUT_PRESET_COLUMNS,      /* side by side                          */
    LAYOUT_PRESET_COUNT
} LayoutPreset;

/* The panes a preset is meant for: 4, 2 and 3. */
int layout_preset_min_panes(LayoutPreset preset);

/* A split shape for `panes` panes. Leaf pane_ids are slots 0..panes-1 in
 * tree order. Free with layout_free_tree. */
SplitNode *layout_preset_shape(LayoutPreset preset, int panes);

int layout_shape_leaves(const SplitNode *shape);
SplitNode *layout_tree_clone(const SplitNode *node, SplitNode *parent);

/* Rebuild `tab` in `shape`, which must have exactly as many leaves as the
 * tab has panes. The focused pane takes the first slot and the others
 * follow in their current order; focus stays on the same pane and zoom is
 * cleared. */
bool layout_apply_shape(Tab *tab, const SplitNode *shape);

/* A shape as text: `p` is a pane, `h(r,A,B)` puts A left of B and
 * `v(r,A,B)` puts A above B, with A taking the share r (0.1-0.9). */
bool layout_shape_format(const SplitNode *shape, char *out, size_t cap);
SplitNode *layout_shape_parse(const char *text, char *error, size_t error_cap);

/* Compute pane pixel rects, grid columns/rows, and divider rects for `tab`. */
void layout_compute(const Layout *l, Tab *tab, int area_x, int area_y,
                    int area_w, int area_h, int divider_px,
                    int cell_w, int cell_h);

/* Card-aware variant of layout_compute. Unsplit tabs and disabled card styles
 * use the flat layout. With cards enabled in a split tab, `style->gutter_px`
 * replaces `divider_px` and each pane reserves padding around its content. */
void layout_compute_ex(const Layout *l, Tab *tab, int area_x, int area_y,
                       int area_w, int area_h, int divider_px,
                       int cell_w, int cell_h,
                       const LayoutPaneStyle *style);

/* Move focus geometrically to the neighboring pane in `dir`. Returns the new
 * active_pane_id, or 0 if unchanged / zoomed / none in that direction. */
uint32_t layout_focus_direction(const Layout *l, Tab *tab, FocusDir dir);

/* Resize `pane_id` by adjusting the nearest ancestor branch along `dir`'s axis. */
bool layout_resize_pane(Tab *tab, uint32_t pane_id, FocusDir dir, float delta);

/* Swap `pane_id` with the previous (-1) or next (+1) leaf in tree order. */
bool layout_swap_pane(Tab *tab, uint32_t pane_id, int delta);

/* Swap `pane_id` with its geometric neighbor in `dir`. */
bool layout_swap_direction(const Layout *l, Tab *tab, uint32_t pane_id,
                           FocusDir dir);

/* Toggle zoom on `tab->active_pane_id`. Returns the new zoomed state. */
bool layout_toggle_zoom(Tab *tab);

int layout_tab_pane_count(const Tab *tab);
Pane *layout_pane_at(const Layout *l, const Tab *tab, int px, int py);
SplitNode *layout_divider_at(const Tab *tab, int px, int py, int slop_px);
int layout_collect_tab_panes(const Layout *l, const Tab *tab,
                             Pane **out, int max_out);

/* Free a standalone SplitNode subtree (used by snapshot hydration / parsers). */
void layout_free_tree(SplitNode *node);

int layout_selftest(void);

#endif /* TERMICA_LAYOUT_H */
