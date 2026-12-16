/*
 * termica - tab and pane UX (IP-202). See tab_ui.h.
 *
 * Strict C23.
 */
#include "tab_ui.h"

#include "app.h"
#include "chrome.h"
#include "export.h"
#include "input.h"
#include "palette_ui.h"
#include "tab_style.h"
#include "toast.h"
#include "i18n.h"
#include "ui_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

/* ---- finding tabs ------------------------------------------------------- */

static Tab *find_tab(App *app, uint32_t id, int *ws_index, int *tab_index)
{
    Layout *l = &app->layout;

    for (int w = 0; w < l->workspace_count; w++)
        for (int t = 0; t < l->workspaces[w]->tab_count; t++)
            if (l->workspaces[w]->tabs[t]->id == id) {
                if (ws_index)
                    *ws_index = w;
                if (tab_index)
                    *tab_index = t;
                return l->workspaces[w]->tabs[t];
            }
    return nullptr;
}

static bool can_edit(const App *app)
{
    return !app->mux || app->mux_controller;
}

/* Every change ends here: redraw, refit, and tell the mux daemon. */
static void commit(App *app)
{
    for (int i = 0; i < app->layout.pane_count; i++)
        if (app->layout.panes[i]->session)
            app->layout.panes[i]->session->lua_tab_title_valid = false;
    app_refresh_focus(app);
    app->needs_redraw = true;
}

static void set_pane_tab(App *app, const Tab *tab)
{
    Pane *members[LAYOUT_MAX_PANES];
    int n = layout_collect_tab_panes(&app->layout, tab, members, LAYOUT_MAX_PANES);

    for (int i = 0; i < n; i++)
        if (members[i]->session)
            members[i]->session->tab_id = tab->id;
}

/* ---- tab state ----------------------------------------------------------- */

bool tab_ui_set_name(App *app, uint32_t tab_id, const char *name)
{
    Tab *tab = find_tab(app, tab_id, nullptr, nullptr);
    size_t start = 0, len;

    if (!tab || !can_edit(app))
        return false;
    name = name ? name : "";
    len = strlen(name);
    while (start < len && (name[start] == ' ' || name[start] == '\t'))
        start++;
    while (len > start && (name[len - 1] == ' ' || name[len - 1] == '\t'))
        len--;
    if (len - start >= sizeof tab->title)
        len = start + sizeof tab->title - 1;
    /* Cut on a UTF-8 boundary. */
    while (len > start && ((unsigned char)name[len] & 0xC0) == 0x80 && name[len])
        len--;
    memcpy(tab->title, name + start, len - start);
    tab->title[len - start] = '\0';
    for (char *c = tab->title; *c; c++)
        if ((unsigned char)*c < 0x20 || *c == 0x7f)
            *c = ' ';
    commit(app);
    return true;
}

bool tab_ui_set_color(App *app, uint32_t tab_id, int color)
{
    Tab *tab = find_tab(app, tab_id, nullptr, nullptr);

    if (!tab || !can_edit(app) || color < 0 || color > TAB_COLOR_COUNT)
        return false;
    tab->color = (uint8_t)color;
    commit(app);
    return true;
}

bool tab_ui_set_icon(App *app, uint32_t tab_id, const char *glyph)
{
    Tab *tab = find_tab(app, tab_id, nullptr, nullptr);

    if (!tab || !can_edit(app) || (glyph && strlen(glyph) >= sizeof tab->icon))
        return false;
    snprintf(tab->icon, sizeof tab->icon, "%s", glyph ? glyph : "");
    commit(app);
    return true;
}

static bool toggle_pin(App *app, uint32_t tab_id)
{
    int w, t;
    Tab *tab = find_tab(app, tab_id, &w, &t);

    if (!tab || !can_edit(app))
        return false;
    layout_set_tab_pinned(app->layout.workspaces[w], t, !tab->pinned);
    toast_show(TOAST_INFO, tab->pinned ? TR("Tab pinned") : TR("Tab unpinned"));
    commit(app);
    return true;
}

static bool move_active_tab(App *app, int delta)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    int from;

    if (!ws || ws->tab_count < 2 || !can_edit(app))
        return false;
    from = ws->active_tab;
    layout_move_tab(ws, from, from + delta);
    if (ws->active_tab == from)
        return false;
    commit(app);
    return true;
}

static bool move_tab_to_workspace(App *app, uint32_t tab_id, int target)
{
    Layout *l = &app->layout;
    int w, t;
    Tab *tab = find_tab(app, tab_id, &w, &t);
    Workspace *from, *to;

    if (!tab || !can_edit(app) || target < 0 || target >= l->workspace_count || target == w)
        return false;
    from = l->workspaces[w];
    to = l->workspaces[target];
    if (from->tab_count == 1) {
        toast_show(TOAST_INFO, TR("This is the workspace's only tab"));
        return false;
    }
    if (to->tab_count >= LAYOUT_MAX_TABS) {
        toast_show(TOAST_WARNING, TR("That workspace has the most tabs it can hold"));
        return false;
    }
    memmove(&from->tabs[t], &from->tabs[t + 1], (size_t)(from->tab_count - t - 1) * sizeof from->tabs[0]);
    from->tabs[--from->tab_count] = nullptr;
    if (from->active_tab > t || from->active_tab >= from->tab_count)
        from->active_tab = from->active_tab > 0 ? from->active_tab - 1 : 0;
    to->tabs[to->tab_count++] = tab;
    to->active_tab = to->tab_count - 1;
    layout_normalize_pins(to);
    l->active_workspace = target;
    commit(app);
    return true;
}

