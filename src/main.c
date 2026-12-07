/*
 * termica - application entry point, setup, timers and event loop.
 *
 * The pieces live in their own files:
 *   app.h       shared App state and constants
 *   session.c   per-session terminal, ConPTY, selection and IME state
 *   input.c     keyboard, text/IME, pointer, focus and clipboard policy
 *   render.c    frame rendering from libghostty's render state
 *   chrome.c    window chrome geometry, title bar, scrollbar and status bar
 *   term.c      the libghostty-vt wrapper (screen, encoders, replies,
 *               scrolling, selection)
 *   pty.c       ConPTY: the child process, the pipes, the reader thread
 *   embed.c     the fonts compiled into the executable
 *   glyph.c     fonts, the glyph cache, drawing text
 *   style.c     terminal cell style -> colors and flags
 *   panel.c     the rounded translucent panel
 *   geometry.c  the squircle corner curve
 *   window.c    the SDL window and the Windows 11 chrome
 *
 * Usage:  termica [--version|--selftest] [font path or family name] [point-size]
 *
 * Strict C99. Windows-only bits are behind #ifdef _WIN32.
 */

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3_ttf/SDL_ttf.h>

#include "app.h"
#include "chrome.h"
#include "clipboard.h"
#include "desktop_signal.h"
#include "diagnostics.h"
#include "config_watch.h"
#include "toast.h"
#include "console.h"
#include "embed.h"
#include "font_lookup.h"
#include "input.h"
#include "image.h"
#include "mux_ipc.h"
#include "mux_server.h"
#include "render.h"
#include "session_store.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Grid layout and pty/timer wake callbacks                                   */
/* ------------------------------------------------------------------------- */

static void free_app_pane(Pane *p, void *ctx)
{
    (void)ctx;
    if (p && p->session) {
        render_free_session(p->session);
        session_free(p->session);
        free(p->session);
        p->session = NULL;
    }
}

static void on_mux_write(void *ctx, uint32_t pane_id,
                         const void *data, size_t len)
{
    App *app = (App *)ctx;

    if (app && app->mux_client)
        mux_client_send_input(app->mux_client, pane_id, data, len);
}

static void on_mux_resize(void *ctx, uint32_t pane_id,
                          uint16_t cols, uint16_t rows)
{
    App *app = (App *)ctx;

    if (app && app->mux_client)
        mux_client_send_resize(app->mux_client, pane_id, cols, rows);
}

static void on_mux_client_event(void *userdata)
{
    SDL_Event event;

    (void)userdata;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_MUX;
    SDL_PushEvent(&event);
}

static Session *create_app_session(App *app, uint16_t cols, uint16_t rows,
                                   uint32_t mux_pane_id)
{
    Session *s = (Session *)calloc(1, sizeof *s);

    if (!s)
        return NULL;
    if (!session_init(s, cols > 0 ? cols : 80, rows > 0 ? rows : 24,
                      input_handle_clipboard_write, app)) {
        free(s);
        return NULL;
    }
    term_set_clipboard_read(&s->term, clipboard_handle_read, app);
    term_set_scrollback_lines(&s->term, (size_t)app->settings.scrollback_lines);
    s->term.progress_changed = true;
    term_set_colors(&s->term, &app->settings.colors);
    if (app->glyphs.cell_width > 0 && app->glyphs.cell_height > 0) {
        term_resize(&s->term, cols > 0 ? cols : 80, rows > 0 ? rows : 24,
                    (uint32_t)app->glyphs.cell_width,
                    (uint32_t)app->glyphs.cell_height);
    }
    if (mux_pane_id != 0 && app->mux_client) {
        s->mux_pane_id = mux_pane_id;
        s->mux_write_fn = on_mux_write;
        s->mux_write_ctx = app;
        s->mux_resize_fn = on_mux_resize;
        s->mux_resize_ctx = app;
    }
    return s;
}

/* Fit split panes and grids to the window: below drag/tab strip, above/below
 * status bar, inside side padding. Resizes every pane whose cell grid changed. */
void app_fit_layout(App *app)
{
    int pixel_width = 0;
    int pixel_height = 0;
    int padding;
    int divider_px;
    int wi;
    int pi;
    Tab *active_tab;
    Pane *active_pane;

    if (!app || !app->window)
        return;
    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    padding = chrome_padding(app);
    app->view_left = padding;
    app->view_top = chrome_top(app);
    app->view_width = pixel_width - 2 * padding;
    app->view_height = pixel_height - app->view_top - padding -
                       chrome_statusbar_bottom_height(app);
    if (app->glyphs.cell_width > 0 && app->view_width < app->glyphs.cell_width)
        app->view_width = app->glyphs.cell_width;
    if (app->glyphs.cell_height > 0 && app->view_height < app->glyphs.cell_height)
        app->view_height = app->glyphs.cell_height;

    divider_px = (int)((float)app->settings.split_divider_width *
                       app->display_scale + 0.5f);
    if (divider_px < 1)
        divider_px = 1;

    active_tab = layout_active_tab(&app->layout);
    for (wi = 0; wi < app->layout.workspace_count; wi++) {
        Workspace *ws = app->layout.workspaces[wi];
        int ti;
        if (!ws) continue;
        for (ti = 0; ti < ws->tab_count; ti++) {
            Tab *tab = ws->tabs[ti];
            if (tab && tab != active_tab) {
                layout_compute(&app->layout, tab, app->view_left, app->view_top,
                               app->view_width, app->view_height, divider_px,
                               app->glyphs.cell_width, app->glyphs.cell_height);
            }
        }
    }
    if (active_tab) {
        layout_compute(&app->layout, active_tab, app->view_left, app->view_top,
                       app->view_width, app->view_height, divider_px,
                       app->glyphs.cell_width, app->glyphs.cell_height);
    }

    for (pi = 0; pi < app->layout.pane_count; pi++) {
        Pane *p = app->layout.panes[pi];
        Session *s = p ? p->session : NULL;
        int grid_right;
        int grid_bottom;

        if (!p || !s)
            continue;
        if (p->columns < 1) p->columns = 1;
        if (p->rows < 1) p->rows = 1;
        if ((int)s->term.columns != p->columns || (int)s->term.rows != p->rows) {
            session_resize(s, (uint16_t)p->columns, (uint16_t)p->rows,
                           (uint32_t)app->glyphs.cell_width,
                           (uint32_t)app->glyphs.cell_height);
        }
        grid_right = p->grid_left + p->columns * app->glyphs.cell_width;
        grid_bottom = p->grid_top + p->rows * app->glyphs.cell_height;
        session_update_geometry(s, (uint32_t)pixel_width,
                                (uint32_t)pixel_height,
                                (uint32_t)p->grid_left, (uint32_t)p->grid_top,
                                (uint32_t)grid_right, (uint32_t)grid_bottom);
    }

    active_pane = layout_active_pane(&app->layout);
    if (active_pane && active_pane->visible) {
        app->grid_left = active_pane->grid_left;
        app->grid_top = active_pane->grid_top;
        app->columns = active_pane->columns;
        app->rows = active_pane->rows;
    } else {
        app->grid_left = app->view_left;
        app->grid_top = app->view_top;
        app->columns = app->glyphs.cell_width > 0
            ? app->view_width / app->glyphs.cell_width : 80;
        app->rows = app->glyphs.cell_height > 0
            ? app->view_height / app->glyphs.cell_height : 24;
        if (app->columns < 1) app->columns = 1;
        if (app->rows < 1) app->rows = 1;
    }

    /* The window region, Liquid Glass screen coordinates and clickable tab
     * region follow the window size. */
    window_sync_chrome(app->window, app->backdrop, app->decoration,
                       chrome_corner_radius(app));
    if (window_backdrop_is_glass(app->backdrop))
        glass_sync_window_rect(&app->glass, app->window);
    chrome_sync_tab_hit_region(app);
    app->needs_redraw = true;
}

static void fit_grid(App *app)
{
    app_fit_layout(app);
}

static void open_statusbar_font(App *app, const char *grid_font_path);

static bool open_grid_font(App *app, Glyphs *out, float point_size,
                           float scale)
{
    const char *path = app->font_path[0] ? app->font_path : NULL;
    const char *fallbacks[SETTINGS_MAX_FALLBACKS];
    int i;

    for (i = 0; i < app->settings.font_fallback_count; i++)
        fallbacks[i] = app->settings.font_fallback[i];
    return glyphs_open_ex(out, app->renderer, path,
                          app->settings.font_fallback_count > 0 ? fallbacks
                                                                : NULL,
                          app->settings.font_fallback_count, point_size, scale);
}

