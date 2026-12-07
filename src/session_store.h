/*
 * termica - session persistence and restoration (workspaces, tabs, split
 * trees, ratios, per-pane CWDs, and saved VT scrollback snapshots).
 *
 * Strict C99.
 */

#ifndef TERMICA_SESSION_STORE_H
#define TERMICA_SESSION_STORE_H

#include "layout.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct SavedPane {
    uint32_t id;
    char     cwd[4096];
    char     title[128];
    char     vt_path[512];
} SavedPane;

typedef struct SavedTab {
    char     title[128];
    uint32_t active_pane_id;
    uint32_t zoomed_pane_id;
    char     tree[2048];
    int      workspace_index;
} SavedTab;

typedef struct SavedWorkspace {
    char name[64];
    int  active_tab;
} SavedWorkspace;

typedef struct SavedSession {
    int            active_workspace;
    int            win_w;
    int            win_h;
    SavedWorkspace workspaces[LAYOUT_MAX_WORKSPACES];
    int            workspace_count;
    SavedTab       tabs[LAYOUT_MAX_WORKSPACES * LAYOUT_MAX_TABS];
    int            tab_count;
    SavedPane      panes[LAYOUT_MAX_PANES];
    int            pane_count;
} SavedSession;

/* Resolve `%APPDATA%/termica/sessions` (Windows) or `$XDG_CONFIG_HOME/termica/sessions`
 * (`~/.config/termica/sessions`) and create it if missing. */
bool session_store_dir(char *out, size_t capacity);

/* Encode a binary SplitNode tree into `LR:0.5000(P1,TB:0.5000(P2,P3))`. */
bool session_store_format_tree(const SplitNode *root, char *out,
                               size_t capacity);

/* Parse a tree string back into a newly allocated SplitNode tree (caller
 * frees via layout_free_tree on error/cleanup). Returns NULL on invalid input. */
SplitNode *session_store_parse_tree(const char *tree_str);

/* Atomically save the full layout (and optional VT scrollback snapshots)
 * to `<dir>/<name>.toml` (using `dir_override` if non-NULL/non-empty). */
bool session_store_save(const Layout *layout, const char *dir_override,
                        const char *name, bool save_scrollback,
                        int win_w, int win_h);

/* Load `<dir>/<name>.toml` into `out`. Returns false if missing or invalid. */
bool session_store_load(const char *dir_override, const char *name,
                        SavedSession *out);

#endif /* TERMICA_SESSION_STORE_H */