static bool close_others(App *app, uint32_t keep_id)
{
    int w, t;
    Tab *keep = find_tab(app, keep_id, &w, &t);
    Workspace *ws;
    Pane *panes[LAYOUT_MAX_PANES];
    uint32_t ids[LAYOUT_MAX_TABS];
    int pane_count = 0, count = 0;

    if (!keep || !can_edit(app))
        return false;
    ws = app->layout.workspaces[w];
    for (int i = 0; i < ws->tab_count; i++) {
        if (ws->tabs[i] == keep || ws->tabs[i]->pinned)
            continue;
        ids[count++] = ws->tabs[i]->id;
        pane_count += layout_collect_tab_panes(&app->layout, ws->tabs[i], panes + pane_count,
                                               LAYOUT_MAX_PANES - pane_count);
    }
    if (count == 0) {
        toast_show(TOAST_INFO, TR("No other unpinned tabs to close"));
        return false;
    }
    if (!app_confirm_close_panes(app, CLOSE_GUARD_OTHER_TABS, panes, pane_count))
        return false;
    app_focus_tab_id(app, keep_id);
    for (int i = 0; i < count; i++)
        app_close_tab_id(app, ids[i]);
    app->needs_redraw = true;
    return true;
}

/* ---- panes --------------------------------------------------------------- */

typedef enum { MOVE_NEW_TAB, MOVE_NEXT_TAB, MOVE_PREV_TAB, MOVE_NEXT_WORKSPACE } PaneMove;

static bool move_pane(App *app, PaneMove how)
{
    Layout *l = &app->layout;
    Workspace *ws = layout_active_workspace(l);
    Tab *tab = layout_active_tab(l);
    Pane *pane = layout_active_pane(l);
    int alone, w = l->active_workspace;
    Tab *dest = nullptr;

    if (!ws || !tab || !pane || !can_edit(app))
        return false;
    alone = layout_tab_pane_count(tab) == 1;
    switch (how) {
    case MOVE_NEW_TAB:
        if (alone) {
            toast_show(TOAST_INFO, TR("The pane is already alone in its tab"));
            return false;
        }
        if (ws->tab_count >= LAYOUT_MAX_TABS) {
            toast_show(TOAST_WARNING, TR("This workspace has the most tabs it can hold"));
            return false;
        }
        break;
    case MOVE_NEXT_TAB:
    case MOVE_PREV_TAB:
        if (ws->tab_count < 2) {
            toast_show(TOAST_INFO, TR("There is no other tab to move the pane to"));
            return false;
        }
        dest = ws->tabs[(ws->active_tab + (how == MOVE_NEXT_TAB ? 1 : ws->tab_count - 1)) %
                        ws->tab_count];
        break;
    case MOVE_NEXT_WORKSPACE:
        if (l->workspace_count < 2) {
            toast_show(TOAST_INFO, TR("There is no other workspace"));
            return false;
        }
        if (alone && ws->tab_count == 1) {
            toast_show(TOAST_INFO, TR("Moving the pane would leave its workspace empty"));
            return false;
        }
        if (l->workspaces[(w + 1) % l->workspace_count]->tab_count >= LAYOUT_MAX_TABS) {
            toast_show(TOAST_WARNING, TR("That workspace has the most tabs it can hold"));
            return false;
        }
        break;
    }

    input_autoscroll_start(app, 0);
    app->drag_divider = nullptr;
    if (!layout_detach_pane(l, tab, pane->id))
        return false;
    if (!tab->root) {
        /* The tab moved whole: drop the empty shell of it. */
        for (int i = 0; i < ws->tab_count; i++)
            if (ws->tabs[i] == tab) {
                layout_remove_tab(l, ws, i, nullptr, nullptr);
                break;
            }
        tab = nullptr;
    }
    if (dest) {
        if (!layout_split_pane(l, dest, dest->active_pane_id, SPLIT_LEFT_RIGHT, 0.5f, pane))
            return false;   /* cannot happen: the pane is detached and known */
        for (int i = 0; i < ws->tab_count; i++)
            if (ws->tabs[i] == dest)
                ws->active_tab = i;
    } else {
        Workspace *to = how == MOVE_NEW_TAB ? ws : l->workspaces[(w + 1) % l->workspace_count];

        dest = layout_add_tab(l, to, pane);
        if (!dest)
            return false;
        dest->unsynced = app->mux != nullptr;
        if (how == MOVE_NEXT_WORKSPACE)
            l->active_workspace = (w + 1) % l->workspace_count;
    }
    set_pane_tab(app, dest);
    commit(app);
    return true;
}

static bool rotate(App *app, int delta)
{
    Tab *tab = layout_active_tab(&app->layout);

    if (!tab || !can_edit(app) || !layout_rotate_panes(tab, delta))
        return false;
    commit(app);
    return true;
}