void app_set_font_size(App *app, float point_size)
{
    Glyphs next;

    if (point_size < 4.0f)
        point_size = 4.0f;
    if (point_size > 200.0f)
        point_size = 200.0f;
    if (fabsf(point_size - app->current_point_size) < 0.01f)
        return;

    if (!open_grid_font(app, &next, point_size, app->display_scale)) {
        toast_show(TOAST_ERROR, "Could not load font at requested size");
        return;
    }
    glyphs_close(&app->glyphs);
    app->glyphs = next;
    render_invalidate(app);
    app->current_point_size = point_size;
    {
        char msg[48];
        snprintf(msg, sizeof msg, "Font size: %.0f pt", (double)point_size);
        toast_show(TOAST_INFO, msg);
    }
    fit_grid(app);
}

static void handle_display_scale_changed(App *app)
{
    float new_scale = SDL_GetWindowDisplayScale(app->window);
    const char *path = app->font_path[0] ? app->font_path : NULL;
    Glyphs next_glyphs;
    Panel next_panel;

    if (new_scale <= 0.0f || fabsf(new_scale - app->display_scale) < 0.001f)
        return;

    app->display_scale = new_scale;
    if (open_grid_font(app, &next_glyphs, app->current_point_size, new_scale)) {
        glyphs_close(&app->glyphs);
        app->glyphs = next_glyphs;
        render_invalidate(app);
    }
    if (panel_init(&next_panel, app->renderer, new_scale)) {
        panel_free(&app->panel);
        app->panel = next_panel;
    }
    {
        Glass next_glass;
        if (glass_init(&next_glass, app->renderer, new_scale)) {
            glass_free(&app->glass);
            app->glass = next_glass;
            glass_sync_window_rect(&app->glass, app->window);
        }
    }
    glyphs_close(&app->statusbar_glyphs);
    open_statusbar_font(app, path);
    fit_grid(app);
}

static void on_pty_output(void *userdata);

static void refresh_git_for_active(App *app)
{
    const Session *s = app_active_session_const(app);

    app->git_have = false;
    if (app->git && s) {
        git_request(app->git, term_pwd(&s->term));
        app->last_git_request_ms = SDL_GetTicks();
    }
}

static void after_focus_change(App *app)
{
    Session *s = app_active_session(app);

    input_autoscroll_start(app, 0);
    app->drag_divider = NULL;
    app->hover_divider = NULL;
    render_invalidate(app);
    if (s) {
        s->term.progress_changed = true;
        app->command_was_running = s->term.command_running;
    }
    app_fit_layout(app);
    refresh_git_for_active(app);
    app->needs_redraw = true;
}

bool app_new_tab(App *app)
{
    Workspace *ws;
    Session *s;
    Pane *p;
    Tab *tab;
    uint16_t cols = (uint16_t)(app->columns > 0 ? app->columns : 80);
    uint16_t rows = (uint16_t)(app->rows > 0 ? app->rows : 24);

    if (app->mux_client) {
        const Pane *cur = layout_active_pane(&app->layout);
        const char *cwd = (cur && cur->session) ? term_pwd(&cur->session->term) : NULL;
        return mux_client_send_new_tab(app->mux_client,
                                       (uint32_t)app->layout.active_workspace,
                                       cols, rows, cwd);
    }

    ws = layout_active_workspace(&app->layout);
    if (!ws)
        ws = layout_add_workspace(&app->layout, "main");
    if (!ws || ws->tab_count >= LAYOUT_MAX_TABS ||
        app->layout.pane_count >= LAYOUT_MAX_PANES) {
        toast_show(TOAST_WARNING, "Maximum number of tabs reached");
        return false;
    }

    s = create_app_session(app, cols, rows, 0);
    if (!s)
        return false;
    p = layout_create_pane(&app->layout, 0, s);
    if (!p) {
        session_free(s);
        free(s);
        return false;
    }
    tab = layout_add_tab(&app->layout, ws, p);
    if (!tab) {
        layout_free(&app->layout, free_app_pane, NULL);
        return false;
    }

    input_autoscroll_start(app, 0);
    render_invalidate(app);
    app_fit_layout(app);
    session_spawn_shell(s, &app->settings, (uint16_t)p->columns,
                        (uint16_t)p->rows, on_pty_output, app);
    app->session_dirty = true;
    refresh_git_for_active(app);
    app->needs_redraw = true;
    return true;
}

void app_close_tab(App *app, int index)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    Tab *tab;

    if (!ws || index < 0 || index >= ws->tab_count)
        return;

    if (app->mux_client) {
        Pane *panes[LAYOUT_MAX_PANES];
        int count, i;
        tab = ws->tabs[index];
        count = layout_collect_tab_panes(&app->layout, tab, panes,
                                         LAYOUT_MAX_PANES);
        for (i = 0; i < count; i++)
            mux_client_send_close_pane(app->mux_client, panes[i]->id);
        return;
    }

    render_invalidate(app);
    input_autoscroll_start(app, 0);
    layout_remove_tab(&app->layout, ws, index, free_app_pane, NULL);
    app->tab_hover = -1;
    app->tab_new_hover = false;

    if (ws->tab_count == 0) {
        layout_remove_workspace(&app->layout, app->layout.active_workspace,
                                free_app_pane, NULL);
        if (app->layout.workspace_count == 0) {
            app->running = false;
            return;
        }
    }
    app->session_dirty = true;
    after_focus_change(app);
}

void app_switch_tab(App *app, int index)
{
    Workspace *ws = layout_active_workspace(&app->layout);

    if (!ws || ws->tab_count <= 0)
        return;
    if (index < 0)
        index = 0;
    if (index >= ws->tab_count)
        index = ws->tab_count - 1;
    if (index == ws->active_tab)
        return;
    ws->active_tab = index;
    app->session_dirty = true;
    after_focus_change(app);
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

void app_next_tab(App *app, int delta)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    int next;

    if (!ws || ws->tab_count <= 1)
        return;
    next = (ws->active_tab + delta) % ws->tab_count;
    if (next < 0)
        next += ws->tab_count;
    app_switch_tab(app, next);
}

bool app_split_pane(App *app, SplitDir dir)
{
    Tab *tab = layout_active_tab(&app->layout);
    Pane *active = layout_active_pane(&app->layout);
    const char *cwd = NULL;
    uint16_t cols;
    uint16_t rows;
    Session *s;
    Pane *np;

    if (!tab || !active)
        return false;
    if (active->session)
        cwd = term_pwd(&active->session->term);
    cols = (uint16_t)(dir == SPLIT_LEFT_RIGHT
                          ? (active->columns > 1 ? active->columns / 2 : 1)
                          : active->columns);
    rows = (uint16_t)(dir == SPLIT_TOP_BOTTOM
                          ? (active->rows > 1 ? active->rows / 2 : 1)
                          : active->rows);

    if (app->mux_client) {
        return mux_client_send_split(app->mux_client, active->id, dir, 0.5f,
                                     cols, rows, cwd);
    }

    if (app->layout.pane_count >= LAYOUT_MAX_PANES) {
        toast_show(TOAST_WARNING, "Maximum number of panes reached");
        return false;
    }
    s = create_app_session(app, cols, rows, 0);
    if (!s)
        return false;
    np = layout_create_pane(&app->layout, 0, s);
    if (!np || !layout_split_pane(&app->layout, tab, active->id, dir, 0.5f, np)) {
        if (np)
            layout_close_pane(&app->layout, tab, np->id, free_app_pane, NULL);
        else {
            session_free(s);
            free(s);
        }
        return false;
    }
    app_fit_layout(app);
    session_spawn_shell_in_cwd(s, &app->settings, cwd,
                               (uint16_t)np->columns, (uint16_t)np->rows,
                               on_pty_output, app);
    app->session_dirty = true;
    after_focus_change(app);
    return true;
}

void app_close_pane(App *app, uint32_t pane_id)
{
    int wi, ti;

    if (app->mux_client) {
        mux_client_send_close_pane(app->mux_client, pane_id);
        return;
    }

    for (wi = 0; wi < app->layout.workspace_count; wi++) {
        Workspace *ws = app->layout.workspaces[wi];
        if (!ws) continue;
        for (ti = 0; ti < ws->tab_count; ti++) {
            Tab *tab = ws->tabs[ti];
            Pane *panes[LAYOUT_MAX_PANES];
            int count, pi;
            if (!tab) continue;
            count = layout_collect_tab_panes(&app->layout, tab, panes,
                                             LAYOUT_MAX_PANES);
            for (pi = 0; pi < count; pi++) {
                if (panes[pi]->id == pane_id) {
                    if (!layout_close_pane(&app->layout, tab, pane_id,
                                           free_app_pane, NULL)) {
                        layout_remove_tab(&app->layout, ws, ti,
                                          free_app_pane, NULL);
                        if (ws->tab_count == 0) {
                            layout_remove_workspace(&app->layout, wi,
                                                    free_app_pane, NULL);
                        }
                    }
                    if (app->layout.workspace_count == 0 ||
                        app->layout.pane_count == 0) {
                        app->running = false;
                        return;
                    }
                    app->session_dirty = true;
                    after_focus_change(app);
                    return;
                }
            }
        }
    }
}