static bool equalize(App *app)
{
    Tab *tab = layout_active_tab(&app->layout);

    if (!tab || !can_edit(app) || !layout_equalize(tab))
        return false;
    commit(app);
    return true;
}

/* ---- presets --------------------------------------------------------------- */

static bool presets_path(char *out, size_t cap)
{
    char dir[1024];

    return config_directory(dir, sizeof dir) &&
           snprintf(out, cap, "%s" SEP "layout_presets.toml", dir) < (int)cap;
}

static bool presets_broken;

static LayoutPresets *presets_get(App *app)
{
    TabUiState *t = &app->tab_ui;

    if (!t->presets_loaded) {
        char path[1100], error[256];
        size_t size = 0;
        void *text;

        t->presets_loaded = true;
        t->presets = (LayoutPresets *)calloc(1, sizeof *t->presets);
        presets_broken = false;
        if (t->presets && presets_path(path, sizeof path) && (text = SDL_LoadFile(path, &size))) {
            if (!layout_presets_parse((const char *)text, size, t->presets, error, sizeof error)) {
                char msg[384];

                snprintf(msg, sizeof msg, "layout_presets.toml: %s", error);
                toast_show(TOAST_WARNING, msg);
                presets_broken = true;
            }
            SDL_free(text);
        }
    }
    return t->presets;
}

static bool presets_save(App *app)
{
    LayoutPresets *p = presets_get(app);
    char path[1100], error[256];
    char *text;
    bool ok;

    if (!p || presets_broken || !presets_path(path, sizeof path))
        return false;
    text = layout_presets_format(p);
    ok = text && export_write_file(path, text, strlen(text), error, sizeof error);
    free(text);
    if (!ok)
        toast_show(TOAST_WARNING, TR("Could not save layout_presets.toml"));
    return ok;
}

const LayoutPresets *tab_ui_presets(App *app)
{
    return presets_get(app);
}

static bool apply_shape_text(App *app, Tab *tab, const char *text, uint32_t focus)
{
    char error[128];
    SplitNode *shape = layout_shape_parse(text, error, sizeof error);
    bool ok;

    if (!shape)
        return false;
    if (focus && layout_find_pane(&app->layout, focus))
        tab->active_pane_id = focus;
    ok = layout_apply_shape(tab, shape);
    layout_free_tree(shape);
    if (ok)
        commit(app);
    return ok;
}

static uint32_t pending_focus;

/* Arrange the active tab as `shape_text` with `need` panes, adding panes in
 * the focused pane's folder first when the tab has fewer. */
static bool arrange(App *app, const char *shape_text, int need)
{
    TabUiState *t = &app->tab_ui;
    Tab *tab = layout_active_tab(&app->layout);
    int count;

    if (!tab || !can_edit(app))
        return false;
    count = layout_tab_pane_count(tab);
    if (need - count > LAYOUT_MAX_PANES - app->layout.pane_count) {
        toast_show(TOAST_WARNING, TR("Not enough room for the panes this layout needs"));
        return false;
    }
    if (count >= need)
        return apply_shape_text(app, tab, shape_text, tab->active_pane_id);
    t->pending_tab = tab->id;
    t->pending_need = need;
    snprintf(t->pending_shape, sizeof t->pending_shape, "%s", shape_text);
    pending_focus = tab->active_pane_id;
    for (int i = count; i < need; i++)
        if (!app_split_pane_ex(app, SPLIT_LEFT_RIGHT, nullptr))
            break;
    tab_ui_layout_changed(app);   /* local splits are done already */
    return true;
}

void tab_ui_layout_changed(App *app)
{
    TabUiState *t = &app->tab_ui;
    Tab *tab;
    int count;

    if (!t->pending_tab)
        return;
    tab = find_tab(app, t->pending_tab, nullptr, nullptr);
    if (!tab) {
        t->pending_tab = 0;
        return;
    }
    count = layout_tab_pane_count(tab);
    if (count < t->pending_need && app->mux)
        return;   /* more panes are on their way from the daemon */
    t->pending_tab = 0;
    if (count == t->pending_need)
        apply_shape_text(app, tab, t->pending_shape, pending_focus);
    else
        toast_show(TOAST_WARNING, TR("Could not add the panes the layout needs"));
}

static bool apply_builtin(App *app, LayoutPreset preset)
{
    Tab *tab = layout_active_tab(&app->layout);
    char text[LAYOUT_PRESET_SHAPE_MAX];
    SplitNode *shape;
    int need;
    bool ok;

    if (!tab)
        return false;
    need = layout_tab_pane_count(tab);
    if (need < layout_preset_min_panes(preset))
        need = layout_preset_min_panes(preset);
    shape = layout_preset_shape(preset, need);
    ok = shape && layout_shape_format(shape, text, sizeof text);
    layout_free_tree(shape);
    return ok && arrange(app, text, need);
}

bool tab_ui_apply_preset_name(App *app, const char *name)
{
    LayoutPresets *p = presets_get(app);
    Tab *tab = layout_active_tab(&app->layout);
    int index = p ? layout_presets_find(p, name) : -1;
    int count;

    if (index < 0 || !tab)
        return false;
    count = layout_tab_pane_count(tab);
    if (count > p->items[index].panes) {
        char msg[192];

        snprintf(msg, sizeof msg, TR("\"%s\" has %d panes and this tab has %d: close or move some first"),
                 p->items[index].name, p->items[index].panes, count);
        toast_show(TOAST_INFO, msg);
        return false;
    }
    return arrange(app, p->items[index].shape, p->items[index].panes);
}

bool tab_ui_delete_preset(App *app, const char *name)
{
    LayoutPresets *p = presets_get(app);

    if (!p || !layout_presets_remove(p, name))
        return false;
    if (presets_save(app))
        toast_show(TOAST_INFO, TR("Layout deleted"));
    return true;
}

void tab_ui_prompt_done(App *app, const char *text)
{
    LayoutPresets *p = presets_get(app);
    Tab *tab = layout_active_tab(&app->layout);
    char shape[LAYOUT_PRESET_SHAPE_MAX], error[160], msg[256];

    app->tab_ui.prompt_save = false;
    if (!p || !tab)
        return;
    if (presets_broken) {
        toast_show(TOAST_WARNING, TR("Fix layout_presets.toml before saving to it"));
        return;
    }
    if (!layout_shape_format(tab->root, shape, sizeof shape) ||
        !layout_presets_set(p, text, shape, error, sizeof error)) {
        toast_show(TOAST_WARNING, error[0] ? error : TR("Could not save the layout"));
        return;
    }
    if (presets_save(app)) {
        snprintf(msg, sizeof msg, TR("Saved layout \"%s\""), text);
        toast_show(TOAST_INFO, msg);
    }
}

/* ---- rename ---------------------------------------------------------------- */

bool tab_ui_rename_begin(App *app, uint32_t tab_id)
{
    TabUiState *t = &app->tab_ui;
    int w, i;
    Tab *tab = find_tab(app, tab_id, &w, &i);
    char current[128];

    if (!tab || !can_edit(app) || w != app->layout.active_workspace)
        return false;
    tab_ui_menu_close(app);
    chrome_tab_title(app, i, current, sizeof current);
    snprintf(t->rename_text, sizeof t->rename_text, "%s", current);
    t->rename_len = strlen(t->rename_text);
    t->rename_cursor = t->rename_len;
    t->rename_all = true;
    t->rename_tab = tab_id;
    t->renaming = true;
    app->needs_redraw = true;
    return true;
}

static void rename_finish(App *app, bool keep)
{
    TabUiState *t = &app->tab_ui;

    if (!t->renaming)
        return;
    t->renaming = false;
    if (keep)
        tab_ui_set_name(app, t->rename_tab, t->rename_text);
    app->needs_redraw = true;
}

static size_t utf8_prev(const char *s, size_t at)
{
    while (at > 0 && ((unsigned char)s[--at] & 0xC0) == 0x80)
        ;
    return at;
}

static size_t utf8_next(const char *s, size_t at, size_t len)
{
    if (at < len)
        at++;
    while (at < len && ((unsigned char)s[at] & 0xC0) == 0x80)
        at++;
    return at;
}

static void rename_clear(TabUiState *t)
{
    t->rename_text[0] = '\0';
    t->rename_len = t->rename_cursor = 0;
    t->rename_all = false;
}

static bool rename_key(App *app, const SDL_KeyboardEvent *event)
{
    TabUiState *t = &app->tab_ui;
    bool ctrl = (event->mod & SDL_KMOD_CTRL) != 0;

    switch (event->key) {
    case SDLK_ESCAPE:
        rename_finish(app, false);
        return true;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        rename_finish(app, true);
        return true;
    case SDLK_BACKSPACE:
    case SDLK_DELETE:
        if (t->rename_all) {
            rename_clear(t);
        } else if (event->key == SDLK_BACKSPACE && t->rename_cursor > 0) {
            size_t from = utf8_prev(t->rename_text, t->rename_cursor);

            memmove(t->rename_text + from, t->rename_text + t->rename_cursor,
                    t->rename_len - t->rename_cursor + 1);
            t->rename_len -= t->rename_cursor - from;
            t->rename_cursor = from;
        } else if (event->key == SDLK_DELETE && t->rename_cursor < t->rename_len) {
            size_t to = utf8_next(t->rename_text, t->rename_cursor, t->rename_len);

            memmove(t->rename_text + t->rename_cursor, t->rename_text + to, t->rename_len - to + 1);
            t->rename_len -= to - t->rename_cursor;
        }
        break;
    case SDLK_LEFT:
        t->rename_cursor = t->rename_all ? 0 : utf8_prev(t->rename_text, t->rename_cursor);
        t->rename_all = false;
        break;
    case SDLK_RIGHT:
        t->rename_cursor = t->rename_all ? t->rename_len
                                         : utf8_next(t->rename_text, t->rename_cursor, t->rename_len);
        t->rename_all = false;
        break;
    case SDLK_HOME:
        t->rename_cursor = 0;
        t->rename_all = false;
        break;
    case SDLK_END:
        t->rename_cursor = t->rename_len;
        t->rename_all = false;
        break;
    case SDLK_A:
        if (ctrl)
            t->rename_all = true;
        break;
    default:
        break;
    }
    app->needs_redraw = true;
    return true;   /* everything else is text, which arrives separately */
}