void app_focus_pane(App *app, uint32_t pane_id)
{
    Tab *tab = layout_active_tab(&app->layout);
    Pane *p = layout_find_pane(&app->layout, pane_id);

    if (!tab || !p || tab->active_pane_id == pane_id)
        return;
    tab->active_pane_id = pane_id;
    app->session_dirty = true;
    after_focus_change(app);
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

void app_focus_direction(App *app, FocusDir dir)
{
    Tab *tab = layout_active_tab(&app->layout);
    uint32_t next;

    if (!tab)
        return;
    next = layout_focus_direction(&app->layout, tab, dir);
    if (next == 0)
        return;
    app->session_dirty = true;
    after_focus_change(app);
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

void app_resize_pane(App *app, FocusDir dir, float delta)
{
    Tab *tab = layout_active_tab(&app->layout);

    if (!tab || !layout_resize_pane(tab, tab->active_pane_id, dir, delta))
        return;
    app->session_dirty = true;
    app_fit_layout(app);
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

void app_swap_pane(App *app, int delta)
{
    Tab *tab = layout_active_tab(&app->layout);

    if (!tab || !layout_swap_pane(tab, tab->active_pane_id, delta))
        return;
    app->session_dirty = true;
    after_focus_change(app);
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

void app_toggle_pane_zoom(App *app)
{
    Tab *tab = layout_active_tab(&app->layout);
    bool zoomed;

    if (!tab || layout_tab_pane_count(tab) <= 1)
        return;
    zoomed = layout_toggle_zoom(tab);
    app->session_dirty = true;
    after_focus_change(app);
    toast_show(TOAST_INFO, zoomed ? "Pane zoomed" : "Pane unzoomed");
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

bool app_new_workspace(App *app, const char *name)
{
    Workspace *ws;
    Session *s;
    Pane *p;
    uint16_t cols = (uint16_t)(app->columns > 0 ? app->columns : 80);
    uint16_t rows = (uint16_t)(app->rows > 0 ? app->rows : 24);

    if (app->mux_client) {
        const Pane *cur = layout_active_pane(&app->layout);
        const char *cwd = (cur && cur->session) ? term_pwd(&cur->session->term) : NULL;
        return mux_client_send_new_workspace(app->mux_client, name, cols, rows, cwd);
    }

    if (app->layout.workspace_count >= LAYOUT_MAX_WORKSPACES ||
        app->layout.pane_count >= LAYOUT_MAX_PANES) {
        toast_show(TOAST_WARNING, "Maximum workspaces reached");
        return false;
    }
    ws = layout_add_workspace(&app->layout, name);
    if (!ws)
        return false;
    s = create_app_session(app, cols, rows, 0);
    p = s ? layout_create_pane(&app->layout, 0, s) : NULL;
    if (!p || !layout_add_tab(&app->layout, ws, p)) {
        if (s) {
            session_free(s);
            free(s);
        }
        return false;
    }
    app_fit_layout(app);
    session_spawn_shell(s, &app->settings, (uint16_t)p->columns,
                        (uint16_t)p->rows, on_pty_output, app);
    app->session_dirty = true;
    after_focus_change(app);
    {
        char msg[96];
        snprintf(msg, sizeof msg, "Workspace: %s", ws->name);
        toast_show(TOAST_INFO, msg);
    }
    return true;
}

void app_switch_workspace(App *app, int index)
{
    const Workspace *ws;
    char msg[96];

    if (app->layout.workspace_count <= 0)
        return;
    if (index < 0) index = 0;
    if (index >= app->layout.workspace_count)
        index = app->layout.workspace_count - 1;
    if (index == app->layout.active_workspace)
        return;
    app->layout.active_workspace = index;
    app->session_dirty = true;
    after_focus_change(app);
    ws = layout_active_workspace(&app->layout);
    if (ws) {
        snprintf(msg, sizeof msg, "Workspace: %s", ws->name);
        toast_show(TOAST_INFO, msg);
    }
    if (app->mux_client)
        mux_client_send_layout_sync(app->mux_client, &app->layout);
}

void app_next_workspace(App *app, int delta)
{
    int next;

    if (app->layout.workspace_count <= 1)
        return;
    next = (app->layout.active_workspace + delta) % app->layout.workspace_count;
    if (next < 0)
        next += app->layout.workspace_count;
    app_switch_workspace(app, next);
}

void app_mux_detach(App *app)
{
    if (!app->mux_client) {
        toast_show(TOAST_WARNING, "Not attached to a multiplexer daemon");
        return;
    }
    mux_client_detach(app->mux_client);
    app->mux_client = NULL;
    app->running = false;
}

bool app_restart_elevated(App *app)
{
    char error[256] = "";
    WindowElevateResult result;

    if (!app)
        return false;
    /* The daemon owns the ptys and runs with the token it was started with,
     * so an elevated GUI attached to an unelevated daemon would still fail
     * to host admin-only programs. */
    if (app->mux_client || mux_ipc_is_listening(app->mux_session_name)) {
        toast_show(TOAST_WARNING,
                   "Stop the multiplexer daemon before restarting elevated");
        return false;
    }
    if (app->settings.restore_session && !app->no_restore &&
        app->layout.pane_count > 0)
        app_save_session(app, false);

    result = window_restart_elevated(app->session_store_name, error,
                                     sizeof error);
    switch (result) {
    case WINDOW_ELEVATE_STARTED:
        app->restarting = true;
        toast_show(TOAST_INFO, "Restarting termica as administrator");
        app->running = false;
        return true;
    case WINDOW_ELEVATE_ALREADY:
        toast_show(TOAST_INFO, "Already running as administrator");
        return false;
    case WINDOW_ELEVATE_CANCELLED:
        toast_show(TOAST_INFO, "Administrator restart cancelled");
        return false;
    default:
        toast_show(TOAST_ERROR,
                   error[0] ? error
                            : "Could not restart as administrator");
        return false;
    }
}

void app_save_session(App *app, bool show_toast)
{
    int w = 0, h = 0;
    bool ok;

    if (!app || app->layout.pane_count <= 0)
        return;
    if (app->window)
        SDL_GetWindowSize(app->window, &w, &h);
    ok = session_store_save(&app->layout, NULL,
                            app->session_store_name[0]
                                ? app->session_store_name : "default",
                            app->settings.restore_scrollback, w, h);
    app->session_dirty = false;
    app->last_autosave_ms = SDL_GetTicks();
    if (show_toast) {
        toast_show(ok ? TOAST_INFO : TOAST_ERROR,
                   ok ? "Session saved" : "Could not save session");
    }
}

bool app_restore_session(App *app, bool show_toast)
{
    SavedSession *saved;
    Layout next;
    int pi, wi, ti;
    const char *sname = (app && app->session_store_name[0])
                            ? app->session_store_name : "default";

    if (!app || app->mux_client)
        return false;
    saved = (SavedSession *)calloc(1, sizeof *saved);
    if (!saved)
        return false;
    if (!session_store_load(NULL, sname, saved)) {
        free(saved);
        if (show_toast)
            toast_show(TOAST_WARNING, "No saved session found");
        return false;
    }

    layout_init(&next);
    for (pi = 0; pi < saved->pane_count; pi++) {
        const SavedPane *sp = &saved->panes[pi];
        Session *s = create_app_session(app, 80, 24, 0);
        Pane *p = s ? layout_create_pane(&next, sp->id, s) : NULL;
        if (!p) {
            if (s) {
                session_free(s);
                free(s);
            }
            continue;
        }
        if (sp->title[0])
            SDL_strlcpy(p->title_override, sp->title, sizeof p->title_override);
        if (sp->cwd[0])
            term_set_pwd(&s->term, sp->cwd);
        if (app->settings.restore_scrollback && sp->vt_path[0]) {
            size_t vt_len = 0;
            void *vt = SDL_LoadFile(sp->vt_path, &vt_len);
            if (vt && vt_len > 0)
                term_write(&s->term, vt, vt_len);
            if (vt)
                SDL_free(vt);
        }
    }

    for (wi = 0; wi < saved->workspace_count; wi++)
        layout_add_workspace(&next, saved->workspaces[wi].name);

    for (ti = 0; ti < saved->tab_count; ti++) {
        const SavedTab *st = &saved->tabs[ti];
        Workspace *ws;
        SplitNode *tree;
        Tab *tab;

        if (st->workspace_index < 0 ||
            st->workspace_index >= next.workspace_count)
            continue;
        ws = next.workspaces[st->workspace_index];
        if (!ws || ws->tab_count >= LAYOUT_MAX_TABS)
            continue;
        tree = session_store_parse_tree(st->tree);
        if (!tree)
            continue;
        tab = (Tab *)calloc(1, sizeof *tab);
        if (!tab) {
            layout_free_tree(tree);
            continue;
        }
        tab->id = next.next_id++;
        SDL_strlcpy(tab->title, st->title, sizeof tab->title);
        tab->root = tree;
        tab->active_pane_id = st->active_pane_id;
        tab->zoomed_pane_id = st->zoomed_pane_id;
        ws->tabs[ws->tab_count++] = tab;
    }

    for (wi = 0; wi < next.workspace_count; wi++) {
        Workspace *ws = next.workspaces[wi];
        if (saved->workspaces[wi].active_tab >= 0 &&
            saved->workspaces[wi].active_tab < ws->tab_count)
            ws->active_tab = saved->workspaces[wi].active_tab;
    }
    if (saved->active_workspace >= 0 &&
        saved->active_workspace < next.workspace_count)
        next.active_workspace = saved->active_workspace;

    if (next.pane_count == 0 || !layout_active_pane(&next)) {
        layout_free(&next, free_app_pane, NULL);
        free(saved);
        if (show_toast)
            toast_show(TOAST_WARNING, "Saved session is empty");
        return false;
    }

    layout_free(&app->layout, free_app_pane, NULL);
    app->layout = next;
    if (saved->win_w >= 320 && saved->win_h >= 200 && app->window)
        SDL_SetWindowSize(app->window, saved->win_w, saved->win_h);
    app_fit_layout(app);

    /* Spawn shells after final pane grids are computed so ConPTY starts cleanly. */
    for (pi = 0; pi < app->layout.pane_count; pi++) {
        Pane *p = app->layout.panes[pi];
        const char *cwd = (p && p->session) ? term_pwd(&p->session->term) : NULL;
        if (!p || !p->session)
            continue;
        session_spawn_shell_in_cwd(p->session, &app->settings, cwd,
                                   (uint16_t)p->columns, (uint16_t)p->rows,
                                   on_pty_output, app);
    }

    free(saved);
    app->session_dirty = false;
    after_focus_change(app);
    if (show_toast)
        toast_show(TOAST_INFO, "Session restored");
    return true;
}

/* The reader thread only announces that bytes are waiting. SDL_PushEvent is
 * thread-safe; a full queue means the main thread is already awake, so
 * retry briefly and let it drain. */
static void on_pty_output(void *userdata)
{
    SDL_Event event;
    int attempt;

    (void)userdata;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_PTY;
    for (attempt = 0; attempt < 100; attempt++) {
        if (SDL_PushEvent(&event))
            return;
        SDL_Delay(1);
    }
}

/* The cursor blink. A timer wakes the event loop twice a second so the
 * cursor can be drawn and not drawn. */
static Uint32 SDLCALL on_blink_timer(void *userdata, SDL_TimerID timer_id,
                                     Uint32 interval)
{
    SDL_Event event;

    (void)userdata;
    (void)timer_id;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_BLINK;
    SDL_PushEvent(&event);
    return interval;
}

/* The status bar timer: 100 ms wakes the event loop so the spinner can
 * advance and the clock can roll over. */
static Uint32 SDLCALL on_statusbar_timer(void *userdata, SDL_TimerID timer_id,
                                         Uint32 interval)
{
    SDL_Event event;

    (void)userdata;
    (void)timer_id;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_STATUSBAR;
    SDL_PushEvent(&event);
    return interval;
}

static void on_cava_frame(void *userdata)
{
    SDL_Event event;

    (void)userdata;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_CAVA;
    SDL_PushEvent(&event);
}

/* Start, restart, or stop the background cava subprocess so it only runs when
 * the status bar is visible and `$cava` appears in one of its format strings. */
static void sync_cava(App *app)
{
    const StatusbarModule *m = &app->statusbar.modules[STATUSBAR_CAVA];
    bool want = app->settings.statusbar && statusbar_uses_cava(&app->statusbar);
    int max_level = statusbar_cava_glyph_count(&app->statusbar) - 1;

    if (!want) {
        if (app->cava) {
            cava_close(app->cava);
            app->cava = NULL;
        }
        return;
    }
    if (app->cava &&
        app->cava_bars == m->bars &&
        app->cava_framerate == m->framerate &&
        app->cava_max_level == max_level &&
        strcmp(app->cava_path, m->cava_path) == 0)
        return;

    if (app->cava) {
        cava_close(app->cava);
        app->cava = NULL;
    }
    app->cava_bars = m->bars;
    app->cava_framerate = m->framerate;
    app->cava_max_level = max_level;
    SDL_strlcpy(app->cava_path, m->cava_path, sizeof app->cava_path);
    app->cava = cava_open(m->bars, m->framerate, max_level, m->cava_path,
                          on_cava_frame, app);
}

/* Kitty graphics animations ask for one redraw at a time. The frame computes
 * the next deadline, and the loop arms this timer for it. */
static Uint32 SDLCALL on_image_timer(void *userdata, SDL_TimerID timer_id,
                                     Uint32 interval)
{
    SDL_Event event;

    (void)userdata;
    (void)timer_id;
    (void)interval;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_IMAGE;
    SDL_PushEvent(&event);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Startup helpers                                                            */
/* ------------------------------------------------------------------------- */

/* Is this argument a point size rather than a font path? */
static bool is_point_size(const char *text, float *out)
{
    char *end = NULL;
    double value = strtod(text, &end);

    if (!end || end == text || *end != '\0' || value <= 0.0 || value > 200.0)
        return false;
    if (out)
        *out = (float)value;
    return true;
}

/* Command-line and configured faces precede the bundled font. */
static const char *pick_font(const char *requested, const char *from_settings)
{
    static const char *fallbacks[] = {
        "C:\\Windows\\Fonts\\consola.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        NULL
    };
    int index;

    if (requested)
        return requested;
    if (from_settings && from_settings[0])
        return from_settings;
    if (embedded_font_available())
        return NULL;
    for (index = 0; fallbacks[index]; index++) {
        SDL_IOStream *probe = SDL_IOFromFile(fallbacks[index], "rb");
        if (probe) {
            SDL_CloseIO(probe);
            return fallbacks[index];
        }
    }
    return NULL;
}

/* The status bar font is separate: smaller (never below 9 pt) and, when
 * installed, Geist Mono NF. It falls back to the grid font and then the
 * built-in Lilex Nerd Font, so the bar always has Nerd glyphs. */
static void open_statusbar_font(App *app, const char *grid_font_path)
{
    const char *face = app->statusbar.font[0] ? app->statusbar.font : NULL;
    const char *sb_font = NULL;
#ifdef _WIN32
    char resolved[512];
#endif

    if (face) {
#ifdef _WIN32
        if (font_lookup_path(face, resolved, sizeof resolved))
            sb_font = resolved;
        else
#endif
            sb_font = face;
    }
    if (!sb_font)
        sb_font = grid_font_path;

    if (!glyphs_open_statusbar(&app->statusbar_glyphs, app->renderer, sb_font,
                               app->statusbar.point_size, app->display_scale)) {
        /* A bad statusbar face must not kill the app: retry the grid font,
         * then give up quietly with an empty band. */
        if (sb_font != grid_font_path &&
            glyphs_open_statusbar(&app->statusbar_glyphs, app->renderer,
                                  grid_font_path, app->statusbar.point_size,
                                  app->display_scale)) {
        } else {
            fprintf(stderr, "statusbar font: %s\n", SDL_GetError());
        }
    }
}

/* Apply a validated file snapshot on the UI thread. Font resources are
 * prepared before replacing the old ones, so a failed load keeps the live
 * configuration and grid intact. */
static void reload_files(App *app, unsigned changes, const char *font_override,
                         bool size_override)
{
    char error[256] = "Configuration reload failed";
    bool reload_bar_font = false;
    bool refit = false;

    if (changes & CONFIG_WATCH_SETTINGS) {
        Settings next = app->settings;
        Settings old = app->settings;
        unsigned diff = 0;
        if (!settings_reload(&next, &diff, error, sizeof error)) {
            toast_show(TOAST_ERROR, error);
        } else if (diff) {
            char old_path[sizeof app->font_path];
            float next_size = size_override ? app->base_point_size : next.point_size;
            Glyphs next_glyphs;
            bool font_ok = true;

            SDL_strlcpy(old_path, app->font_path, sizeof old_path);
            app->settings = next;
            if (diff & SETTINGS_DIFF_FONT) {
                if (!font_override) {
#ifdef _WIN32
                    char resolved[512];
#endif
                    const char *path = pick_font(NULL, next.font);
#ifdef _WIN32
                    if (path && font_lookup_path(path, resolved, sizeof resolved))
                        path = resolved;
#endif
                    SDL_strlcpy(app->font_path, path ? path : "", sizeof app->font_path);
                }
                font_ok = open_grid_font(app, &next_glyphs, next_size,
                                         app->display_scale);
            }
            if (!font_ok) {
                app->settings = old;
                SDL_strlcpy(app->font_path, old_path, sizeof app->font_path);
                toast_show(TOAST_ERROR, "Configuration reload: unable to open font");
            } else {
                int i;
                bool warned = false;
                if (diff & SETTINGS_DIFF_FONT) {
                    glyphs_close(&app->glyphs);
                    app->glyphs = next_glyphs;
                    render_invalidate(app);
                    app->base_point_size = next_size;
                    app->current_point_size = next_size;
                    reload_bar_font = true;
                    refit = true;
                }
                if (diff & SETTINGS_DIFF_LIGATURES) {
                    /* Runs are built while rows are painted, so the next
                     * full repaint picks the new setting up. */
                    render_invalidate(app);
                    app->needs_redraw = true;
                }
                if (diff & SETTINGS_DIFF_COLORS) {
                    for (i = 0; i < app->layout.pane_count; i++) {
                        Pane *p = app->layout.panes[i];
                        if (p && p->session)
                            term_set_colors(&p->session->term, &next.colors);
                    }
                }
                if (diff & SETTINGS_DIFF_TERMINAL) {
                    for (i = 0; i < app->layout.pane_count; i++) {
                        Pane *p = app->layout.panes[i];
                        if (p && p->session)
                            term_set_scrollback_lines(&p->session->term,
                                                      (size_t)next.scrollback_lines);
                    }
                }
                if (diff & SETTINGS_DIFF_MULTIPLEXER)
                    refit = true;
                if (diff & SETTINGS_DIFF_WINDOW) {
                    WindowDecoration decoration = (WindowDecoration)next.decoration;
                    bool title_bar = next.title_bar && decoration != WINDOW_DECORATION_NATIVE;
                    if ((decoration != app->decoration || title_bar != app->title_bar) &&
                        !window_set_decoration(app->window, decoration, title_bar)) {
                        toast_show(TOAST_WARNING, "Configuration reload: unable to change window frame");
                        warned = true;
                    } else {
                        app->decoration = decoration;
                        app->title_bar = title_bar;
                    }
                    app->panel_opacity = next.panel_opacity;
                    app->backdrop = window_sync_chrome(app->window,
                        (WindowBackdrop)next.backdrop, app->decoration,
                        chrome_corner_radius(app));
                    if (window_backdrop_is_glass(app->backdrop))
                        glass_sync_window_rect(&app->glass, app->window);
                    refit = true;
                }
                if (!warned)
                    toast_show(TOAST_INFO, "Configuration reloaded");
                app->needs_redraw = true;
            }
        }
    }
    if (changes & CONFIG_WATCH_STATUSBAR) {
        bool changed = false;
        if (!statusbar_reload(&app->statusbar, &changed, error, sizeof error))
            toast_show(TOAST_ERROR, error);
        else if (changed) {
            app->busy_frame_count = statusbar_busy_frames(app->busy_frames,
                                                           STATUSBAR_MAX_FRAMES);
            chrome_statusbar_images_invalidate();
            reload_bar_font = true;
            refit = true;
            app->needs_redraw = true;
        }
    }
    if (reload_bar_font) {
        glyphs_close(&app->statusbar_glyphs);
        open_statusbar_font(app, app->font_path[0] ? app->font_path : NULL);
    }
    sync_cava(app);
    if (refit)
        fit_grid(app);
}

/* Minimum interval between presents, matching the current display's refresh
 * rate so transparent DirectComposition (FLIP_SEQUENTIAL) swapchains do not
 * queue intermediate micro-burst frames into DWM's FIFO. */
static uint64_t display_frame_interval_ms(SDL_Window *window)
{
    SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : 0;
    const SDL_DisplayMode *mode = display ? SDL_GetCurrentDisplayMode(display)
                                          : NULL;

    if (mode && mode->refresh_rate >= 30.0f && mode->refresh_rate <= 480.0f) {
        uint64_t ms = (uint64_t)(1000.0f / mode->refresh_rate);
        if (ms < 2)
            ms = 2;
        return ms;
    }
    return 8;
}

/* ------------------------------------------------------------------------- */
/* Event dispatch and per-tick state sync                                     */
/* ------------------------------------------------------------------------- */

static void dispatch_event(App *app, const SDL_Event *event)
{
    switch (event->type) {
    case SDL_EVENT_QUIT:
        app->running = false;
        break;
    case SDL_EVENT_USER:
        if (event->user.code == APP_EVENT_BLINK) {
            app->cursor_lit = !app->cursor_lit;
            if (app->cursor_blinks)
                app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_AUTOSCROLL) {
            input_autoscroll_tick(app);
        } else if (event->user.code == APP_EVENT_STATUSBAR) {
            chrome_statusbar_tick(app);
        } else if (event->user.code == APP_EVENT_SEARCH) {
            Session *s = app_active_session(app);
            if (s && search_pending(&s->search))
                app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_IMAGE) {
            app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_CAVA) {
            app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_MUX) {
            app->needs_redraw = true;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        input_handle_key_down(app, &event->key);
        break;
    case SDL_EVENT_TEXT_INPUT:
        input_handle_text_input(app, &event->text);
        break;
    case SDL_EVENT_TEXT_EDITING:
        input_handle_text_editing(app, &event->edit);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        input_handle_mouse_motion(app, &event->motion);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        input_handle_mouse_button(app, &event->button);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        input_handle_mouse_wheel(app, &event->wheel);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        input_reset_mouse_shape(app);
        app->title_hover = -1;
        app->tab_hover = -1;
        app->tab_new_hover = false;
        app->needs_redraw = true;
        input_autoscroll_start(app, 0);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        input_handle_focus(app, true);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        input_handle_focus(app, false);
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_SHOWN:
        app->needs_redraw = true;
        break;
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
        window_sync_chrome(app->window, app->backdrop, app->decoration,
                           chrome_corner_radius(app));
        if (window_backdrop_is_glass(app->backdrop))
            glass_sync_window_rect(&app->glass, app->window);
        app->needs_redraw = true;
        break;
    case SDL_EVENT_WINDOW_MOVED:
        if (window_backdrop_is_glass(app->backdrop) &&
            glass_sync_window_rect(&app->glass, app->window))
            app->needs_redraw = true;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        fit_grid(app);
        break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        handle_display_scale_changed(app);
        break;
    case SDL_EVENT_RENDER_TARGETS_RESET:
        chrome_statusbar_images_invalidate();
        render_invalidate(app);
        glass_invalidate(&app->glass);
        app->needs_redraw = true;
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
        render_free(app);
        glyphs_reset(&app->glyphs);
        glyphs_reset(&app->statusbar_glyphs);
        panel_free(&app->panel);
        glass_free(&app->glass);
        images_free(&app->images);
        if (!panel_init(&app->panel, app->renderer, app->display_scale))
            fprintf(stderr, "panel reset: %s\n", SDL_GetError());
        if (!glass_init(&app->glass, app->renderer, app->display_scale))
            fprintf(stderr, "glass reset: %s\n", SDL_GetError());
        else
            glass_sync_window_rect(&app->glass, app->window);
        app->needs_redraw = true;
        break;
    default:
        break;
    }
}

/* OSC notifications are untrusted requests from the shell. A policy prompt
 * runs only after the terminal's parser has returned to the main loop. */
static bool notification_allowed(App *app, const TermNotification *item)
{
    static const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT |
          SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Deny" },
        { 0, 0, "Allow" }
    };
    char detail[512];
    int pressed = 1;
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING, app->window, "Allow notification?", detail,
        SDL_arraysize(buttons), buttons, NULL
    };

    if (app->settings.notifications == SETTINGS_OSC52_DENY)
        return false;
    if (app->settings.notifications == SETTINGS_OSC52_ALLOW)
        return true;
    snprintf(detail, sizeof detail, "A program requests a notification:\n%.400s",
             item->title[0] ? item->title : item->body);
    return SDL_ShowMessageBox(&box, &pressed) && pressed == 0;
}

static void sync_mux_from_snapshot(App *app, const MuxStateSnapshot *snap)
{
    Session *surviving[LAYOUT_MAX_PANES] = {0};
    uint32_t surviving_ids[LAYOUT_MAX_PANES] = {0};
    int surviving_count = 0;
    Layout next;
    uint32_t wi, ti, pi;
    int i;

    for (i = 0; i < app->layout.pane_count; i++) {
        Pane *old_p = app->layout.panes[i];
        bool keep = false;
        if (!old_p || !old_p->session)
            continue;
        for (pi = 0; pi < snap->pane_count; pi++) {
            if (snap->panes[pi].id == old_p->id) {
                keep = true;
                break;
            }
        }
        if (keep && surviving_count < LAYOUT_MAX_PANES) {
            surviving_ids[surviving_count] = old_p->id;
            surviving[surviving_count] = old_p->session;
            surviving_count++;
            old_p->session = NULL;
        }
    }

    layout_free(&app->layout, free_app_pane, NULL);
    layout_init(&next);

    for (pi = 0; pi < snap->pane_count; pi++) {
        const MuxSnapshotPane *sp = &snap->panes[pi];
        Session *s = NULL;
        Pane *p;

        for (i = 0; i < surviving_count; i++) {
            if (surviving_ids[i] == sp->id) {
                s = surviving[i];
                surviving[i] = NULL;
                break;
            }
        }
        if (!s)
            s = create_app_session(app, sp->cols, sp->rows, sp->id);
        if (!s)
            continue;
        s->shell_exited = sp->exited;
        if (sp->cwd[0] && !term_pwd(&s->term))
            term_set_pwd(&s->term, sp->cwd);
        p = layout_create_pane(&next, sp->id, s);
        if (!p) {
            render_free_session(s);
            session_free(s);
            free(s);
            continue;
        }
        if (sp->title[0])
            SDL_strlcpy(p->title_override, sp->title, sizeof p->title_override);
    }

    for (wi = 0; wi < snap->workspace_count; wi++) {
        const MuxSnapshotWorkspace *sws = &snap->workspaces[wi];
        Workspace *ws = layout_add_workspace(&next, sws->name);
        if (!ws)
            break;
        for (ti = 0; ti < sws->tab_count; ti++) {
            const MuxSnapshotTab *stab = &sws->tabs[ti];
            SplitNode *tree = session_store_parse_tree(stab->tree);
            Tab *tab;
            if (!tree || ws->tab_count >= LAYOUT_MAX_TABS) {
                layout_free_tree(tree);
                continue;
            }
            tab = (Tab *)calloc(1, sizeof *tab);
            if (!tab) {
                layout_free_tree(tree);
                continue;
            }
            tab->id = next.next_id++;
            SDL_strlcpy(tab->title, stab->title, sizeof tab->title);
            tab->root = tree;
            tab->active_pane_id = stab->active_pane_id;
            tab->zoomed_pane_id = stab->zoomed_pane_id;
            ws->tabs[ws->tab_count++] = tab;
        }
        if (sws->active_tab < (uint32_t)ws->tab_count)
            ws->active_tab = (int)sws->active_tab;
    }
    if (snap->active_workspace < (uint32_t)next.workspace_count)
        next.active_workspace = (int)snap->active_workspace;

    app->layout = next;
    render_invalidate(app);
    app_fit_layout(app);
    refresh_git_for_active(app);
    app->needs_redraw = true;
}

static bool poll_mux_events(App *app)
{
    MuxEvent ev;
    bool got_state = false;

    if (!app->mux_client)
        return false;

    while (mux_client_poll(app->mux_client, &ev)) {
        switch (ev.type) {
        case MUX_MSG_STATE_SNAPSHOT: {
            MuxStateSnapshot *snap = (MuxStateSnapshot *)calloc(1, sizeof *snap);
            if (snap && mux_client_decode_state(ev.payload, ev.length, snap)) {
                sync_mux_from_snapshot(app, snap);
                got_state = true;
            }
            free(snap);
            break;
        }
        case MUX_MSG_PANE_SNAPSHOT: {
            MuxReader r = { (const uint8_t *)ev.payload, ev.length, 0 };
            uint32_t pane_id = 0;
            uint16_t cols = 0, rows = 0;
            uint8_t exited = 0;
            Pane *p;

            if (mux_read_u32(&r, &pane_id) && mux_read_u16(&r, &cols) &&
                mux_read_u16(&r, &rows) && mux_read_u8(&r, &exited)) {
                p = layout_find_pane(&app->layout, pane_id);
                if (p && p->session) {
                    if (cols > 0 && rows > 0 &&
                        ((uint16_t)p->session->term.columns != cols ||
                         (uint16_t)p->session->term.rows != rows)) {
                        term_resize(&p->session->term, cols, rows,
                                    (uint32_t)app->glyphs.cell_width,
                                    (uint32_t)app->glyphs.cell_height);
                    }
                    if (r.pos < r.len)
                        term_write(&p->session->term, r.data + r.pos, r.len - r.pos);
                    p->session->shell_exited = exited != 0;
                    if ((int)p->columns != (int)p->session->term.columns ||
                        (int)p->rows != (int)p->session->term.rows) {
                        session_resize(p->session, (uint16_t)p->columns,
                                       (uint16_t)p->rows,
                                       (uint32_t)app->glyphs.cell_width,
                                       (uint32_t)app->glyphs.cell_height);
                    }
                    render_invalidate(app);
                    app->needs_redraw = true;
                }
            }
            break;
        }
        case MUX_MSG_OUTPUT: {
            MuxReader r = { (const uint8_t *)ev.payload, ev.length, 0 };
            uint32_t pane_id = 0;
            Pane *p;
            if (mux_read_u32(&r, &pane_id) && r.pos < r.len) {
                p = layout_find_pane(&app->layout, pane_id);
                if (p && p->session) {
                    term_write(&p->session->term, r.data + r.pos, r.len - r.pos);
                    search_output_changed(&p->session->search, &p->session->term);
                    if (p == layout_active_pane(&app->layout))
                        app->needs_redraw = true;
                    else if (p->visible)
                        app->needs_redraw = true;
                }
            }
            break;
        }
        case MUX_MSG_PANE_EXITED: {
            MuxReader r = { (const uint8_t *)ev.payload, ev.length, 0 };
            uint32_t pane_id = 0;
            Pane *p;
            if (mux_read_u32(&r, &pane_id)) {
                p = layout_find_pane(&app->layout, pane_id);
                if (p && p->session)
                    p->session->shell_exited = true;
                app->needs_redraw = true;
            }
            break;
        }
        default:
            break;
        }
        free(ev.payload);
    }

    if (app->mux_client && !mux_client_connected(app->mux_client)) {
        toast_show(TOAST_WARNING, "Multiplexer daemon disconnected");
        mux_client_detach(app->mux_client);
        app->mux_client = NULL;
    }
    return got_state;
}

static bool sync_session_and_git(App *app)
{
    Session *active;
    Pane *active_pane;
    GitStatus result;
    bool more_output = false;
    uint32_t pane_ids[LAYOUT_MAX_PANES];
    int count;
    int i;

    if (app->mux_client)
        (void)poll_mux_events(app);

    /* Snapshot pane IDs first so closing an exited pane never skips siblings. */
    count = app->layout.pane_count;
    for (i = 0; i < count; i++)
        pane_ids[i] = app->layout.panes[i] ? app->layout.panes[i]->id : 0;

    active_pane = layout_active_pane(&app->layout);
    for (i = 0; i < count; i++) {
        Pane *p = layout_find_pane(&app->layout, pane_ids[i]);
        Session *s = p ? p->session : NULL;
        bool exited_now = false;
        bool more = false;

        if (!p || !s)
            continue;
        if (s->pty && session_pump(s, &exited_now, &more)) {
            if (p == active_pane || p->visible)
                app->needs_redraw = true;
        }
        more_output = more_output || more;
        {
            TermNotification notification;
            while (term_take_notification(&s->term, &notification)) {
                bool allowed = notification_allowed(app, &notification);
                if (allowed && !desktop_signal_notify(true, notification.title,
                        strlen(notification.title), notification.body,
                        strlen(notification.body)))
                    toast_show(TOAST_WARNING, "The desktop could not display the notification");
            }
        }

        if (s->term.title_changed) {
            s->term.title_changed = false;
            if (chrome_tab_strip_visible(app))
                app->needs_redraw = true;
            if (p == active_pane)
                SDL_SetWindowTitle(app->window, APP_TITLE);
        }

        if (exited_now) {
            app_close_pane(app, p->id);
            active_pane = layout_active_pane(&app->layout);
        }
    }

    if (more_output) {
        SDL_Event event;
        SDL_zero(event);
        event.type = SDL_EVENT_USER;
        event.user.code = APP_EVENT_PTY;
        SDL_PushEvent(&event);
    }

    active = app_active_session(app);
    if (!active)
        return more_output;
    if (active->term.progress_changed) {
        void *hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(app->window),
                                             SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
        desktop_signal_progress(hwnd, (int)active->term.progress.state,
                                (int)active->term.progress.progress);
        active->term.progress_changed = false;
    }

    /* Handle BEL (0x07) according to [terminal] bell. */
    if (active->term.bell_rang) {
        active->term.bell_rang = false;
        if (app->settings.bell == SETTINGS_BELL_VISUAL) {
            app->bell_flash_until_ms = SDL_GetTicks() + 120;
            app->needs_redraw = true;
        } else if (app->settings.bell == SETTINGS_BELL_TASKBAR &&
                   (SDL_GetWindowFlags(app->window) &
                    SDL_WINDOW_INPUT_FOCUS) == 0) {
            window_flash_taskbar(app->window);
        }
    }

    /* A fresh directory or a finished command both invalidate the git view,
     * so ask the worker again (throttled). */
    if (active->term.pwd_changed) {
        active->term.pwd_changed = false;
        app->git_have = false;
        if (chrome_tab_strip_visible(app))
            app->needs_redraw = true;
        if (SDL_GetTicks() - app->last_git_request_ms >= GIT_REFRESH_MS) {
            git_request(app->git, term_pwd(&active->term));
            app->last_git_request_ms = SDL_GetTicks();
        }
    }
    if (app->command_was_running && !active->term.command_running &&
        SDL_GetTicks() - app->last_git_request_ms >= GIT_REFRESH_MS) {
        git_request(app->git, term_pwd(&active->term));
        app->last_git_request_ms = SDL_GetTicks();
    }
    app->command_was_running = active->term.command_running;

    if (git_poll(app->git, &result)) {
        app->git_status = result;
        app->git_have = true;
        app->needs_redraw = true;
    }
    return more_output;
}

/* ------------------------------------------------------------------------- */
/* Entry point                                                                */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    App app;
#ifdef _WIN32
    char resolved_font[512];
#endif
    const char *font_path;
    const char *font_label;
    const char *requested_font = NULL;
    const char *mux_session_arg = "default";
    const char *store_session_arg = "default";
    bool mux_attach_req = false;
    bool no_restore_req = false;
    ConfigWatch *watch = NULL;
    bool size_override = false;
    float point_size = 0.0f;   /* 0 means "whatever the settings say" */
    int exit_code = 1;
    int index;
    int diagnostic_test;
    const char *diagnostics_option;

    if (argc > 1 && strcmp(argv[1], "--mux-server") == 0) {
        const char *sname = argc > 2 ? argv[2] : "default";
        return mux_server_run(sname, false);
    }

    /* The executable is a GUI one, so a console only exists when something
     * launched us from one. Claim it before anything is printed. */
    console_reclaim();
    diagnostic_test = diagnostics_test_dispatch(argc, argv);
    if (diagnostic_test >= 0)
        return diagnostic_test;
    if (argc > 1 && strcmp(argv[1], "--version") == 0) {
        printf("%s\n", diagnostics_version());
        return 0;
    }

    if (argc > 1 && strcmp(argv[1], "--selftest") == 0)
        return term_selftest() == 0 ? 0 : 1;

    if (argc > 1 && strcmp(argv[1], "ls") == 0)
        return mux_cli_list();
    if (argc > 1 && strcmp(argv[1], "attach") == 0) {
        mux_attach_req = true;
        if (argc > 2)
            mux_session_arg = argv[2];
    } else if (argc > 1 && strcmp(argv[1], "mux") == 0) {
        const char *sub = argc > 2 ? argv[2] : "ls";
        const char *sname = argc > 3 ? argv[3] : "default";
        if (strcmp(sub, "start") == 0)
            return mux_cli_start(sname);
        if (strcmp(sub, "ls") == 0 || strcmp(sub, "list") == 0)
            return mux_cli_list();
        if (strcmp(sub, "kill") == 0)
            return mux_cli_kill(sname);
        if (strcmp(sub, "attach") == 0) {
            mux_attach_req = true;
            mux_session_arg = sname;
        } else {
            fprintf(stderr, "usage: %s mux <start|attach|ls|kill> [name]\n",
                    argv[0]);
            return 1;
        }
    }

    diagnostics_option = getenv("TERMICA_DIAGNOSTICS");
    if (!diagnostics_init(!diagnostics_option || strcmp(diagnostics_option, "0") != 0))
        fprintf(stderr, "Could not initialize crash diagnostics\n");

    memset(&app, 0, sizeof app);
    layout_init(&app.layout);
    app.running = true;
    app.cursor_lit = true;
    app.last_time_second = -1;
    settings_load(&app.settings);
    statusbar_load(&app.statusbar);

    /* Command-line arguments win over the file: the file is what the app
     * remembers, the arguments are what the user asked for this once. */
    if (!mux_attach_req) {
        for (index = 1; index < argc; index++) {
            float size;

            if (strcmp(argv[index], "--no-restore") == 0) {
                no_restore_req = true;
            } else if (strcmp(argv[index], "--session") == 0 && index + 1 < argc) {
                store_session_arg = argv[++index];
            } else if (is_point_size(argv[index], &size)) {
                point_size = size;
                size_override = true;
            } else if (!requested_font) {
                requested_font = argv[index];
            }
        }
    }
    app.no_restore = no_restore_req;
    SDL_strlcpy(app.mux_session_name, mux_session_arg,
                sizeof app.mux_session_name);
    SDL_strlcpy(app.session_store_name, store_session_arg,
                sizeof app.session_store_name);
    if (point_size <= 0.0f)
        point_size = app.settings.point_size;
    app.panel_opacity = app.settings.panel_opacity;
    app.backdrop = (WindowBackdrop)app.settings.backdrop;
    app.decoration = (WindowDecoration)app.settings.decoration;
    if (app.decoration >= WINDOW_DECORATION_COUNT)
        app.decoration = WINDOW_DECORATION_ROUNDED;
    app.title_bar = app.settings.title_bar &&
                    app.decoration != WINDOW_DECORATION_NATIVE;
    app.title_hover = -1;
    app.tab_hover = -1;

    font_path = pick_font(requested_font, app.settings.font);
    /* A settings file may name the installed family instead of a file. */
#ifdef _WIN32
    if (font_path &&
        font_lookup_path(font_path, resolved_font, sizeof resolved_font))
        font_path = resolved_font;
#endif
    if (!font_path && !embedded_font_available()) {
        fprintf(stderr, "usage: %s [--selftest] "
                "[font-face-or-path] [point-size]\n", argv[0]);
        diagnostics_log("startup.font_missing", 0);
        goto cleanup;
    }
    font_label = font_path ? font_path : BUILT_IN_FONT;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        diagnostics_log("startup.sdl_failed", 0);
        goto cleanup;
    }
    if (!TTF_Init()) {
        fprintf(stderr, "TTF_Init: %s\n", SDL_GetError());
        diagnostics_log("startup.ttf_failed", 0);
        goto cleanup;
    }
    desktop_signal_init();

    app.window = window_create(APP_TITLE, 900, 480, app.decoration,
                               app.title_bar);
    if (!app.window) {
        fprintf(stderr, "window_create: %s\n", SDL_GetError());
        diagnostics_log("startup.window_failed", 0);
        goto cleanup;
    }
    SDL_StartTextInput(app.window);  /* deliver SDL_EVENT_TEXT_INPUT */

    app.renderer = SDL_CreateRenderer(app.window, NULL);
    if (!app.renderer) {
        fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        diagnostics_log("startup.renderer_failed", 0);
        goto cleanup;
    }
    printf("renderer: %s\n", SDL_GetRendererName(app.renderer));

    app.display_scale = SDL_GetWindowDisplayScale(app.window);
    if (app.display_scale <= 0.0f)
        app.display_scale = 1.0f;

    app.base_point_size = point_size;
    app.current_point_size = point_size;
    if (font_path)
        snprintf(app.font_path, sizeof app.font_path, "%s", font_path);

    if (!open_grid_font(&app, &app.glyphs, point_size, app.display_scale)) {
        fprintf(stderr, "font: %s: %s\n", font_label, SDL_GetError());
        diagnostics_log("startup.font_failed", 0);
        goto cleanup;
    }
    if (app.glyphs.built_in)
        font_label = BUILT_IN_FONT;
    printf("font: %s  cell: %dx%d px  scale: %.2f  bold: %s  italic: %s\n",
           font_label, app.glyphs.cell_width, app.glyphs.cell_height,
           (double)app.display_scale, app.glyphs.bold ? "yes" : "no",
           app.glyphs.italic ? "yes" : "no");
    fflush(stdout);

    if (!panel_init(&app.panel, app.renderer, app.display_scale)) {
        fprintf(stderr, "panel_init: %s\n", SDL_GetError());
        diagnostics_log("startup.panel_failed", 0);
        goto cleanup;
    }
    if (!glass_init(&app.glass, app.renderer, app.display_scale)) {
        fprintf(stderr, "glass_init: %s\n", SDL_GetError());
        diagnostics_log("startup.glass_failed", 0);
        goto cleanup;
    }
    glass_sync_window_rect(&app.glass, app.window);

    open_statusbar_font(&app, font_path);

    /* Keep the material that is really in effect: Mica may be unavailable
     * on an older Windows, and the window falls back to the panel. */
    app.backdrop = window_sync_chrome(app.window, app.backdrop,
                                      app.decoration,
                                      chrome_corner_radius(&app));

    /* The status bar's git status comes from a background worker. */
    git_init(&app.git);
    app.busy_frame_count =
        statusbar_busy_frames(app.busy_frames, STATUSBAR_MAX_FRAMES);
    sync_cava(&app);

    /* Start initial sessions: mux daemon attach, saved session restore, or
     * a single fresh tab. */
    {
        bool want_mux = mux_attach_req ||
                        app.settings.mux_mode == SETTINGS_MUX_DAEMON ||
                        (app.settings.mux_mode == SETTINGS_MUX_AUTO &&
                         mux_ipc_is_listening(app.mux_session_name));
        bool initialized = false;

        if (want_mux) {
            char err[256] = "";
            app_fit_layout(&app);
            app.mux_client = mux_client_connect(
                app.mux_session_name,
                mux_attach_req || app.settings.mux_mode == SETTINGS_MUX_DAEMON,
                (uint16_t)app.columns, (uint16_t)app.rows,
                on_mux_client_event, &app, err, sizeof err);
            if (app.mux_client) {
                uint64_t wait_end = SDL_GetTicks() + 1500;
                while (SDL_GetTicks() < wait_end &&
                       app.layout.pane_count == 0) {
                    if (poll_mux_events(&app))
                        break;
                    SDL_Delay(5);
                }
                if (app.layout.pane_count > 0) {
                    char msg[96];
                    snprintf(msg, sizeof msg, "Attached to mux: %s",
                             app.mux_session_name);
                    toast_show(TOAST_INFO, msg);
                    initialized = true;
                } else {
                    mux_client_detach(app.mux_client);
                    app.mux_client = NULL;
                }
            } else if (err[0]) {
                toast_show(TOAST_WARNING, err);
            }
        }

        if (!initialized && app.settings.restore_session && !app.no_restore)
            initialized = app_restore_session(&app, false);

        if (!initialized && !app_new_tab(&app)) {
            fprintf(stderr, "libghostty-vt setup failed\n");
            goto cleanup;
        }
    }
    app.last_autosave_ms = SDL_GetTicks();
    watch = config_watch_start();
    if (!watch)
        toast_show(TOAST_WARNING, "Configuration watcher could not start");

    app.blink_timer = SDL_AddTimer(500, on_blink_timer, &app);
    app.statusbar_timer = SDL_AddTimer(STATUSBAR_TIMER_MS, on_statusbar_timer,
                                       &app);

    uint64_t redraw_since_ms = 0;
    int wait_ms = -1;

    while (app.running) {
        SDL_Event event;

        if (wait_ms >= 0) {
            if (SDL_WaitEventTimeout(&event, wait_ms)) {
                do {
                    dispatch_event(&app, &event);
                } while (app.running && SDL_PollEvent(&event));
            }
        } else {
            if (!SDL_WaitEvent(&event))
                break;
            do {
                dispatch_event(&app, &event);
            } while (app.running && SDL_PollEvent(&event));
        }

        (void)sync_session_and_git(&app);
        {
            unsigned changes = config_watch_take(watch);
            if (changes)
                reload_files(&app, changes, requested_font, size_override);
        }
        if (toast_tick())
            app.needs_redraw = true;

        if (!app.mux_client && app.settings.restore_session && !app.no_restore &&
            app.session_dirty && SDL_GetTicks() - app.last_autosave_ms >= 30000) {
            app_save_session(&app, false);
        }

        /* Coalesce micro-bursts (e.g. ConPTY passthrough splitting a single
         * keystroke into DECTCEM hide -> move -> text -> DECTCEM show) and
         * pace presents to the display refresh cadence so DWM's sequential
         * swapchain does not build up a multi-frame backlog. */
        wait_ms = -1;
        if (app.running && app.needs_redraw) {
            uint64_t now = SDL_GetTicks();
            Session *active = app_active_session(&app);
            uint64_t min_frame_ms = display_frame_interval_ms(app.window);
            uint64_t defer_ms = 0;

            if (redraw_since_ms == 0)
                redraw_since_ms = now;

            if (active && term_synchronized_output(&active->term) &&
                now - redraw_since_ms < 16) {
                defer_ms = 16 - (now - redraw_since_ms);
            } else if (active && !term_cursor_visible(&active->term) &&
                       now - redraw_since_ms < 4) {
                defer_ms = 4 - (now - redraw_since_ms);
            }

            if (app.last_render_ms > 0 &&
                now - app.last_render_ms < min_frame_ms) {
                uint64_t pace_ms = min_frame_ms - (now - app.last_render_ms);
                if (pace_ms > defer_ms)
                    defer_ms = pace_ms;
            }

            if (defer_ms > 0) {
                wait_ms = (int)defer_ms;
                if (wait_ms < 1)
                    wait_ms = 1;
            } else {
                render_frame(&app);
                app.last_render_ms = SDL_GetTicks();
                app.needs_redraw = false;
                redraw_since_ms = 0;

                /* Arm one redraw for the next animation frame, if any. */
                if (app.image_timer) {
                    SDL_RemoveTimer(app.image_timer);
                    app.image_timer = 0;
                }
                if (app.image_next_ms) {
                    uint64_t next_now = SDL_GetTicks();
                    Uint32 delay = app.image_next_ms > next_now
                        ? (Uint32)(app.image_next_ms - next_now) : 1;

                    if (delay < IMAGE_MIN_FRAME_MS)
                        delay = IMAGE_MIN_FRAME_MS;
                    app.image_timer = SDL_AddTimer(delay, on_image_timer, &app);
                }
            }
        } else {
            redraw_since_ms = 0;
        }
    }
    exit_code = 0;

cleanup:
    /* UI edits are saved when made; closing never rewrites configuration. */
    config_watch_stop(watch);
    if (app.statusbar_timer)
        SDL_RemoveTimer(app.statusbar_timer);
    if (app.blink_timer)
        SDL_RemoveTimer(app.blink_timer);
    if (app.autoscroll_timer)
        SDL_RemoveTimer(app.autoscroll_timer);
    if (app.image_timer)
        SDL_RemoveTimer(app.image_timer);
    if (app.cursor)
        SDL_DestroyCursor(app.cursor);
    git_close(app.git);
    cava_close(app.cava);
    if (app.mux_client) {
        mux_client_detach(app.mux_client);
        app.mux_client = NULL;
    } else if (exit_code == 0 && app.settings.restore_session &&
               !app.no_restore && !app.restarting &&
               app.layout.pane_count > 0) {
        app_save_session(&app, false);
    }
    chrome_statusbar_images_invalidate();
    layout_free(&app.layout, free_app_pane, NULL);
    render_free(&app);
    images_free(&app.images);
    glass_free(&app.glass);
    panel_free(&app.panel);
    glyphs_close(&app.glyphs);
    glyphs_close(&app.statusbar_glyphs);
    if (app.renderer)
        SDL_DestroyRenderer(app.renderer);
    if (app.window)
        SDL_DestroyWindow(app.window);
    TTF_Quit();
    SDL_Quit();
    diagnostics_log("exit", (unsigned long)exit_code);
    diagnostics_shutdown();
    return exit_code;
}