bool tab_ui_text(App *app, const char *text)
{
    TabUiState *t = &app->tab_ui;
    size_t n;

    if (app->tab_ui.menu_open)
        return true;
    if (!t->renaming || !text)
        return false;
    if (t->rename_all)
        rename_clear(t);
    n = strlen(text);
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)text[i] < 0x20 || text[i] == 0x7f)
            return true;
    if (t->rename_len + n >= sizeof t->rename_text)
        return true;
    memmove(t->rename_text + t->rename_cursor + n, t->rename_text + t->rename_cursor,
            t->rename_len - t->rename_cursor + 1);
    memcpy(t->rename_text + t->rename_cursor, text, n);
    t->rename_len += n;
    t->rename_cursor += n;
    app->needs_redraw = true;
    return true;
}

/* ---- the menu ---------------------------------------------------------------- */

typedef struct MenuGeo {
    float x, y, w, h, pad, row_h, cw, label_w, cell;
} MenuGeo;

static MenuGeo menu_geo(const App *app)
{
    const TabUiState *t = &app->tab_ui;
    MenuGeo g;
    int width = 0, ww = 0, wh = 0;
    int cells = 1 + (tab_icon_count() > TAB_COLOR_COUNT ? tab_icon_count() : TAB_COLOR_COUNT);

    g.cw = (float)app->glyphs.cell_width;
    g.pad = 6.0f * app->display_scale;
    g.row_h = (float)app->glyphs.cell_height + 8.0f * app->display_scale;
    g.label_w = 8.0f * g.cw;
    g.cell = 3.0f * g.cw;
    for (int i = 0; i < t->row_count; i++) {
        int n = (int)strlen(t->rows[i].label);
        if (n > width)
            width = n;
    }
    g.w = (float)(width + 4) * g.cw;
    if (g.w < g.label_w + (float)cells * g.cell + g.cw)
        g.w = g.label_w + (float)cells * g.cell + g.cw;
    g.w += 2.0f * g.pad;
    g.h = (float)t->row_count * g.row_h + 2.0f * g.pad;
    SDL_GetWindowSizeInPixels(app->window, &ww, &wh);
    g.x = t->menu_x + g.w > (float)ww ? (float)ww - g.w - 2.0f : t->menu_x;
    g.y = t->menu_y + g.h > (float)wh ? (float)wh - g.h - 2.0f : t->menu_y;
    if (g.x < 0.0f)
        g.x = 0.0f;
    if (g.y < 0.0f)
        g.y = 0.0f;
    return g;
}

static int row_columns(const TabMenuRow *row)
{
    if (row->kind == TAB_MENU_COLORS)
        return 1 + TAB_COLOR_COUNT;
    if (row->kind == TAB_MENU_ICONS)
        return 1 + tab_icon_count();
    return 0;
}

static void add_row(TabUiState *t, TabMenuKind kind, int arg, const char *label)
{
    if (t->row_count == TAB_MENU_ROWS_MAX)
        return;
    t->rows[t->row_count].kind = kind;
    t->rows[t->row_count].arg = arg;
    snprintf(t->rows[t->row_count].label, sizeof t->rows[0].label, "%s", label);
    t->row_count++;
}

static int current_column(App *app, const TabMenuRow *row)
{
    Tab *tab = find_tab(app, app->tab_ui.menu_tab, nullptr, nullptr);

    if (!tab)
        return 0;
    if (row->kind == TAB_MENU_COLORS)
        return tab->color;
    if (row->kind == TAB_MENU_ICONS)
        return tab->icon[0] ? tab_icon_find(tab->icon) + 1 : 0;
    return 0;
}

bool tab_ui_menu_open(App *app, uint32_t tab_id, float px, float py)
{
    TabUiState *t = &app->tab_ui;
    Layout *l = &app->layout;
    int w, i;
    Tab *tab = find_tab(app, tab_id, &w, &i);
    Workspace *ws;
    bool others = false;
    char label[96];

    if (!tab || w != l->active_workspace)
        return false;
    rename_finish(app, true);
    ws = l->workspaces[w];
    t->row_count = 0;
    t->menu_tab = tab_id;
    t->menu_x = px;
    t->menu_y = py;
    if (can_edit(app)) {
        add_row(t, TAB_MENU_RENAME, 0, TR("Rename"));
        if (tab->title[0])
            add_row(t, TAB_MENU_RESET_NAME, 0, TR("Reset name"));
        add_row(t, TAB_MENU_COLORS, 0, TR("Colour"));
        add_row(t, TAB_MENU_ICONS, 0, TR("Icon"));
        add_row(t, TAB_MENU_PIN, 0, tab->pinned ? TR("Unpin tab") : TR("Pin tab"));
    }
    add_row(t, TAB_MENU_DUPLICATE, 0, TR("Duplicate tab"));
    if (can_edit(app) && ws->tab_count > 1)
        for (int k = 0; k < l->workspace_count; k++) {
            if (k == w)
                continue;
            snprintf(label, sizeof label, TR("Move to %s"), l->workspaces[k]->name);
            add_row(t, TAB_MENU_MOVE_WORKSPACE, k, label);
        }
    for (int k = 0; k < ws->tab_count; k++)
        others = others || (ws->tabs[k] != tab && !ws->tabs[k]->pinned);
    if (others && can_edit(app))
        add_row(t, TAB_MENU_CLOSE_OTHERS, 0, TR("Close other tabs"));
    add_row(t, TAB_MENU_CLOSE, 0, TR("Close tab"));
    t->selected = 0;
    t->column = 0;
    t->menu_open = true;
    app->needs_redraw = true;
    return true;
}

void tab_ui_menu_close(App *app)
{
    if (app->tab_ui.menu_open)
        app->needs_redraw = true;
    app->tab_ui.menu_open = false;
}

static void menu_activate(App *app, int row, int column)
{
    TabUiState *t = &app->tab_ui;
    TabMenuRow chosen;
    uint32_t id = t->menu_tab;
    int w, index;

    if (row < 0 || row >= t->row_count)
        return;
    chosen = t->rows[row];
    tab_ui_menu_close(app);
    if (!find_tab(app, id, &w, &index))
        return;
    switch (chosen.kind) {
    case TAB_MENU_RENAME:
        tab_ui_rename_begin(app, id);
        break;
    case TAB_MENU_RESET_NAME:
        tab_ui_set_name(app, id, "");
        break;
    case TAB_MENU_COLORS:
        tab_ui_set_color(app, id, column);
        break;
    case TAB_MENU_ICONS:
        tab_ui_set_icon(app, id, column > 0 ? tab_icon_glyph(column - 1) : "");
        break;
    case TAB_MENU_PIN:
        toggle_pin(app, id);
        break;
    case TAB_MENU_DUPLICATE:
        app_focus_tab_id(app, id);
        app_duplicate_tab(app);
        break;
    case TAB_MENU_MOVE_WORKSPACE:
        move_tab_to_workspace(app, id, chosen.arg);
        break;
    case TAB_MENU_CLOSE_OTHERS:
        close_others(app, id);
        break;
    case TAB_MENU_CLOSE:
        app_request_close_tab(app, index);
        break;
    }
    app->needs_redraw = true;
}

static bool menu_hit(App *app, float px, float py, int *row, int *column)
{
    MenuGeo g = menu_geo(app);
    int r, cols;

    if (px < g.x || px >= g.x + g.w || py < g.y + g.pad || py >= g.y + g.h - g.pad)
        return false;
    r = (int)((py - g.y - g.pad) / g.row_h);
    if (r < 0 || r >= app->tab_ui.row_count)
        return false;
    *row = r;
    *column = -1;
    cols = row_columns(&app->tab_ui.rows[r]);
    if (cols) {
        float cx = px - (g.x + g.pad + g.label_w);
        int c = cx >= 0.0f ? (int)(cx / g.cell) : -1;
        *column = c < cols ? c : -1;
    }
    return true;
}

bool tab_ui_menu_rect(App *app, int row, int column, SDL_FRect *out)
{
    MenuGeo g;

    if (!app->tab_ui.menu_open || row < 0 || row >= app->tab_ui.row_count)
        return false;
    g = menu_geo(app);
    out->y = g.y + g.pad + (float)row * g.row_h;
    out->h = g.row_h;
    if (column < 0) {
        out->x = g.x + g.pad;
        out->w = g.w - 2.0f * g.pad;
        return true;
    }
    if (column >= row_columns(&app->tab_ui.rows[row]))
        return false;
    out->x = g.x + g.pad + g.label_w + (float)column * g.cell;
    out->w = g.cell;
    return true;
}

static bool menu_key(App *app, const SDL_KeyboardEvent *event)
{
    TabUiState *t = &app->tab_ui;
    int cols = t->row_count ? row_columns(&t->rows[t->selected]) : 0;

    switch (event->key) {
    case SDLK_ESCAPE:
        tab_ui_menu_close(app);
        break;
    case SDLK_UP:
    case SDLK_DOWN:
        t->selected = (t->selected + (event->key == SDLK_UP ? t->row_count - 1 : 1)) % t->row_count;
        t->column = current_column(app, &t->rows[t->selected]);
        break;
    case SDLK_LEFT:
    case SDLK_RIGHT:
        if (cols)
            t->column = (t->column + (event->key == SDLK_LEFT ? cols - 1 : 1)) % cols;
        break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
        menu_activate(app, t->selected, t->column);
        break;
    default:
        break;
    }
    app->needs_redraw = true;
    return true;
}

void tab_ui_draw(App *app)
{
    TabUiState *t = &app->tab_ui;
    MenuGeo g;
    bool light = ((int)app->settings.colors.background.r + (int)app->settings.colors.background.g +
                  (int)app->settings.colors.background.b) > 384;
    SDL_Color bg = light ? (SDL_Color){ 246, 248, 251, 250 } : (SDL_Color){ 28, 32, 40, 250 };
    SDL_Color sel = light ? (SDL_Color){ 205, 222, 240, 255 } : (SDL_Color){ 52, 78, 104, 255 };
    SDL_Color fg = light ? (SDL_Color){ 24, 30, 38, 255 } : (SDL_Color){ 230, 235, 242, 255 };
    SDL_Color dim = light ? (SDL_Color){ 100, 108, 120, 255 } : (SDL_Color){ 140, 150, 165, 255 };
    SDL_Color accent = light ? (SDL_Color){ 24, 116, 178, 255 } : (SDL_Color){ 136, 192, 208, 255 };
    float s = app->display_scale;

    if (!t->menu_open)
        return;
    g = menu_geo(app);
    chrome_fill_rect(app->renderer, g.x - 1.0f, g.y - 1.0f, g.w + 2.0f, g.h + 2.0f, accent);
    chrome_fill_rect(app->renderer, g.x, g.y, g.w, g.h, bg);
    for (int r = 0; r < t->row_count; r++) {
        const TabMenuRow *row = &t->rows[r];
        float ry = g.y + g.pad + (float)r * g.row_h;
        float ty = ry + 4.0f * s;
        int cols = row_columns(row);
        int now = current_column(app, row);
        float x = g.x + g.pad + g.cw;

        if (r == t->selected && !cols)
            chrome_fill_rect(app->renderer, g.x + g.pad, ry, g.w - 2.0f * g.pad, g.row_h, sel);
        for (const char *p = row->label; *p && (!cols || p - row->label < 7);) {
            char utf8[8];
            char *end;
            Uint32 cp = SDL_StepUTF8(&p, NULL);

            if (!cp)
                break;
            end = SDL_UCS4ToUTF8(cp, utf8);
            *end = '\0';
            glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8), x, ty, false, false,
                             cols ? dim : fg);
            x += g.cw;
        }
        for (int c = 0; c < cols; c++) {
            float cx = g.x + g.pad + g.label_w + (float)c * g.cell;
            float box = g.cell - 6.0f * s;
            bool focused = r == t->selected && c == t->column;

            if (focused)
                chrome_fill_rect(app->renderer, cx, ry + 1.0f * s, g.cell, g.row_h - 2.0f * s, sel);
            if (c == now)
                chrome_fill_rect(app->renderer, cx + 1.0f * s, ry + g.row_h - 3.0f * s,
                                 g.cell - 2.0f * s, 2.0f * s, accent);
            if (row->kind == TAB_MENU_COLORS) {
                TabRgb rgb;
                float side = SDL_min(box, g.row_h - 8.0f * s);
                float sx = cx + (g.cell - side) * 0.5f;
                float sy = ry + (g.row_h - side) * 0.5f;

                if (tab_color_rgb(c, &rgb))
                    ui_render_fill_rounded_rect(app->renderer, sx, sy, side, side, 3.0f * s,
                                                (SDL_Color){ rgb.r, rgb.g, rgb.b, 255 });
                else
                    glyphs_draw_text(&app->glyphs, "-", 1, cx + g.cw, ty, false, false, dim);
            } else {
                const char *glyph = c > 0 ? tab_icon_glyph(c - 1) : "-";

                glyphs_draw_text(&app->glyphs, glyph, strlen(glyph), cx + g.cw, ty, false,
                                 false, c > 0 ? fg : dim);
            }
        }
    }
}

/* ---- mouse ---------------------------------------------------------------- */

bool tab_ui_mouse_down(App *app, const SDL_MouseButtonEvent *event)
{
    TabUiState *t = &app->tab_ui;
    Workspace *ws = layout_active_workspace(&app->layout);
    float px = event->x, py = event->y;
    int index = -1, row, column;
    bool close = false, is_new = false, on_strip;

    chrome_pointer_to_pixels(app, &px, &py);
    if (t->menu_open) {
        if (menu_hit(app, px, py, &row, &column)) {
            if (event->button == SDL_BUTTON_LEFT && (!row_columns(&t->rows[row]) || column >= 0))
                menu_activate(app, row, column);
        } else {
            tab_ui_menu_close(app);
        }
        return true;
    }
    on_strip = chrome_tab_hit(app, event->x, event->y, &index, &close, &is_new);
    if (t->renaming) {
        Tab *editing = find_tab(app, t->rename_tab, nullptr, nullptr);

        if (on_strip && index >= 0 && ws && ws->tabs[index] == editing &&
            event->button == SDL_BUTTON_LEFT)
            return true;   /* a click in the field keeps editing */
        rename_finish(app, true);
    }
    if (!on_strip || !ws)
        return false;
    if (is_new) {
        if (event->button == SDL_BUTTON_LEFT)
            app_new_tab(app);
        return true;
    }
    if (index < 0)
        return true;
    switch (event->button) {
    case SDL_BUTTON_RIGHT:
        tab_ui_menu_open(app, ws->tabs[index]->id, px, py);
        return true;
    case SDL_BUTTON_MIDDLE:
        app_request_close_tab(app, index);
        return true;
    case SDL_BUTTON_LEFT:
        if (close) {
            app_request_close_tab(app, index);
            return true;
        }
        app_switch_tab(app, index);
        ws = layout_active_workspace(&app->layout);
        if (!ws || index >= ws->tab_count)
            return true;
        if (event->clicks >= 2) {
            tab_ui_rename_begin(app, ws->tabs[index]->id);
            return true;
        }
        t->pressed = true;
        t->dragging = false;
        t->drag_tab = ws->tabs[index]->id;
        t->press_x = px;
        return true;
    default:
        return true;
    }
}

void tab_ui_mouse_motion(App *app, float x, float y)
{
    TabUiState *t = &app->tab_ui;
    float px = x, py = y;
    int row, column;

    chrome_pointer_to_pixels(app, &px, &py);
    if (t->menu_open && menu_hit(app, px, py, &row, &column) &&
        (row != t->selected || (column >= 0 && column != t->column))) {
        t->selected = row;
        t->column = column >= 0 ? column : current_column(app, &t->rows[row]);
        app->needs_redraw = true;
    }
    if (!t->pressed)
        return;
    if (!t->dragging && fabsf(px - t->press_x) > 6.0f * app->display_scale)
        t->dragging = can_edit(app);
    if (t->dragging) {
        int w, from;
        int to = chrome_tab_drop_index(app, px);

        if (find_tab(app, t->drag_tab, &w, &from) && w == app->layout.active_workspace &&
            to >= 0 && to != from) {
            layout_move_tab(app->layout.workspaces[w], from, to);
            app->tab_hover = -1;
            app->needs_redraw = true;
        }
    }
}

bool tab_ui_mouse_up(App *app, const SDL_MouseButtonEvent *event)
{
    TabUiState *t = &app->tab_ui;
    bool was = t->dragging;

    if (event->button != SDL_BUTTON_LEFT || !t->pressed)
        return false;
    t->pressed = false;
    t->dragging = false;
    if (was)
        commit(app);
    return was;
}

/* ---- keyboard and actions -------------------------------------------------- */

bool tab_ui_key(App *app, const SDL_KeyboardEvent *event)
{
    if (app->tab_ui.menu_open)
        return menu_key(app, event);
    if (app->tab_ui.renaming)
        return rename_key(app, event);
    return false;
}

bool tab_ui_action(App *app, KeyAction action)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    Tab *tab = layout_active_tab(&app->layout);
    SDL_FRect rect;

    if (!tab)
        return false;
    switch (action) {
    case KEY_ACTION_RENAME_TAB:
        if (!chrome_tab_strip_visible(app)) {
            toast_show(TOAST_INFO, TR("Show the tab bar to rename tabs"));
            return false;
        }
        return tab_ui_rename_begin(app, tab->id);
    case KEY_ACTION_RESET_TAB_NAME:
        return tab_ui_set_name(app, tab->id, "");
    case KEY_ACTION_TAB_MENU:
        if (chrome_tab_rect(app, ws->active_tab, &rect))
            return tab_ui_menu_open(app, tab->id, rect.x, rect.y + rect.h);
        return tab_ui_menu_open(app, tab->id, (float)app->grid_left, (float)app->grid_top);
    case KEY_ACTION_PIN_TAB:
        return toggle_pin(app, tab->id);
    case KEY_ACTION_MOVE_TAB_LEFT:
        return move_active_tab(app, -1);
    case KEY_ACTION_MOVE_TAB_RIGHT:
        return move_active_tab(app, 1);
    case KEY_ACTION_CLOSE_OTHER_TABS:
        return close_others(app, tab->id);
    case KEY_ACTION_MOVE_PANE_TO_NEW_TAB:
        return move_pane(app, MOVE_NEW_TAB);
    case KEY_ACTION_MOVE_PANE_TO_NEXT_TAB:
        return move_pane(app, MOVE_NEXT_TAB);
    case KEY_ACTION_MOVE_PANE_TO_PREV_TAB:
        return move_pane(app, MOVE_PREV_TAB);
    case KEY_ACTION_MOVE_PANE_TO_NEXT_WORKSPACE:
        return move_pane(app, MOVE_NEXT_WORKSPACE);
    case KEY_ACTION_ROTATE_PANES:
        return rotate(app, 1);
    case KEY_ACTION_ROTATE_PANES_REVERSE:
        return rotate(app, -1);
    case KEY_ACTION_EQUALIZE_PANES:
        return equalize(app);
    case KEY_ACTION_LAYOUT_GRID:
        return apply_builtin(app, LAYOUT_PRESET_GRID);
    case KEY_ACTION_LAYOUT_MAIN_STACK:
        return apply_builtin(app, LAYOUT_PRESET_MAIN_STACK);
    case KEY_ACTION_LAYOUT_COLUMNS:
        return apply_builtin(app, LAYOUT_PRESET_COLUMNS);
    case KEY_ACTION_SAVE_LAYOUT_PRESET:
        app->tab_ui.prompt_save = true;
        palette_ui_prompt(app, TR("Name for this layout (Enter saves, Escape cancels)"));
        return true;
    default:
        return false;
    }
}

void tab_ui_free(App *app)
{
    free(app->tab_ui.presets);
    app->tab_ui.presets = nullptr;
    app->tab_ui.presets_loaded = false;
}
