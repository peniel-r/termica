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
#ifdef _WIN32
#include <windows.h>
#endif

#include "app.h"
#include "appearance.h"
#include "chrome.h"
#include "clipboard.h"
#include "close_guard.h"
#include "doctor.h"
#include "desktop_signal.h"
#include "diagnostics.h"
#include "config_watch.h"
#include "fs_worker.h"
#include "ipc.h"
#include "copilot_poll.h"
#include "lua_engine.h"
#include "lua_ui.h"
#include "toast.h"
#include "i18n.h"
#include "update.h"
#include "plugin_cli.h"
#include "ssh_mux.h"
#include "ui_internal.h"
#include "console.h"
#include "embed.h"
#include "geometry.h"
#include "font_lookup.h"
#include "input.h"
#include "palette_ui.h"
#include "approvals_ui.h"
#include "pathlink_open.h"
#include "image.h"
#include "lua_engine.h"
#include "theme.h"
#include "theme_gogh.h"
#include "lua_render.h"
#include "render.h"
#include "ui_settings.h"
#include "session_store.h"
#include "mux_client.h"
#include "mux_ipc.h"
#include "mux_server.h"
#include "mux_view.h"
#include "dialogs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Grid layout and pty/timer wake callbacks                                   */
/* ------------------------------------------------------------------------- */

/* Solve panel layout before rendering. A dock change or explicit refit also
 * updates the pane grids and PTYs, using the viewport from the same solve. */
static void prepare_grid(App *app, bool force_refit)
{
    if (!force_refit && !ui_layout_needs_frame(app->ui_layout))
        return;
    if (ui_layout_is_solving(app->ui_layout)) {
        ui_layout_request_pty_refit(app->ui_layout);
        return;
    }
    bool dock_refit = ui_layout_consume_pending_pty_refit(app->ui_layout);
    int pixel_width, pixel_height;

    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    int pad_left = chrome_padding_left(app);
    int pad_right = chrome_padding_right(app);
    int top = chrome_top(app);
    int bottom_h = chrome_statusbar_bottom_height(app);
    int bottom_pad = app->settings.padding_bottom >= 0
        ? chrome_padding_bottom(app)
        : (bottom_h > 0 ? 0 : chrome_padding(app));
    int bottom_reserve = bottom_h + bottom_pad;
    int cw = app->glyphs.cell_width, ch = app->glyphs.cell_height;
    UiViewport vp = ui_layout_solve_insets(app, app->ui_layout, pixel_width, pixel_height,
                                           pad_left, pad_right, top, bottom_reserve, cw, ch,
                                           app->display_scale,
                                           (float)app->statusbar_glyphs.cell_width,
                                           (float)app->statusbar_glyphs.cell_height);
    if (!force_refit && (!dock_refit || ui_layout_has_pending_pty_refit(app->ui_layout)))
        return;
    if (dock_refit)
        render_invalidate(app);
    int vp_x = vp.valid ? vp.x : pad_left;
    int vp_y = vp.valid ? vp.y : top;
    int width = vp.valid ? vp.width : SDL_max(1, pixel_width - pad_left - pad_right);
    int height = vp.valid ? vp.height
                          : SDL_max(1, pixel_height - top - bottom_reserve);
    float scale = app->display_scale > 0.0f ? app->display_scale : 1.0f;
    LayoutPaneStyle pane_style = {0};
    const LayoutPaneStyle *pane_style_ptr = NULL;
    if (app->settings.pane_cards) {
        pane_style.cards = true;
        pane_style.gutter_px = (int)((float)app->settings.pane_gap * scale + 0.5f);
        pane_style.padding_px = (int)((float)app->settings.pane_padding * scale + 0.5f);
        pane_style.corner_radius = (int)((float)app->settings.pane_radius * scale + 0.5f);
        /* Keep the terminal content inside the rounded corner arcs. */
        if (pane_style.padding_px <= 0)
            pane_style.corner_radius = 0;
        else if (pane_style.corner_radius > pane_style.padding_px * 2)
            pane_style.corner_radius = pane_style.padding_px * 2;
        pane_style_ptr = &pane_style;
    }
    for (int w = 0; w < app->layout.workspace_count; w++) {
        Workspace *ws = app->layout.workspaces[w];
        for (int t = 0; t < ws->tab_count; t++)
            layout_compute_ex(&app->layout, ws->tabs[t], vp_x, vp_y, width, height,
                              SDL_max(1, (int)(2 * scale)), cw, ch,
                              pane_style_ptr);
    }
    Pane *active = layout_active_pane(&app->layout);
    app->grid_left = active && active->visible ? active->grid_left : vp_x;
    app->grid_top = active && active->visible ? active->grid_top : vp_y;
    app->columns = active && active->visible ? active->columns : SDL_max(1, width / cw);
    app->rows = active && active->visible ? active->rows : SDL_max(1, height / ch);
    /* The window region, Liquid Glass screen coordinates and clickable tab
     * region follow the window size. */
    window_sync_chrome(app->window, app->backdrop, app->decoration,
                       chrome_corner_radius(app));
    if (app->backdrop != WINDOW_BACKDROP_PANEL)
        glass_sync_window_rect(&app->glass, app->window);
    chrome_sync_tab_hit_region(app);

    for (int i = 0; i < app->layout.pane_count; i++) {
        Pane *p = app->layout.panes[i];
        Session *s = p->session;
        if (!p->visible)
            continue;
        if (app->mux) {
            uint16_t cols = (uint16_t)SDL_min(512, p->columns);
            uint16_t rows = (uint16_t)SDL_min(512, p->rows);
            if (app->mux_controller && s->remote_synced &&
                (s->term.columns != cols || s->term.rows != rows))
                mux_client_send_resize(app->mux, p->id, cols, rows);
            s->term.cell_width = (uint32_t)cw;
            s->term.cell_height = (uint32_t)ch;
        } else if (s->term.columns != p->columns || s->term.rows != p->rows ||
                   s->term.cell_width != (uint32_t)cw || s->term.cell_height != (uint32_t)ch) {
            session_resize(s, (uint16_t)p->columns, (uint16_t)p->rows, (uint32_t)cw, (uint32_t)ch);
        }
        session_update_geometry(s, (uint32_t)pixel_width, (uint32_t)pixel_height,
                                (uint32_t)p->grid_left, (uint32_t)p->grid_top,
                                (uint32_t)(p->grid_left + p->columns * cw),
                                (uint32_t)(p->grid_top + p->rows * ch));
    }
}

static void fit_grid(App *app)
{
    prepare_grid(app, true);
    app->needs_redraw = true;
}

void app_refit_layout(App *app)
{
    render_invalidate(app);
    fit_grid(app);
}

static void open_statusbar_font(App *app, const char *grid_font_path);

static GlyphRenderMode glyph_render_mode_for(SettingsFontRendering rendering)
{
    switch (rendering) {
    case SETTINGS_FONT_RENDERING_STANDARD: return GLYPH_RENDER_STANDARD;
    case SETTINGS_FONT_RENDERING_HIDPI:    return GLYPH_RENDER_HIDPI;
    case SETTINGS_FONT_RENDERING_GAMMA:
    default:                               return GLYPH_RENDER_GAMMA;
    }
}

static bool colors_bg_is_dark(ColorRgb bg)
{
    return (299 * (int)bg.r + 587 * (int)bg.g + 114 * (int)bg.b) < 128000;
}

static bool open_grid_font(App *app, const Settings *settings, Glyphs *out,
                           float point_size, float scale)
{
    const char *path = app->font_path[0] ? app->font_path : NULL;
    const char *fallbacks[SETTINGS_MAX_FALLBACKS];
    int i;

    for (i = 0; i < settings->font_fallback_count; i++)
        fallbacks[i] = settings->font_fallback[i];
    if (!glyphs_open_ex(out, app->renderer, path,
                        settings->font_fallback_count > 0 ? fallbacks : NULL,
                        settings->font_fallback_count, point_size, scale))
        return false;
    glyphs_set_cell_scale(out, settings->cell_width, settings->cell_height);
    glyphs_set_rendering(out, glyph_render_mode_for(settings->font_rendering),
                         colors_bg_is_dark(settings->colors.background));
    return true;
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

    if (!open_grid_font(app, &app->settings, &next, point_size,
                        app->display_scale)) {
        toast_show(TOAST_ERROR, TR("Could not load font at requested size"));
        return;
    }
    glyphs_close(&app->glyphs);
    app->glyphs = next;
    render_invalidate(app);
    app->current_point_size = point_size;
    {
        char msg[48];
        snprintf(msg, sizeof msg, TR("Font size: %.0f pt"), (double)point_size);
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
    if (open_grid_font(app, &app->settings, &next_glyphs,
                       app->current_point_size, new_scale)) {
        glyphs_close(&app->glyphs);
        app->glyphs = next_glyphs;
        render_invalidate(app);
    }
    {
        int corner_px = geometry_corner_radius_pt(app->settings.corner_radius,
                                                  new_scale);
        if (panel_init_radius(&next_panel, app->renderer, new_scale, corner_px)) {
            panel_free(&app->panel);
            app->panel = next_panel;
        }
        Glass next_glass;
        if (glass_init_radius(&next_glass, app->renderer, new_scale, corner_px)) {
            glass_free(&app->glass);
            app->glass = next_glass;
            glass_sync_window_rect(&app->glass, app->window);
        }
    }
    open_statusbar_font(app, path);
    chrome_statusbar_images_invalidate(app);
    fit_grid(app);
}

static void on_pty_output(void *userdata);

static void invalidate_lua_tab_titles(App *app)
{
    if (!app)
        return;
    for (int i = 0; i < app->layout.pane_count; i++)
        app->layout.panes[i]->session->lua_tab_title_valid = false;
}

static void refresh_git_for_active(App *app)
{
    const Session *s = app_active_session_const(app);

    app->git_have = false;
    app->git_refresh_pending = false;
    if (app->git && s) {
        git_request(app->git, term_pwd(&s->term));
        app->last_git_request_ms = SDL_GetTicks();
    }
    lua_engine_mark_statusbar_dirty(app->lua);
}

static int locate_tab(const App *app, uint64_t id, int *workspace)
{
    for (int w = 0; app && id && w < app->layout.workspace_count; w++) {
        const Workspace *ws = app->layout.workspaces[w];
        for (int t = 0; t < ws->tab_count; t++) {
            if (ws->tabs[t]->id == id) {
                *workspace = w;
                return t;
            }
        }
    }
    return -1;
}

Session *app_session_by_tab_id(const App *app, uint64_t id, int *index)
{
    int w;
    int t = locate_tab(app, id, &w);
    if (t < 0)
        return NULL;
    const Tab *tab = app->layout.workspaces[w]->tabs[t];
    Pane *pane = layout_find_pane(&app->layout, tab->active_pane_id);
    if (index)
        *index = t;
    return pane ? pane->session : NULL;
}

bool app_set_session_user_var(App *app, Session *s, const char *key, const char *value)
{
    if (!app->mux)
        return term_set_user_var(&s->term, key, value);
    if (!app->mux_controller || !s->remote_synced)
        return false;
    MuxBuf b = {0};
    mux_buf_u32(&b, s->remote_id);
    mux_buf_str(&b, key);
    mux_buf_str(&b, value);
    bool sent = !b.oom && mux_client_send(app->mux, MUX_MSG_USER_VAR, b.data, b.len);
    mux_buf_free(&b);
    return sent;
}

static void release_pane(Pane *pane, void *ctx)
{
    (void)ctx;
    /* IP-306: whatever closed it, its pending requests are cancelled. */
    approvals_ui_pane_released(pane->id);
    if (!pane->session)
        return;
    session_free(pane->session);
    free(pane->session);
}

static Session *create_session(App *app, uint16_t cols, uint16_t rows)
{
    Session *s;
    s = (Session *)calloc(1, sizeof *s);
    if (!s)
        return NULL;
    if (!session_init(s, cols, rows, input_handle_clipboard_write, app)) {
        free(s);
        return NULL;
    }
    term_set_clipboard_read(&s->term, clipboard_handle_read, app);
    term_set_scrollback_lines(&s->term, (size_t)app->settings.scrollback_lines);
    s->term.progress_changed = true;
    term_set_colors(&s->term, &app->settings.colors);
    if (app->glyphs.cell_width > 0 && app->glyphs.cell_height > 0) {
        term_resize(&s->term, cols, rows, (uint32_t)app->glyphs.cell_width,
                    (uint32_t)app->glyphs.cell_height);
    }

    return s;
}

static void spawn_session(App *app, Pane *pane, const SessionSpawnOptions *opts)
{
    SessionSpawnOptions effective = {0};
    SettingsEnv merged[SETTINGS_MAX_ENV];
    if (opts)
        effective = *opts;
    if (!effective.ipc_path && app->ipc)
        effective.ipc_path = ipc_path(app->ipc);
    /* IP-201: a pane in a project's workspace gets the project's env, under
     * any env of its own (a duplicated tab's profile). */
    {
        uint32_t ws_id = 0;
        for (int w = 0; w < app->layout.workspace_count && !ws_id; w++) {
            Workspace *ws = app->layout.workspaces[w];
            for (int t = 0; t < ws->tab_count && !ws_id; t++) {
                Pane *members[LAYOUT_MAX_PANES];
                int n = layout_collect_tab_panes(&app->layout, ws->tabs[t], members,
                                                 LAYOUT_MAX_PANES);
                for (int i = 0; i < n; i++)
                    if (members[i] == pane)
                        ws_id = ws->id;
            }
        }
        int count = ws_id ? project_ui_env(app, ws_id, merged, SETTINGS_MAX_ENV) : 0;
        if (count > 0) {
            for (int i = 0; i < effective.env_count; i++) {
                int j = 0;
                while (j < count && strcmp(merged[j].key, effective.env[i].key) != 0)
                    j++;
                if (j == count && count == SETTINGS_MAX_ENV)
                    continue;
                merged[j] = effective.env[i];
                if (j == count)
                    count++;
            }
            effective.env = merged;
            effective.env_count = count;
        }
    }
    session_spawn_shell_ex(pane->session, &app->settings, &effective,
                           pane->session->term.columns, pane->session->term.rows,
                           on_pty_output, app);
}

static void focus_changed(App *app)
{
    Session *s = app_active_session(app);
    if (s) {
        s->term.progress_changed = true;
        app->command_was_running = s->term.command_running;
    }
    invalidate_lua_tab_titles(app);
    /* Panels may describe the active pane. */
    ui_layout_mark_dirty(app->ui_layout, NULL);
    app_refit_layout(app);
    refresh_git_for_active(app);
    project_ui_workspace_changed(app);
    lua_engine_emit_pane_focus_changed(app->lua, app, s);
    approvals_ui_focus_changed(app);
}

static void send_mux_layout(App *app);

void app_refresh_focus(App *app)
{
    app->drag_divider = NULL;
    app->tab_hover = -1;
    input_autoscroll_start(app, 0);
    focus_changed(app);
    send_mux_layout(app);
}

static void poll_mux(App *app);

static void send_mux_layout(App *app)
{
    if (app->mux && app->mux_controller)
        mux_client_send_layout_sync(app->mux, &app->layout);
}

void app_finish_divider_drag(App *app)
{
    app->drag_divider = NULL;
    send_mux_layout(app);
}

bool app_new_tab_ex(App *app, const SessionSpawnOptions *opts, bool activate,
                    uint64_t *out_tab_id)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    if (out_tab_id)
        *out_tab_id = 0;
    if (app->mux && opts && opts->serial) {
        toast_show(TOAST_WARNING, TR("Serial consoles are not available in a multiplexer session"));
        return false;
    }
    if (app->mux) {
        if (!app->mux_controller || !ws)
            return false;
        PtyEnvEntry env[SETTINGS_MAX_ENV];
        MuxSpawn spawn = { .background = !activate };
        if (opts) {
            if (opts->env_count < 0 || opts->env_count > (int)SDL_arraysize(env))
                return false;
            for (int i = 0; i < opts->env_count; ++i)
                env[i] = (PtyEnvEntry){opts->env[i].key, opts->env[i].value};
            spawn.argv = opts->command;
            spawn.argc = opts->command_argc;
            spawn.env = env;
            spawn.env_count = opts->env_count;
        }
        if (out_tab_id) {
            if (++app->mux_request == 0)
                ++app->mux_request;
            spawn.request_id = app->mux_request;
        }
        if (!mux_client_send_new_tab_with(app->mux, ws->id, (uint16_t)SDL_min(512, app->columns),
                           (uint16_t)SDL_min(512, app->rows), opts ? opts->cwd : NULL, &spawn))
            return false;
        if (!out_tab_id)
            return true;
        uint64_t deadline = SDL_GetTicks() + 2000;
        while (app->running && app->mux_acked_request != spawn.request_id && SDL_GetTicks() < deadline) {
            poll_mux(app);
            if (app->mux_acked_request != spawn.request_id)
                SDL_Delay(1);
        }
        if (app->mux_acked_request == spawn.request_id)
            *out_tab_id = app->mux_created_tab;
        return *out_tab_id != 0;
    }
    if (!ws || ws->tab_count >= LAYOUT_MAX_TABS ||
        app->layout.pane_count >= LAYOUT_MAX_PANES) {
        toast_show(TOAST_WARNING, TR("Maximum number of panes or tabs reached"));
        return false;
    }
    Session *s = create_session(app, 80, 24);
    if (!s)
        return false;
    Pane *pane = layout_create_pane(&app->layout, 0, s);
    if (!pane) {
        session_free(s);
        free(s);
        return false;
    }
    int previous = ws->active_tab;
    Tab *tab = layout_add_tab(&app->layout, ws, pane);
    if (!tab) {
        layout_discard_unattached_pane(&app->layout, pane->id, release_pane, NULL);
        return false;
    }
    if (!activate && ws->tab_count > 1)
        ws->active_tab = previous;
    app->drag_divider = NULL;
    s->tab_id = tab->id;
    focus_changed(app);
    spawn_session(app, pane, opts);
    if (out_tab_id)
        *out_tab_id = tab->id;
    return true;
}

bool app_new_tab(App *app)
{
    return app_new_tab_ex(app, NULL, true, NULL);
}

/* Spawn options that start the program a pane was started with (IP-005). */
static void profile_options(const SpawnProfile *profile, SessionSpawnOptions *opts)
{
    if (!profile)
        return;
    opts->command = (const char *const *)profile->argv;
    opts->command_argc = profile->argc;
    opts->env = profile->env;
    opts->env_count = profile->env_count;
    opts->serial = profile->is_serial ? &profile->serial : NULL;
}

bool app_duplicate_tab(App *app)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    Session *current = app_active_session(app);
    int index = ws ? ws->active_tab : -1;
    SessionSpawnOptions opts = {0};

    if (current) {
        opts.cwd = term_pwd(&current->term);
        profile_options(&current->profile, &opts);
    }
    if (!app_new_tab_ex(app, &opts, true, NULL))
        return false;
    /* Next to the original. The mux daemon owns tab order. */
    if (!app->mux && ws && index >= 0 && index + 1 < ws->tab_count - 1) {
        layout_move_tab(ws, ws->tab_count - 1, index + 1);
        invalidate_lua_tab_titles(app);
        app->needs_redraw = true;
    }
    return true;
}

bool app_new_tab_here(App *app)
{
    Session *current = app_active_session(app);
    SessionSpawnOptions opts = { .cwd = current ? term_pwd(&current->term) : NULL };

    return app_new_tab_ex(app, &opts, true, NULL);
}
static void sync_ipc(App *app)
{
    if (!app->settings.ipc) {
        if (app->ipc) {
            ipc_stop(app->ipc);
            app->ipc = NULL;
        }
        return;
    }
    if (app->ipc) {
        const char *desired = app->settings.ipc_path;
        if (!desired[0] || strcmp(ipc_path(app->ipc), desired) == 0)
            return;
        ipc_stop(app->ipc);
        app->ipc = NULL;
    }
    char err[128] = "";
    app->ipc = ipc_start(app->settings.ipc_path[0] ? app->settings.ipc_path : NULL,
                         err, sizeof err);
    if (!app->ipc)
        toast_show(TOAST_WARNING, err[0] ? err : TR("Could not start local IPC server"));
}

static int SDLCALL stop_zen_poller(void *poll)
{
    copilot_poll_stop(poll);
    return 0;
}

static void sync_copilot_poll(App *app)
{
    const char *host = app->settings.copilot_host;
    int interval = app->settings.copilot_poll_seconds;

    if (app->zen_mode) {
        if (app->copilot_poll) {
            SDL_Thread *worker = SDL_CreateThread(stop_zen_poller, "stop Copilot", app->copilot_poll);
            if (worker)
                SDL_DetachThread(worker);
            else
                copilot_poll_stop(app->copilot_poll);
            app->copilot_poll = NULL;
        }
        return;
    }
    if (!host[0]) {
        if (app->copilot_poll) {
            copilot_poll_stop(app->copilot_poll);
            app->copilot_poll = NULL;
        }
        return;
    }
    if (app->copilot_poll &&
        strcmp(copilot_poll_host(app->copilot_poll), host) == 0 &&
        copilot_poll_interval(app->copilot_poll) == interval)
        return;
    copilot_poll_stop(app->copilot_poll);
    app->copilot_poll = copilot_poll_start(host, interval);
    if (!app->copilot_poll)
        toast_show(TOAST_WARNING, TR("Could not start Copilot usage poller"));
}

static const char *pane_cwd(const Pane *pane, void *ctx)
{
    (void)ctx;
    return pane && pane->session ? term_pwd(&pane->session->term) : NULL;
}

static const SpawnProfile *pane_profile(const Pane *pane, void *ctx)
{
    (void)ctx;
    return pane && pane->session ? &pane->session->profile : NULL;
}

/* Remember a tab for "reopen closed tab" just before it goes away. */
static void remember_closed_tab(App *app, Workspace *ws, int index)
{
    if (!closed_tabs_push(&app->closed_tabs, &app->layout, ws, index,
                          pane_cwd, pane_profile, NULL))
        SDL_Log("termica: could not remember closed tab for reopen");
}

static void close_workspace_tab(App *app, int workspace, int index)
{
    Workspace *ws = workspace >= 0 && workspace < app->layout.workspace_count
                  ? app->layout.workspaces[workspace] : NULL;
    if (!ws || index < 0 || index >= ws->tab_count)
        return;
    if (!app->mux || app->mux_controller)
        remember_closed_tab(app, ws, index);
    if (app->mux) {
        if (app->mux_controller) {
            Pane *members[LAYOUT_MAX_PANES];
            int n = layout_collect_tab_panes(&app->layout, ws->tabs[index], members, LAYOUT_MAX_PANES);
            for (int i = 0; i < n; i++)
                if (!mux_client_send_close_pane(app->mux, members[i]->id))
                    break;
        }
        return;
    }
    app->drag_divider = NULL;
    input_autoscroll_start(app, 0);
    layout_remove_tab(&app->layout, ws, index, release_pane, NULL);
    app->tab_hover = -1;
    app->tab_new_hover = false;
    if (!ws->tab_count) {
        layout_remove_workspace(&app->layout, workspace, release_pane, NULL);
        if (!app->layout.workspace_count) {
            app->running = false;
            return;
        }
    }
    focus_changed(app);
}

void app_close_tab(App *app, int index)
{
    close_workspace_tab(app, app->layout.active_workspace, index);
}

bool app_close_tab_id(App *app, uint64_t id)
{
    int workspace;
    int index = locate_tab(app, id, &workspace);
    if (index < 0 || (app->mux && !app->mux_controller))
        return false;
    close_workspace_tab(app, workspace, index);
    return true;
}

bool app_focus_tab_id(App *app, uint64_t id)
{
    int workspace;
    int index = locate_tab(app, id, &workspace);
    if (index < 0)
        return false;
    if (workspace == app->layout.active_workspace) {
        app_switch_tab(app, index);
    } else {
        input_autoscroll_start(app, 0);
        app->drag_divider = NULL;
        app->tab_hover = -1;
        app->layout.active_workspace = workspace;
        app->layout.workspaces[workspace]->active_tab = index;
        focus_changed(app);
        send_mux_layout(app);
    }
    return true;
}

void app_switch_tab(App *app, int index)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    if (!ws || !ws->tab_count)
        return;
    index = SDL_clamp(index, 0, ws->tab_count - 1);
    if (index == ws->active_tab)
        return;
    app->drag_divider = NULL;
    input_autoscroll_start(app, 0);
    ws->active_tab = index;
    focus_changed(app);
    send_mux_layout(app);
}

void app_switch_workspace(App *app, int index)
{
    Layout *layout = &app->layout;

    if (index < 0 || index >= layout->workspace_count ||
        index == layout->active_workspace)
        return;
    app->drag_divider = NULL;
    input_autoscroll_start(app, 0);
    layout->active_workspace = index;
    app->tab_hover = -1;
    focus_changed(app);
    send_mux_layout(app);
}

void app_next_tab(App *app, int delta)
{
    int next;

    int count = app_tab_count(app);
    if (count <= 1)
        return;
    next = (app_tab_index(app) + delta) % count;
    if (next < 0)
        next += count;
    app_switch_tab(app, next);
}

bool app_split_pane_ex(App *app, SplitDir direction, const SessionSpawnOptions *with)
{
    Tab *tab = layout_active_tab(&app->layout);
    Session *current = app_active_session(app);
    if (!tab || app->layout.pane_count == LAYOUT_MAX_PANES)
        return false;
    if (app->mux)
        return app->mux_controller && mux_client_send_split(app->mux, tab->active_pane_id,
                   direction, 0.5f, (uint16_t)SDL_min(512, app->columns),
                   (uint16_t)SDL_min(512, app->rows), term_pwd(&current->term));
    Session *s = create_session(app, 80, 24);
    if (!s)
        return false;
    Pane *pane = layout_create_pane(&app->layout, 0, s);
    if (!pane) {
        session_free(s);
        free(s);
        return false;
    }
    input_autoscroll_start(app, 0);
    if (!layout_split_pane(&app->layout, tab, tab->active_pane_id, direction, 0.5f, pane)) {
        layout_discard_unattached_pane(&app->layout, pane->id, release_pane, NULL);
        return false;
    }
    app->drag_divider = NULL;
    s->tab_id = tab->id;
    focus_changed(app);
    SessionSpawnOptions opts = { .cwd = term_pwd(&current->term) };
    if (with)
        opts = *with;
    spawn_session(app, pane, &opts);
    return true;
}

bool app_split_pane(App *app, SplitDir direction)
{
    return app_split_pane_ex(app, direction, NULL);
}

static void close_pane(App *app, uint32_t id)
{
    Pane *members[LAYOUT_MAX_PANES];
    Layout *layout = &app->layout;
    for (int w = 0; w < layout->workspace_count; w++) {
        Workspace *ws = layout->workspaces[w];
        for (int t = 0; t < ws->tab_count; t++) {
            Tab *tab = ws->tabs[t];
            int n = layout_collect_tab_panes(layout, tab, members, LAYOUT_MAX_PANES);
            for (int p = 0; p < n; p++) {
                if (members[p]->id != id)
                    continue;
                input_autoscroll_start(app, 0);
                app->drag_divider = NULL;
                if (!layout_close_pane(layout, tab, id, release_pane, NULL)) {
                    layout_remove_tab(layout, ws, t, release_pane, NULL);
                    if (!ws->tab_count)
                        layout_remove_workspace(layout, w, release_pane, NULL);
                }
                app->tab_hover = -1;
                if (!layout->workspace_count)
                    app->running = false;
                else
                    focus_changed(app);
                return;
            }
        }
    }
}

void app_close_active_pane(App *app)
{
    Pane *pane = layout_active_pane(&app->layout);
    Workspace *ws = layout_active_workspace(&app->layout);
    Tab *tab = layout_active_tab(&app->layout);

    /* Closing the only pane closes the tab: keep it reopenable. */
    if (pane && ws && tab && layout_tab_pane_count(tab) == 1 &&
        (!app->mux || app->mux_controller))
        remember_closed_tab(app, ws, ws->active_tab);
    if (app->mux) {
        if (pane && app->mux_controller)
            mux_client_send_close_pane(app->mux, pane->id);
        return;
    }
    if (pane)
        close_pane(app, pane->id);
}

/* IP-002: ask before closing panes that still run something. Escape
 * cancels; Return confirms, since the dialog itself is the deliberate step.
 * If no dialog can be shown at all, closing proceeds rather than trapping
 * the user in a window they cannot close. */
bool app_confirm_close_panes(App *app, CloseGuardScope scope,
                                Pane *const *panes, int count)
{
    const char *titles[CLOSE_GUARD_NAMED_MAX];
    char heading[64];
    char body[512];
    int busy = 0;
    int named = 0;
    int pressed = 0;

    for (int i = 0; i < count; i++) {
        Session *s = panes[i] ? panes[i]->session : NULL;
        if (!session_is_busy(s))
            continue;
        busy++;
        if (named < CLOSE_GUARD_NAMED_MAX)
            titles[named++] = panes[i]->title_override[0]
                            ? panes[i]->title_override : s->term.title;
    }
    if (!busy)
        return true;

    close_guard_describe(scope, busy, titles, named, heading, sizeof heading,
                         body, sizeof body);
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel" },
        { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, close_guard_button(scope) }
    };
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING, app->window, heading, body,
        SDL_arraysize(buttons), buttons, NULL
    };
    if (!SDL_ShowMessageBox(&box, &pressed)) {
        SDL_Log("termica: close confirmation unavailable: %s", SDL_GetError());
        return true;
    }
    return pressed == 1;
}

void app_request_close_tab(App *app, int index)
{
    Workspace *ws = layout_active_workspace(&app->layout);
    Pane *members[LAYOUT_MAX_PANES];
    Tab *target;
    int count;

    if (!ws || index < 0 || index >= ws->tab_count)
        return;
    target = ws->tabs[index];
    count = layout_collect_tab_panes(&app->layout, target, members,
                                     LAYOUT_MAX_PANES);
    if (!app_confirm_close_panes(app, CLOSE_GUARD_TAB, members, count))
        return;
    /* The dialog is modal, but find the tab again rather than trust the
     * index across it. */
    for (int i = 0; i < ws->tab_count; i++)
        if (ws->tabs[i] == target) {
            app_close_tab(app, i);
            return;
        }
}

void app_request_close_active_pane(App *app)
{
    Pane *pane = layout_active_pane(&app->layout);

    if (!pane || !app_confirm_close_panes(app, CLOSE_GUARD_PANE, &pane, 1))
        return;
    app_close_active_pane(app);
}

void app_request_quit(App *app)
{
    /* A mux client only detaches; its shells keep running in the daemon. */
    if (!app->mux &&
        !app_confirm_close_panes(app, CLOSE_GUARD_WINDOW, app->layout.panes,
                             app->layout.pane_count))
        return;
    app->running = false;
}

/* Rebuild `node` into the tab. `pane` already stands where the subtree goes:
 * a branch splits it, and each side is rebuilt in turn. */
static bool replay_closed_tree(App *app, Tab *tab, const SplitNode *node,
                               Pane *pane, Pane **slots, int slot_count)
{
    if (node->kind == SPLIT_NODE_LEAF) {
        if (node->pane_id < (uint32_t)slot_count)
            slots[node->pane_id] = pane;
        return true;
    }
    Session *s = create_session(app, 80, 24);
    if (!s)
        return false;
    Pane *second = layout_create_pane(&app->layout, 0, s);
    if (!second) {
        session_free(s);
        free(s);
        return false;
    }
    if (!layout_split_pane(&app->layout, tab, pane->id, node->dir,
                           node->ratio, second)) {
        layout_discard_unattached_pane(&app->layout, second->id, release_pane,
                                       NULL);
        return false;
    }
    s->tab_id = tab->id;
    return replay_closed_tree(app, tab, node->first, pane, slots, slot_count) &&
           replay_closed_tree(app, tab, node->second, second, slots, slot_count);
}

bool app_reopen_closed_tab(App *app)
{
    Layout *layout = &app->layout;
    ClosedTab *closed = closed_tabs_pop(&app->closed_tabs);
    Pane *slots[LAYOUT_MAX_PANES] = {0};
    Pane *members[LAYOUT_MAX_PANES];
    Workspace *ws = NULL;
    int workspace = -1;

    if (!closed)
        return false;
    if (app->mux) {
        /* The daemon owns the layout; reopen as one shell in the directory
         * of the pane that had focus. */
        SessionSpawnOptions opts = { .cwd = closed->panes[closed->active_slot].cwd };
        profile_options(&closed->panes[closed->active_slot].profile, &opts);
        bool ok = app_new_tab_ex(app, &opts, true, NULL);
        closed_tab_free(closed);
        return ok;
    }

    for (int w = 0; w < layout->workspace_count; w++)
        if (layout->workspaces[w]->id == closed->workspace_id)
            workspace = w;
    if (workspace < 0)
        workspace = layout->active_workspace;
    ws = workspace >= 0 && workspace < layout->workspace_count
       ? layout->workspaces[workspace] : NULL;
    if (!ws || ws->tab_count >= LAYOUT_MAX_TABS ||
        layout->pane_count + closed->pane_count > LAYOUT_MAX_PANES) {
        toast_show(TOAST_WARNING, TR("Maximum number of panes or tabs reached"));
        closed_tabs_put_back(&app->closed_tabs, closed);
        return false;
    }

    Session *s = create_session(app, 80, 24);
    if (!s) {
        closed_tabs_put_back(&app->closed_tabs, closed);
        return false;
    }
    Pane *first = layout_create_pane(layout, 0, s);
    if (!first) {
        session_free(s);
        free(s);
        closed_tabs_put_back(&app->closed_tabs, closed);
        return false;
    }
    Tab *tab = layout_add_tab(layout, ws, first);
    if (!tab) {
        layout_discard_unattached_pane(layout, first->id, release_pane, NULL);
        closed_tabs_put_back(&app->closed_tabs, closed);
        return false;
    }
    s->tab_id = tab->id;
    SDL_strlcpy(tab->title, closed->title, sizeof tab->title);
    SDL_strlcpy(tab->icon, closed->icon, sizeof tab->icon);
    tab->color = closed->color;

    bool complete = replay_closed_tree(app, tab, closed->root, first, slots,
                                       closed->pane_count);
    for (int i = 0; i < closed->pane_count; i++)
        if (slots[i])
            SDL_strlcpy(slots[i]->title_override,
                        closed->panes[i].title_override,
                        sizeof slots[i]->title_override);
    tab->active_pane_id = slots[closed->active_slot]
                        ? slots[closed->active_slot]->id : first->id;
    tab->zoomed_pane_id = closed->zoomed_slot >= 0 && slots[closed->zoomed_slot]
                        ? slots[closed->zoomed_slot]->id : 0;
    if (closed->pinned)
        layout_set_tab_pinned(ws, ws->tab_count - 1, true);
    for (int i = 0; i < ws->tab_count; i++)
        if (ws->tabs[i] == tab) {
            layout_move_tab(ws, i, closed->index);
            break;
        }
    layout->active_workspace = workspace;

    input_autoscroll_start(app, 0);
    app->drag_divider = NULL;
    app->tab_hover = -1;
    focus_changed(app);

    /* Every pane in the tab gets a shell, even if the rebuild stopped early. */
    int count = layout_collect_tab_panes(layout, tab, members, LAYOUT_MAX_PANES);
    for (int i = 0; i < count; i++) {
        SessionSpawnOptions opts = {0};
        for (int k = 0; k < closed->pane_count; k++)
            if (slots[k] == members[i]) {
                opts.cwd = closed->panes[k].cwd;
                profile_options(&closed->panes[k].profile, &opts);
            }
        spawn_session(app, members[i], &opts);
    }
    if (!complete)
        toast_show(TOAST_WARNING, TR("Reopened the tab with fewer panes"));
    closed_tab_free(closed);
    return true;
}

void app_focus_pane(App *app, uint32_t id)
{
    Tab *tab = layout_active_tab(&app->layout);
    if (!tab || tab->active_pane_id == id)
        return;
    input_autoscroll_start(app, 0);
    app->drag_divider = NULL;
    app->link_pointer_valid = false;
    tab->active_pane_id = id;
    focus_changed(app);
    send_mux_layout(app);
}

static void rekey_tree(SplitNode *node, uint32_t offset)
{
    if (node->kind == SPLIT_NODE_LEAF) {
        node->pane_id += offset;
    } else {
        rekey_tree(node->first, offset);
        rekey_tree(node->second, offset);
    }
}

bool app_restore_session(App *app, const char *name)
{
    SavedSession saved;
    if (!session_store_load(NULL, name, &saved))
        return false;
    Layout *next = &saved.layout;
    /* Never let existing IPC IDs address a different shell after restore. */
    uint32_t offset = app->layout.pane_count ? app->layout.next_id : 0;
    if (offset > UINT32_MAX - next->next_id)
        goto failed;
    for (int i = 0; i < next->pane_count; i++) {
        Session *s = create_session(app, 80, 24);
        if (!s)
            goto failed;
        next->panes[i]->session = s;
        if (saved.panes[i].title)
            SDL_strlcpy(s->term.title, saved.panes[i].title, sizeof s->term.title);
    }
    for (int w = 0; w < next->workspace_count; w++) {
        Workspace *ws = next->workspaces[w];
        ws->id += offset;
        for (int t = 0; t < ws->tab_count; t++) {
            Tab *tab = ws->tabs[t];
            Pane *members[LAYOUT_MAX_PANES];
            int n = layout_collect_tab_panes(next, tab, members, LAYOUT_MAX_PANES);
            tab->id += offset;
            for (int i = 0; i < n; i++)
                members[i]->session->tab_id = tab->id;
            tab->active_pane_id += offset;
            if (tab->zoomed_pane_id)
                tab->zoomed_pane_id += offset;
            rekey_tree(tab->root, offset);
        }
    }
    for (int i = 0; i < next->pane_count; i++)
        next->panes[i]->id += offset;
    next->next_id += offset;
    input_autoscroll_start(app, 0);
    app->drag_divider = NULL;
    app->tab_hover = -1;
    layout_free(&app->layout, release_pane, NULL);
    app->layout = *next;
    *next = (Layout){0};
    focus_changed(app);
    for (int i = 0; i < app->layout.pane_count; i++) {
        SessionSpawnOptions opts = { .cwd = saved.panes[i].cwd };
        spawn_session(app, app->layout.panes[i], &opts);
    }
    session_store_free(&saved);
    return true;

failed:
    layout_free(next, release_pane, NULL);
    session_store_free(&saved);
    return false;
}

void app_pane_action(App *app, KeyAction action)
{
    Layout *layout = &app->layout;
    Tab *tab = layout_active_tab(layout);
    if (!tab)
        return;
    if (app->mux && !app->mux_controller && action != KEY_ACTION_WORKSPACE_NEXT &&
        action != KEY_ACTION_WORKSPACE_PREV)
        return;
    input_autoscroll_start(app, 0);
    app->drag_divider = NULL;
    switch (action) {
    case KEY_ACTION_PANE_FOCUS_LEFT: case KEY_ACTION_PANE_FOCUS_RIGHT:
    case KEY_ACTION_PANE_FOCUS_UP: case KEY_ACTION_PANE_FOCUS_DOWN:
        if (layout_focus_direction(layout, tab, (FocusDir)(action - KEY_ACTION_PANE_FOCUS_LEFT)))
            focus_changed(app);
        break;
    case KEY_ACTION_PANE_RESIZE_LEFT: case KEY_ACTION_PANE_RESIZE_RIGHT:
    case KEY_ACTION_PANE_RESIZE_UP: case KEY_ACTION_PANE_RESIZE_DOWN:
        if (layout_resize_pane(tab, tab->active_pane_id,
                               (FocusDir)(action - KEY_ACTION_PANE_RESIZE_LEFT), 0.05f))
            app_refit_layout(app);
        break;
    case KEY_ACTION_PANE_SWAP_NEXT: case KEY_ACTION_PANE_SWAP_PREV:
        if (layout_swap_pane(tab, tab->active_pane_id, action == KEY_ACTION_PANE_SWAP_NEXT ? 1 : -1))
            app_refit_layout(app);
        break;
    case KEY_ACTION_PANE_ZOOM:
        layout_toggle_zoom(tab);
        app_refit_layout(app);
        break;
    case KEY_ACTION_WORKSPACE_NEW: {
        int previous = layout->active_workspace;
        char name[32];
        SDL_snprintf(name, sizeof name, "Workspace %u", layout->next_id);
        if (app->mux) {
            mux_client_send_new_workspace(app->mux, name, (uint16_t)SDL_min(512, app->columns),
                                          (uint16_t)SDL_min(512, app->rows), NULL);
            return;
        }
        if (layout_add_workspace(layout, name)) {
            layout->active_workspace = layout->workspace_count - 1;
            if (!app_new_tab(app)) {
                layout_remove_workspace(layout, layout->active_workspace, release_pane, NULL);
                layout->active_workspace = previous;
            }
        }
        break;
    }
    case KEY_ACTION_WORKSPACE_NEXT: case KEY_ACTION_WORKSPACE_PREV:
        if (layout->workspace_count > 1) {
            int delta = action == KEY_ACTION_WORKSPACE_NEXT ? 1 : -1;
            layout->active_workspace = (layout->active_workspace + delta + layout->workspace_count) %
                                       layout->workspace_count;
            app->tab_hover = -1;
            focus_changed(app);
            toast_show(TOAST_INFO, layout_active_workspace(layout)->name);
        }
        break;
    case KEY_ACTION_SESSION_SAVE:
        if (session_store_save(layout, NULL, app->session_name))
            toast_show(TOAST_INFO, TR("Session layout saved"));
        else
            toast_show(TOAST_ERROR, TR("Could not save session layout"));
        break;
    case KEY_ACTION_SESSION_RESTORE: {
        if (app->mux) {
            toast_show(TOAST_INFO, TR("Detach instead of replacing a live mux session"));
            return;
        }
        const SDL_MessageBoxButtonData buttons[] = {
            { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, TR("Cancel") },
            { 0, 1, TR("Restore") }
        };
        const SDL_MessageBoxData box = {
            SDL_MESSAGEBOX_WARNING, app->window, TR("Restore session?"),
            TR("Restoring replaces the current layout and starts new shells."),
            SDL_arraysize(buttons), buttons, NULL
        };
        int choice = 0;
        if (SDL_ShowMessageBox(&box, &choice) && choice == 1 && !app_restore_session(app, app->session_name))
            toast_show(TOAST_ERROR, TR("Could not restore saved session"));
        break;
    }
    default:
        break;
    }
    send_mux_layout(app);
}

void app_toggle_tab_bar(App *app)
{
    app->settings.tab_bar = !app->settings.tab_bar;
    app->tab_hover = -1;
    app->tab_new_hover = false;
    fit_grid(app);
    render_invalidate(app);
    app->needs_redraw = true;
}

static bool load_and_show_theme(App *app, const char *name, bool save,
                                char *error, size_t error_cap)
{
    ColorScheme next_colors = {};
    ThemeMeta meta = {};
    int i;

    if (!app || !name || !name[0])
        return false;
    if (!theme_load(name, &next_colors, &meta, error, error_cap))
        return false;

    (void)i;
    app_show_colors(app, &next_colors);
    if (save) {
        ui_settings_save(app, "theme");
        project_ui_theme_chosen(app);
    }
    return true;
}

void app_show_colors(App *app, const ColorScheme *colors)
{
    app->settings.colors = *colors;
    glyphs_set_rendering(&app->glyphs,
                         glyph_render_mode_for(app->settings.font_rendering),
                         colors_bg_is_dark(app->settings.colors.background));
    for (int i = 0; i < app->layout.pane_count; i++)
        term_set_colors(&app->layout.panes[i]->session->term, &app->settings.colors);
    render_invalidate(app);
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    app->needs_redraw = true;
}

bool app_apply_theme(App *app, const char *name, char *error, size_t error_cap)
{
    return load_and_show_theme(app, name, true, error, error_cap);
}

bool app_preview_theme(App *app, const char *name, char *error, size_t error_cap)
{
    return load_and_show_theme(app, name, false, error, error_cap);
}

/* IP-007: with a light/dark pair, switch when the system appearance does. */
static void follow_system_appearance(App *app)
{
    bool light = appearance_system_is_light();
    char error[256] = "";
    const char *name;

    if (light == app->appearance_light)
        return;
    app->appearance_light = light;
    /* IP-301: high contrast owns the colours (and clears follow-system). */
    if (!app->settings.theme_follow_system || app->a11y.high_contrast)
        return;
    name = settings_appearance_theme(&app->settings, light);
    if (app_preview_theme(app, name, error, sizeof error)) {
        char message[192];
        snprintf(message, sizeof message,
                 light ? TR("Theme: %s (Windows light mode)") : TR("Theme: %s (Windows dark mode)"),
                 name);
        toast_show(TOAST_INFO, message);
    } else if (error[0]) {
        toast_show(TOAST_ERROR, error);
    }
}

void app_cycle_theme(App *app, int delta)
{
    ThemeMeta *list;
    int count;
    int current = -1;
    int next_idx;
    char err[256] = "";

    if (!app)
        return;
    if (delta == 0)
        delta = 1;
    list = (ThemeMeta *)calloc((size_t)THEME_MAX_LIST, sizeof *list);
    if (!list)
        return;
    count = theme_list(list, THEME_MAX_LIST);
    if (count <= 0) {
        free(list);
        return;
    }
    for (int i = 0; i < count; i++) {
        if (SDL_strcasecmp(list[i].id, app->settings.colors.scheme_name) == 0) {
            current = i;
            break;
        }
    }
    if (current < 0)
        next_idx = 0;
    else
        next_idx = ((current + delta) % count + count) % count;

    if (app_apply_theme(app, list[next_idx].id, err, sizeof err)) {
        char msg[192];
        const char *label = list[next_idx].name[0]
            ? list[next_idx].name : list[next_idx].id;
        snprintf(msg, sizeof msg, TR("Theme: %s"), label);
        toast_show(TOAST_INFO, msg);
    } else if (err[0]) {
        toast_show(TOAST_ERROR, err);
    }
    free(list);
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

static void on_mux_event(void *unused)
{
    (void)unused;
    SDL_Event wake = { .user = { .type = SDL_EVENT_USER, .code = APP_EVENT_PTY } };
    SDL_PushEvent(&wake);
}

static bool apply_mux_event(App *app, const MuxEvent *event)
{
    MuxReader r = {event->payload, event->length, 0};
    switch (event->type) {
    case MUX_EVENT_DISCONNECTED:
        fprintf(stderr, "Mux disconnected: %s\n", event->payload ? (const char *)event->payload : "connection closed");
        if (!app->mux_ready && !app->mux_controller) {
            /* Dropped before the first state: most likely a daemon from
             * another termica version (the protocol changed in IP-202). */
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "termica",
                TR("Could not attach to the mux session.\n\n"
                   "If it was started by a different version of termica, stop it with\n"
                   "    termica mux kill <name>\n"
                   "and attach again. Its shells end when it stops."), app->window);
        } else if (app->mux_ready && app_tab_count(app) > 0) {
            /* The daemon went away under a working window (for example
             * 	ermica mux kill): say so instead of vanishing. */
            const char *const buttons[] = { TR("Close") };
            char message[256];
            snprintf(message, sizeof message,
                     TR("The mux session '%s' ended, so its shells have closed.\n\n"
                        "This window will close."), app->mux_name[0] ? app->mux_name : "?");
            fprintf(stderr, "Mux session '%s' ended\n", app->mux_name);
            app_ask(app, "termica", message, buttons, 1);
        }
        return false;
    case MUX_MSG_WELCOME: {
        uint32_t version;
        uint8_t controller;
        if (mux_read_u32(&r, &version) && version != MUX_PROTO_VERSION)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "termica",
                TR("This mux session was started by a different version of termica.\n\n"
                   "Stop it with\n    termica mux kill <name>\nand attach again."), app->window);
        r.pos = 0;
        if (!mux_read_u32(&r, &version) || version != MUX_PROTO_VERSION ||
            !mux_read_str(&r, NULL, 0) || !mux_read_u8(&r, &controller) ||
            controller > 1 || r.pos != r.len)
            return false;
        app->mux_controller = controller != 0;
        if (app->mux_ready)
            app_refit_layout(app);
        toast_show(TOAST_INFO, controller ? TR("Mux: you control this session") : TR("Mux: observing session"));
        return true;
    }
    case MUX_MSG_ERROR: {
        char message[256];
        if (!mux_read_str(&r, message, sizeof message) || r.pos != r.len)
            return false;
        fprintf(stderr, "Mux: %s\n", message);
        toast_show(TOAST_WARNING, message);
        return app->mux_ready;
    }
    case MUX_MSG_NEW_PANE: {
        uint32_t request, tab;
        if (!mux_read_u32(&r, &request) || !mux_read_u32(&r, &tab) || r.pos != r.len)
            return false;
        app->mux_acked_request = request;
        app->mux_created_tab = tab;
        return true;
    }
    case MUX_MSG_STATE_SNAPSHOT:
        app->drag_divider = NULL;
        app->tab_hover = -1;
        app->link_pointer_valid = false;
        input_autoscroll_start(app, 0);
        break;
    case MUX_MSG_PANE_SNAPSHOT: case MUX_MSG_PANE_EXITED:
    case MUX_MSG_OUTPUT: case MUX_MSG_RESIZE: case MUX_MSG_USER_VAR:
        break;
    default:
        return false;
    }
    if (!mux_view_apply(&app->layout, app->mux, event))
        return false;
    if (event->type == MUX_MSG_STATE_SNAPSHOT || event->type == MUX_MSG_PANE_SNAPSHOT) {
        app->mux_ready = app->layout.pane_count > 0;
        for (int i = 0; i < app->layout.pane_count; i++)
            if (!app->layout.panes[i]->session->remote_synced)
                app->mux_ready = false;
        if (app->mux_ready)
            focus_changed(app);
        if (app->mux_ready && event->type == MUX_MSG_STATE_SNAPSHOT)
            tab_ui_layout_changed(app);
    }
    app->needs_redraw = true;
    return true;
}

static void poll_mux(App *app)
{
    if (!app->mux)
        return;
    size_t bytes = 0;
    for (int i = 0; i < 64; i++) {
        MuxEvent event;
        if (!mux_client_poll(app->mux, &event))
            return;
        bytes += event.length;
        bool ok = apply_mux_event(app, &event);
        mux_event_free(&event);
        if (!ok) {
            app->mux_failed = true;
            app->running = false;
            return;
        }
        if (bytes >= 1024u * 1024u)
            break;
    }
    on_mux_event(NULL);
}

static int run_mux_cli(const char *exe, const char *command, const char *name)
{
    if (strcmp(command, "ls") == 0)
        return mux_cli_list();
    if (strcmp(command, "kill") == 0)
        return mux_cli_kill(name);
    if (strcmp(command, "serve") == 0) {
        Settings settings;
        LuaEngine *lua = NULL;
        char error[256] = "";
        (void)settings_load_lua(&settings, &lua, error, sizeof error);
        lua_engine_destroy(lua);
        if (error[0]) {
            fprintf(stderr, "%s\n", error);
            return 1;
        }
        return mux_server_run(name, &settings);
    }
    if (strcmp(command, "start") == 0) {
        if (mux_ipc_is_listening(name))
            return 0;
        const char *args[] = {exe, "mux", "serve", name, NULL};
        bool started = false;
#ifdef _WIN32
        wchar_t *line = pty_build_command_line(args, 4);
        STARTUPINFOW startup = { .cb = sizeof startup };
        PROCESS_INFORMATION child = {0};
        /* SDL's Windows launcher inherits handles even in background mode.
         * A CLI caller's output pipe must reach EOF when this command exits. */
        if (line && CreateProcessW(NULL, line, NULL, NULL, FALSE, DETACHED_PROCESS,
                                   NULL, NULL, &startup, &child)) {
            CloseHandle(child.hThread);
            CloseHandle(child.hProcess);
            started = true;
        }
        free(line);
#else
        SDL_PropertiesID props = SDL_CreateProperties();
        SDL_Process *process = NULL;
        if (props && SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args) &&
            SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true))
            process = SDL_CreateProcessWithProperties(props);
        SDL_DestroyProperties(props);
        if (process) {
            SDL_DestroyProcess(process);
            started = true;
        }
#endif
        if (started) {
            uint64_t deadline = SDL_GetTicks() + 3000;
            do {
                if (mux_ipc_is_listening(name))
                    return 0;
                SDL_Delay(20);
            } while (SDL_GetTicks() < deadline);
        }
        fprintf(stderr, "Could not start mux session '%s'\n", name);
        return 1;
    }
    fprintf(stderr, "Usage: termica mux {start|serve|attach|ls|kill} [name]\n"
                    "       termica mux attach --ssh HOST [name] [--remote-termica PATH]\n"
                    "       termica mux ls --ssh HOST [--remote-termica PATH]\n");
    return 1;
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

/* Each bar's subprocess is configured independently and only runs while its
 * visible formats use cava. Sharing raw frames would mix incompatible ramps. */
static void sync_bar_cava(App *app, const Statusbar *sb,
                           StatusbarRuntime *runtime, bool visible)
{
    const StatusbarModule *m = &sb->modules[STATUSBAR_CAVA];
    bool want = visible && statusbar_uses_module(sb, STATUSBAR_CAVA);
    int max_level;

    if (!want) {
        cava_close(runtime->cava);
        runtime->cava = NULL;
        runtime->cava_peak = 0.0f;
        runtime->cava_peak_ms = 0;
        return;
    }
    max_level = statusbar_cava_max_level(sb);
    if (runtime->cava && runtime->cava_bars == m->bars &&
        runtime->cava_framerate == m->framerate &&
        runtime->cava_max_level == max_level &&
        strcmp(runtime->cava_path, m->cava_path) == 0)
        return;

    cava_close(runtime->cava);
    runtime->cava_bars = m->bars;
    runtime->cava_framerate = m->framerate;
    runtime->cava_max_level = max_level;
    runtime->cava_peak = 0.0f;
    runtime->cava_peak_ms = 0;
    SDL_strlcpy(runtime->cava_path, m->cava_path, sizeof runtime->cava_path);
    runtime->cava = cava_open(m->bars, m->framerate, max_level, m->cava_path,
                              on_cava_frame, app);
}

static void sync_cava(App *app)
{
    sync_bar_cava(app, &app->statusbar, &app->statusbar_runtime,
                   !app->zen_mode && app->settings.statusbar);
    sync_bar_cava(app, &app->top_bar, &app->top_bar_runtime,
                   !app->zen_mode && app->settings.top_bar);
}

void app_toggle_zen_mode(App *app)
{
    SDL_Window *window = app->window;
    SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    bool enter = !app->zen_mode;
    bool maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    WindowDecoration decoration = (WindowDecoration)app->settings.decoration;
    bool title = !enter && app->settings.title_bar && decoration != WINDOW_DECORATION_NATIVE;
    SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    SDL_Rect bounds;

    if (flags & SDL_WINDOW_FULLSCREEN)
        return;
    if (enter) {
        if (!SDL_GetDisplayUsableBounds(display, &bounds))
            return;
        if (maximized) {
            SDL_RestoreWindow(window);
            SDL_SyncWindow(window);
        }
        SDL_Rect *saved = &app->zen_restore_bounds;
        SDL_GetWindowPosition(window, &saved->x, &saved->y);
        SDL_GetWindowSize(window, &saved->w, &saved->h);
        app->zen_was_maximized = maximized;
        if (decoration == WINDOW_DECORATION_NATIVE)
            decoration = WINDOW_DECORATION_ROUNDED;
        int w = bounds.w * 85 / 100;
        int h = bounds.h * 85 / 100;
        bounds = (SDL_Rect){ bounds.x + (bounds.w - w) / 2,
                             bounds.y + (bounds.h - h) / 2, w, h };
    } else {
        bounds = app->zen_restore_bounds;
        SDL_Rect work;
        if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForRect(&bounds), &work) &&
            !SDL_HasRectIntersection(&bounds, &work)) {
            bounds.w = SDL_min(bounds.w, work.w);
            bounds.h = SDL_min(bounds.h, work.h);
            bounds.x = work.x + (work.w - bounds.w) / 2;
            bounds.y = work.y + (work.h - bounds.h) / 2;
        }
    }
    if (!window_set_decoration(window, decoration, title)) {
        if (enter && maximized)
            SDL_MaximizeWindow(window);
        toast_show(TOAST_WARNING, TR("Unable to change Zen mode decoration"));
        app->needs_redraw = true;
        return;
    }
    app->zen_mode = enter;
    app->decoration = decoration;
    app->title_bar = title;
    if (!enter && maximized) {
        SDL_RestoreWindow(window);
        SDL_SyncWindow(window);
    }
    SDL_SetWindowSize(window, bounds.w, bounds.h);
    if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") != 0)
        SDL_SetWindowPosition(window, bounds.x, bounds.y);
    SDL_SyncWindow(window);
    if (!enter && app->zen_was_maximized)
        SDL_MaximizeWindow(window);
    app->backdrop = window_sync_chrome(window, (WindowBackdrop)app->settings.backdrop,
                                       decoration, chrome_corner_radius(app));
    sync_copilot_poll(app);
    sync_cava(app);
    fit_grid(app);
    render_invalidate(app);
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    lua_engine_mark_statusbar_dirty(app->lua);
    app->needs_redraw = true;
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

static Uint32 SDLCALL on_lua_anim_timer(void *userdata, SDL_TimerID timer_id,
                                        Uint32 interval)
{
    SDL_Event event;

    (void)userdata;
    (void)timer_id;
    (void)interval;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_LUA_ANIM;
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

/* Prepare each bar's font before releasing its live metrics and glyph cache. */
static void open_bar_font(App *app, const Statusbar *sb, Glyphs *glyphs,
                           const char *grid_font_path)
{
    const char *face = sb->font[0] ? sb->font : NULL;
    const char *sb_font = NULL;
    Glyphs next;
    bool opened;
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

    opened = glyphs_open_statusbar(&next, app->renderer, sb_font,
                                    sb->point_size, app->display_scale);
    if (!opened && sb_font != grid_font_path)
        opened = glyphs_open_statusbar(&next, app->renderer, grid_font_path,
                                        sb->point_size, app->display_scale);
    if (opened) {
        glyphs_close(glyphs);
        *glyphs = next;
    } else {
        fprintf(stderr, "statusbar font: %s\n", SDL_GetError());
    }
}

static void open_statusbar_font(App *app, const char *grid_font_path)
{
    open_bar_font(app, &app->statusbar, &app->statusbar_glyphs, grid_font_path);
    open_bar_font(app, &app->top_bar, &app->top_bar_glyphs, grid_font_path);
}

static void sync_watch_extra_paths(ConfigWatch *watch, const App *app)
{
    const char *const *lua_paths = nullptr;
    int count = lua_engine_watched_paths(app ? app->lua : nullptr, &lua_paths);
    const char *combined[LUA_MAX_WATCHED_FILES];
    char theme_path[512] = "";
    int out_count = 0;

    for (int i = 0; i < count && out_count < LUA_MAX_WATCHED_FILES; i++)
        combined[out_count++] = lua_paths[i];

    if (app && app->settings.colors.scheme_name[0] &&
        out_count < LUA_MAX_WATCHED_FILES &&
        theme_resolve_path(app->settings.colors.scheme_name,
                           theme_path, sizeof theme_path)) {
        bool already = false;
        for (int i = 0; i < out_count; i++) {
            if (strcmp(combined[i], theme_path) == 0) {
                already = true;
                break;
            }
        }
        if (!already)
            combined[out_count++] = theme_path;
    }
    config_watch_set_extra_paths(watch, combined, out_count);
}

/* Compose an effective Statusbar from its disk TOML snapshot (`base_*`),
 * custom Lua module defaults, and any `config.statusbar` / `config.top_bar`
 * Lua overlay without mutating `statusbar.toml` or `top_bar.toml` on disk. */
static bool compose_effective_bar(App *app, bool top_bar, bool *out_changed,
                                  char *error, size_t error_cap)
{
    Statusbar *dst = top_bar ? &app->top_bar : &app->statusbar;
    const Statusbar *base = top_bar ? &app->base_top_bar : &app->base_statusbar;
    Statusbar next;
    bool changed;

    if (lua_engine_bar_inherits_base(app->lua, top_bar))
        next = *base;
    else
        statusbar_default(&next);

    lua_engine_seed_bar_defaults(app->lua, &next);
    if (!lua_engine_apply_bar_overlay(app->lua, top_bar, &next,
                                      error, error_cap))
        return false;

    changed = memcmp(dst, &next, sizeof next) != 0;
    *dst = next;
    if (out_changed)
        *out_changed = changed;
    return true;
}

/* Apply a validated file snapshot on the UI thread. Font resources are
 * prepared before replacing the old ones, so a failed load keeps the live
 * configuration and grid intact. */
static void reload_files(App *app, ConfigWatch *watch, unsigned changes,
                         const char *font_override, bool size_override)
{
    char error[256] = "";
    unsigned reload_bar_fonts = 0;
    bool refit = false;

    if (changes & CONFIG_WATCH_SETTINGS) {
        Settings next_base = {};
        LuaEngine *next_lua = nullptr;

        if (!settings_evaluate_lua(&next_base, &next_lua, error, sizeof error)) {
            toast_show(TOAST_ERROR, error[0] ? error : TR("Configuration reload failed"));
        } else {
            UiOverrides next_ov = app->ui_overrides;
            bool ov_changed = ui_overrides_reconcile(&next_ov,
                                                     &app->lua_base_settings,
                                                     &next_base);
            Settings next = next_base;
            Settings old = app->settings;
            unsigned diff;
            char old_path[sizeof app->font_path];
            float next_size;
            Glyphs next_glyphs;
            bool font_ok = true;

            ui_overrides_apply(&next_ov, &next);
            a11y_app_apply(app, &next);   /* IP-301 */
            diff = settings_diff(&old, &next);
            next_size = size_override ? app->base_point_size : next.point_size;
            SDL_strlcpy(old_path, app->font_path, sizeof old_path);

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
                font_ok = open_grid_font(app, &next, &next_glyphs, next_size,
                                         app->display_scale);
            }
            if (!font_ok) {
                lua_engine_destroy(next_lua);
                SDL_strlcpy(app->font_path, old_path, sizeof app->font_path);
                toast_show(TOAST_ERROR, TR("Configuration reload: unable to open font"));
            } else {
                int i;
                bool warned = false;

                if (strcmp(app->settings.language, next.language) != 0)
                    i18n_set_language(next.language);   /* IP-302 */
                app->settings = next;
                app->lua_base_settings = next_base;
                app->ui_overrides = next_ov;
                if (ov_changed)
                    (void)ui_overrides_save(&app->ui_overrides);
                lua_ui_detach(app);
                lua_engine_destroy(app->lua);
                app->lua = next_lua;
                sync_watch_extra_paths(watch, app);
                lua_ui_sync_after_reload(app);
                refit = true;
                if (app->lua_render)
                    lua_render_invalidate(app->lua_render);
                render_invalidate_background_image(app);
                invalidate_lua_tab_titles(app);

                if (diff & SETTINGS_DIFF_FONT) {
                    glyphs_close(&app->glyphs);
                    app->glyphs = next_glyphs;
                    render_invalidate(app);
                    app->base_point_size = next_size;
                    app->current_point_size = next_size;
                    reload_bar_fonts |= CONFIG_WATCH_STATUSBAR | CONFIG_WATCH_TOP_BAR;
                    refit = true;
                }
                if (diff & SETTINGS_DIFF_LIGATURES) {
                    render_invalidate(app);
                    app->needs_redraw = true;
                }
                if (diff & SETTINGS_DIFF_COLORS) {
                    glyphs_set_rendering(&app->glyphs,
                                         glyph_render_mode_for(next.font_rendering),
                                         colors_bg_is_dark(next.colors.background));
                    for (i = 0; i < app->layout.pane_count; i++)
                        term_set_colors(&app->layout.panes[i]->session->term, &next.colors);
                }
                if (diff & SETTINGS_DIFF_TERMINAL) {
                    if (next.cursor_shape != old.cursor_shape)
                        render_invalidate(app);
                    for (i = 0; i < app->layout.pane_count; i++)
                        term_set_scrollback_lines(&app->layout.panes[i]->session->term,
                                                  (size_t)next.scrollback_lines);
                    sync_ipc(app);
                    sync_copilot_poll(app);
                }
                if (diff & SETTINGS_DIFF_CURSOR) {
                    if (next.cursor_fx != old.cursor_fx)
                        render_invalidate(app);
                    app->needs_redraw = true;
                }
                if (diff & SETTINGS_DIFF_WINDOW) {
                    WindowDecoration decoration = (WindowDecoration)next.decoration;
                    if (app->zen_mode && decoration == WINDOW_DECORATION_NATIVE)
                        decoration = WINDOW_DECORATION_ROUNDED;
                    bool title_bar = !app->zen_mode && next.title_bar &&
                                     decoration != WINDOW_DECORATION_NATIVE;
                    if ((decoration != app->decoration || title_bar != app->title_bar) &&
                        !window_set_decoration(app->window, decoration, title_bar)) {
                        toast_show(TOAST_WARNING, TR("Configuration reload: unable to change window frame"));
                        warned = true;
                    } else {
                        app->decoration = decoration;
                        app->title_bar = title_bar;
                    }
                    app->panel_opacity = next.panel_opacity;
                    if (next.corner_radius != old.corner_radius) {
                        int corner_px = geometry_corner_radius_pt(
                            next.corner_radius, app->display_scale);
                        Panel next_panel;
                        Glass next_glass;
                        if (panel_init_radius(&next_panel, app->renderer,
                                              app->display_scale, corner_px)) {
                            panel_free(&app->panel);
                            app->panel = next_panel;
                        }
                        if (glass_init_radius(&next_glass, app->renderer,
                                              app->display_scale, corner_px)) {
                            glass_free(&app->glass);
                            app->glass = next_glass;
                        }
                    }
                    app->backdrop = window_sync_chrome(app->window,
                        (WindowBackdrop)next.backdrop, app->decoration,
                        chrome_corner_radius(app));
                    if (app->backdrop != WINDOW_BACKDROP_PANEL)
                        glass_sync_window_rect(&app->glass, app->window);
                    refit = true;
                }
                {
                    bool sb_changed = false;
                    bool tb_changed = false;
                    char bar_err[256] = "";

                    if (!compose_effective_bar(app, false, &sb_changed,
                                               bar_err, sizeof bar_err)) {
                        toast_show(TOAST_WARNING, bar_err);
                        warned = true;
                    } else if (sb_changed) {
                        chrome_bar_images_invalidate(&app->statusbar_runtime);
                        reload_bar_fonts |= CONFIG_WATCH_STATUSBAR;
                        refit = true;
                    }
                    if (!compose_effective_bar(app, true, &tb_changed,
                                               bar_err, sizeof bar_err)) {
                        toast_show(TOAST_WARNING, bar_err);
                        warned = true;
                    } else if (tb_changed) {
                        chrome_bar_images_invalidate(&app->top_bar_runtime);
                        reload_bar_fonts |= CONFIG_WATCH_TOP_BAR;
                        refit = true;
                    }
                }
                if (!warned && !app->a11y.quiet_reload)
                    toast_show(TOAST_INFO, TR("Configuration reloaded"));
                app->a11y.quiet_reload = false;
                lua_engine_emit_simple_event(app->lua, app,
                                             LUA_HOOK_CONFIG_RELOADED);
                app->needs_redraw = true;
            }
        }
    }
    if (changes & CONFIG_WATCH_STATUSBAR) {
        bool base_changed = false;
        bool eff_changed = false;
        if (!statusbar_reload(&app->base_statusbar, &base_changed,
                              error, sizeof error) ||
            !compose_effective_bar(app, false, &eff_changed,
                                   error, sizeof error))
            toast_show(TOAST_ERROR, error[0] ? error : TR("Configuration reload failed"));
        else if (base_changed || eff_changed) {
            chrome_bar_images_invalidate(&app->statusbar_runtime);
            reload_bar_fonts |= CONFIG_WATCH_STATUSBAR;
            refit = true;
            app->needs_redraw = true;
        }
    }
    if (changes & CONFIG_WATCH_TOP_BAR) {
        bool base_changed = false;
        bool eff_changed = false;
        if (!top_bar_reload(&app->base_top_bar, &base_changed,
                            error, sizeof error) ||
            !compose_effective_bar(app, true, &eff_changed,
                                   error, sizeof error))
            toast_show(TOAST_ERROR, error[0] ? error : TR("Configuration reload failed"));
        else if (base_changed || eff_changed) {
            chrome_bar_images_invalidate(&app->top_bar_runtime);
            reload_bar_fonts |= CONFIG_WATCH_TOP_BAR;
            refit = true;
            app->needs_redraw = true;
        }
    }
    if (reload_bar_fonts & CONFIG_WATCH_STATUSBAR)
        open_bar_font(app, &app->statusbar, &app->statusbar_glyphs,
                       app->font_path[0] ? app->font_path : NULL);
    if (reload_bar_fonts & CONFIG_WATCH_TOP_BAR)
        open_bar_font(app, &app->top_bar, &app->top_bar_glyphs,
                       app->font_path[0] ? app->font_path : NULL);
    sync_cava(app);
    chrome_statusbar_tick(app);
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

static bool app_want_behind_backdrop(const App *app)
{
    return app && chrome_corner_radius(app) > 0 &&
           app->backdrop != WINDOW_BACKDROP_PANEL;
}

static void dispatch_event(App *app, const SDL_Event *event)
{
    switch (event->type) {
    case SDL_EVENT_QUIT:
        /* Window close button, Alt+F4, or the OS asking: confirm running
         * work first (IP-002). */
        app_request_quit(app);
        break;
    case SDL_EVENT_USER:
        if (event->user.code == APP_EVENT_BLINK) {
            /* IP-301: with reduced motion the cursor stays lit. */
            app->cursor_lit = app->a11y.reduced_motion || !app->cursor_lit;
            if (app->cursor_blinks &&
                !(app->settings.cursor_fx && app->settings.cursor_smooth_blink))
                app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_AUTOSCROLL) {
            input_autoscroll_tick(app);
        } else if (event->user.code == APP_EVENT_STATUSBAR) {
            chrome_statusbar_tick(app);
            if (glass_tick(&app->glass, app->window,
                           app->backdrop != WINDOW_BACKDROP_PANEL,
                           app_want_behind_backdrop(app)))
                app->needs_redraw = true;
            lua_engine_gc_step(app->lua);
        } else if (event->user.code == APP_EVENT_SEARCH) {
            Session *s = app_active_session(app);
            if (s && search_pending(&s->search))
                app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_IMAGE) {
            app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_CAVA) {
            app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_LUA_ANIM) {
            if (app->lua_render)
                lua_render_invalidate(app->lua_render);
            app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_IPC) {
            ipc_pump(app->ipc, app);
        } else if (event->user.code == APP_EVENT_APPROVALS) {
            approvals_ui_tick(app);
        } else if (event->user.code == APP_EVENT_GLASS) {
            if (glass_tick(&app->glass, app->window,
                           app->backdrop != WINDOW_BACKDROP_PANEL,
                           app_want_behind_backdrop(app)))
                app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_FS) {
            if (lua_ui_poll_fs(app))
                app->needs_redraw = true;
        } else if (event->user.code == APP_EVENT_NOTIFY_CLICK) {
            app_handle_notification_click(app, (uint32_t)(uintptr_t)event->user.data1);
        } else if (event->user.code == APP_EVENT_PATH_PROBE) {
            pathlink_open_finish(app, event->user.data1);
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        app->last_input_ms = SDL_GetTicks();
        a11y_app_key(app);
        input_handle_key_down(app, &event->key);
        break;
    case SDL_EVENT_TEXT_INPUT:
        app->last_input_ms = SDL_GetTicks();
        a11y_app_key(app);
        input_handle_text_input(app, &event->text);
        break;
    case SDL_EVENT_TEXT_EDITING:
        app->last_input_ms = SDL_GetTicks();
        input_handle_text_editing(app, &event->edit);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        app->last_input_ms = SDL_GetTicks();
        input_handle_mouse_motion(app, &event->motion);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        app->last_input_ms = SDL_GetTicks();
        input_handle_mouse_button(app, &event->button);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        app->last_input_ms = SDL_GetTicks();
        input_handle_mouse_wheel(app, &event->wheel);
        break;
    case SDL_EVENT_DROP_BEGIN:
    case SDL_EVENT_DROP_FILE:
    case SDL_EVENT_DROP_TEXT:
    case SDL_EVENT_DROP_POSITION:
    case SDL_EVENT_DROP_COMPLETE:
        drop_handle_event(app, &event->drop);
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
        if (app->backdrop != WINDOW_BACKDROP_PANEL)
            glass_request_capture(&app->glass, app->window,
                                  app_want_behind_backdrop(app));
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        input_handle_focus(app, false);
        if (app->backdrop != WINDOW_BACKDROP_PANEL)
            glass_request_capture(&app->glass, app->window,
                                  app_want_behind_backdrop(app));
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_SHOWN:
        app->needs_redraw = true;
        break;
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
        window_sync_chrome(app->window, app->backdrop, app->decoration,
                           chrome_corner_radius(app));
        if (app->backdrop != WINDOW_BACKDROP_PANEL) {
            glass_sync_window_rect(&app->glass, app->window);
            glass_request_capture(&app->glass, app->window,
                                  app_want_behind_backdrop(app));
        }
        app->needs_redraw = true;
        break;
    case SDL_EVENT_WINDOW_MOVED:
        if (app->backdrop != WINDOW_BACKDROP_PANEL &&
            glass_sync_window_rect(&app->glass, app->window))
            app->needs_redraw = true;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        fit_grid(app);
        break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        handle_display_scale_changed(app);
        break;
    case SDL_EVENT_SYSTEM_THEME_CHANGED:
        follow_system_appearance(app);
        break;
    case SDL_EVENT_RENDER_TARGETS_RESET:
        chrome_statusbar_images_invalidate(app);
        render_invalidate(app);
        render_invalidate_background_image(app);
        glass_invalidate(&app->glass);
        lua_render_invalidate(app->lua_render);
        app->needs_redraw = true;
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
        chrome_statusbar_images_invalidate(app);
        render_free(app);
        lua_render_invalidate_textures(app->lua_render);
        cursor_fx_invalidate_textures(&app->cursor_fx);
        glyphs_reset(&app->glyphs);
        glyphs_reset(&app->statusbar_glyphs);
        glyphs_reset(&app->top_bar_glyphs);
        panel_free(&app->panel);
        glass_free(&app->glass);
        images_free(&app->images);
        {
            int corner_px = geometry_corner_radius_pt(
                app->settings.corner_radius, app->display_scale);
            if (!panel_init_radius(&app->panel, app->renderer,
                                   app->display_scale, corner_px))
                fprintf(stderr, "panel reset: %s\n", SDL_GetError());
            if (!glass_init_radius(&app->glass, app->renderer,
                                   app->display_scale, corner_px))
                fprintf(stderr, "glass reset: %s\n", SDL_GetError());
            else {
                glass_set_wake_event(&app->glass, APP_EVENT_GLASS);
                glass_sync_window_rect(&app->glass, app->window);
                if (app->backdrop != WINDOW_BACKDROP_PANEL)
                    glass_request_capture(&app->glass, app->window,
                                          app_want_behind_backdrop(app));
            }
        }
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
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT |
          SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, TR("Deny") },
        { 0, 0, TR("Allow") }
    };
    char detail[512];
    int pressed = 1;
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING, app->window, TR("Allow notification?"), detail,
        SDL_arraysize(buttons), buttons, NULL
    };

    if (app->settings.notifications == SETTINGS_OSC52_DENY)
        return false;
    if (app->settings.notifications == SETTINGS_OSC52_ALLOW)
        return true;
    snprintf(detail, sizeof detail, TR("A program requests a notification:\n%.400s"),
             item->title[0] ? item->title : item->body);
    return SDL_ShowMessageBox(&box, &pressed) && pressed == 0;
}

/* IP-006: a pane is watched while the window has focus and the pane shows in
 * the active tab. Watched panes drop their attention; others collect it. */
static bool pane_watched(App *app, const Pane *pane, bool window_focused)
{
    Tab *tab = layout_active_tab(&app->layout);

    return window_focused && pane->visible && tab && pane->session &&
           pane->session->tab_id == tab->id;
}

bool app_window_focused(const App *app)
{
    if (app->focus_override >= 0)
        return app->focus_override != 0;
    return (SDL_GetWindowFlags(app->window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

static void update_attention(App *app, Pane *pane, uint8_t reasons,
                             bool window_focused)
{
    Session *s = pane->session;
    bool watched = pane_watched(app, pane, window_focused);
    uint8_t before = s->attention.reasons;

    if (watched) {
        attention_clear(&s->attention);
        inbox_ui_pane_viewed(app, pane->id);
    } else
        attention_raise(&s->attention, reasons, &app->attention_clock);
    if (!before && s->attention.reasons)
        s->attention_raised_ms = SDL_GetTicks();
    if (s->attention.reasons != before) {
        /* The tab's title shows its panes' combined attention. */
        invalidate_lua_tab_titles(app);
        if (chrome_tab_strip_visible(app))
            app->needs_redraw = true;
    }
}

void app_raise_attention(App *app, Pane *pane, uint8_t reasons)
{
    if (pane && pane->session)
        update_attention(app, pane, reasons, app_window_focused(app));
}

uint8_t app_tab_attention(const App *app, int index)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    Pane *members[LAYOUT_MAX_PANES];
    uint8_t reasons = 0;

    if (!ws || index < 0 || index >= ws->tab_count)
        return 0;
    int count = layout_collect_tab_panes(&app->layout, ws->tabs[index], members,
                                         LAYOUT_MAX_PANES);
    for (int i = 0; i < count; i++)
        if (members[i]->session)
            reasons |= members[i]->session->attention.reasons;
    return reasons;
}

bool app_tab_running(const App *app, int index)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    Pane *members[LAYOUT_MAX_PANES];
    int n;

    if (!ws || index < 0 || index >= ws->tab_count)
        return false;
    n = layout_collect_tab_panes(&app->layout, ws->tabs[index], members, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++)
        if (members[i]->session && members[i]->session->term.command_running)
            return true;
    return false;
}

bool app_tab_progress(const App *app, int index, GhosttyTerminalProgressState *state,
                      int8_t *progress)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    Pane *members[LAYOUT_MAX_PANES];

    if (!ws || index < 0 || index >= ws->tab_count)
        return false;
    int count = layout_collect_tab_panes(&app->layout, ws->tabs[index], members,
                                         LAYOUT_MAX_PANES);
    for (int i = 0; i < count; i++) {
        const Session *s = members[i]->session;
        if (s && term_effective_progress(&s->term, state, progress))
            return true;
    }
    return false;
}

/* IP-108: whether a pane's most urgent OSC 7501 record is still blocked. */
static bool pane_still_blocked(const Pane *pane)
{
    const ProgramStatus *ps;
    int top;

    if (!pane || !pane->session)
        return false;
    ps = &pane->session->term.program_status;
    top = program_status_top(ps);
    return top >= 0 && ps->records[top].state == PROGRAM_STATUS_BLOCKED;
}

static int active_pane_index(const App *app)
{
    const Session *active = app_active_session_const(app);

    for (int i = 0; i < app->layout.pane_count; i++)
        if (app->layout.panes[i]->session == active)
            return i;
    return -1;
}

/* The layout index next_attention visits: pending attention by urgency and
 * age, else the next pane a program is still blocked on. -1 for none. */
static int next_attention_index(App *app)
{
    const Attention *items[LAYOUT_MAX_PANES];
    bool pending[LAYOUT_MAX_PANES];
    int count = app->layout.pane_count;
    int current = active_pane_index(app);
    int best;

    for (int i = 0; i < count; i++)
        items[i] = app->layout.panes[i]->session
                 ? &app->layout.panes[i]->session->attention : NULL;
    best = attention_next(items, count);
    if (best >= 0)
        return best;
    for (int i = 0; i < count; i++)
        pending[i] = pane_still_blocked(app->layout.panes[i]);
    best = attention_cycle(pending, count, current);
    return best == current ? -1 : best;
}

int app_pending_attention(App *app, AppPendingAttention *out, int cap)
{
    const Attention *items[LAYOUT_MAX_PANES];
    bool taken[LAYOUT_MAX_PANES] = { false };
    int count = app->layout.pane_count;
    int written = 0;
    uint64_t now = SDL_GetTicks();

    for (int i = 0; i < count; i++)
        items[i] = app->layout.panes[i]->session
                 ? &app->layout.panes[i]->session->attention : NULL;
    for (;;) {
        int best = attention_next(items, count);
        if (best < 0 || written >= cap)
            break;
        out[written].pane_id = app->layout.panes[best]->id;
        out[written].reason = attention_top(items[best]->reasons);
        out[written].waited_ms = now - app->layout.panes[best]->session->attention_raised_ms;
        written++;
        taken[best] = true;
        items[best] = NULL;
    }
    for (int i = 0; i < count && written < cap; i++) {
        if (taken[i] || !pane_still_blocked(app->layout.panes[i]))
            continue;
        out[written].pane_id = app->layout.panes[i]->id;
        out[written].reason = 0;
        out[written].waited_ms = 0;
        written++;
    }
    return written;
}

bool app_notify_desktop(App *app, uint32_t pane_id, const char *title,
                        const char *body)
{
    AppNotification *n;

    if (++app->notification_tag == 0)
        app->notification_tag = 1;
    n = &app->notifications[app->notification_tag % APP_NOTIFICATIONS];
    memset(n, 0, sizeof *n);
    n->tag = app->notification_tag;
    n->pane_id = pane_id;
    n->shown_ms = SDL_GetTicks();
    SDL_strlcpy(n->title, title ? title : "", sizeof n->title);
    SDL_strlcpy(n->body, body ? body : "", sizeof n->body);
    return desktop_signal_notify_tagged(true, n->title, strlen(n->title), n->body,
                                        strlen(n->body), n->tag);
}

bool app_handle_notification_click(App *app, uint32_t tag)
{
    AppNotification *n = &app->notifications[tag % APP_NOTIFICATIONS];
    Pane *pane;

    if (!tag || n->tag != tag)
        return false;
    n->clicked = true;
    pane = layout_find_pane(&app->layout, n->pane_id);
    if (!pane || !pane->session || !app_focus_tab_id(app, pane->session->tab_id))
        return false;
    app_focus_pane(app, pane->id);
    attention_clear(&pane->session->attention);
    pane->session->lua_tab_title_valid = false;
    if (SDL_GetWindowFlags(app->window) & SDL_WINDOW_MINIMIZED)
        SDL_RestoreWindow(app->window);
    SDL_RaiseWindow(app->window);
    app->needs_redraw = true;
    return true;
}

bool app_next_attention(App *app)
{
    int best = next_attention_index(app);
    if (best < 0)
        return false;
    Pane *pane = app->layout.panes[best];
    Session *s = pane->session;
    if (!app_focus_tab_id(app, s->tab_id))
        return false;
    app_focus_pane(app, pane->id);
    attention_clear(&s->attention);
    s->lua_tab_title_valid = false;
    app->needs_redraw = true;
    return true;
}
/* 1-based position of the session's tab in the active workspace, or 0. */
static int session_tab_number(const App *app, const Session *s)
{
    const Workspace *ws = layout_active_workspace(&app->layout);

    for (int i = 0; ws && i < ws->tab_count; i++)
        if (ws->tabs[i] && ws->tabs[i]->id == s->tab_id)
            return i + 1;
    return 0;
}

/* IP-101: a record just entered blocked or error while the window is not
 * focused. The text is the program's, already sanitised; the title says
 * which tab it came from, so a program cannot pass for another. */
/* "app: message" for a pane's most urgent record, with a phrase for the
 * kind when the program sent no text. False when there is no record. */
static bool program_status_summary(const Session *s, char *out, size_t cap)
{
    const ProgramStatus *ps = &s->term.program_status;
    const ProgramStatusRecord *r;
    const char *app_name;
    const char *text;
    int top = program_status_top(ps);

    if (top < 0)
        return false;
    r = &ps->records[top];
    app_name = program_status_app(ps, top);
    text = r->message[0] ? r->message : r->title[0] ? r->title
         : r->state == PROGRAM_STATUS_ERROR ? TR("failed")
         : r->kind == PROGRAM_STATUS_KIND_PERMISSION ? TR("needs your approval")
         : r->kind == PROGRAM_STATUS_KIND_QUESTION ? TR("has a question")
         : r->kind == PROGRAM_STATUS_KIND_AUTH ? TR("needs you to sign in")
         : TR("needs you");
    snprintf(out, cap, "%s%s%s", app_name, app_name[0] ? ": " : "", text);
    return true;
}

static void notify_program_status(App *app, Pane *pane)
{
    Session *s = pane->session;
    const ProgramStatus *ps = &s->term.program_status;
    const ProgramStatusRecord *r;
    char title[64];
    char body[PROGRAM_STATUS_APP_MAX + PROGRAM_STATUS_MESSAGE_MAX + 32];
    uint64_t now = SDL_GetTicks();
    int top = program_status_top(ps);

    if (!app->settings.program_status_notifications ||
        (app->mux && !app->mux_controller) || top < 0)
        return;
    r = &ps->records[top];
    if (r->state != PROGRAM_STATUS_BLOCKED && r->state != PROGRAM_STATUS_ERROR)
        return;
    if (s->status_notified_ms && now - s->status_notified_ms < 5000)
        return;
    s->status_notified_ms = now;

    snprintf(title, sizeof title, TR("termica \xC2\xB7 Tab %d"), session_tab_number(app, s));
    program_status_summary(s, body, sizeof body);
    if (!app_notify_desktop(app, pane->id, title, body))
        toast_show(TOAST_WARNING, TR("The desktop could not display the notification"));
}

/* IP-108: a background pane became blocked while the window is focused. The
 * tab dot is easy to miss (and absent with the tab bar hidden), so say where
 * it is and how to get there. */
static void route_program_status(App *app, Session *s)
{
    char summary[PROGRAM_STATUS_APP_MAX + PROGRAM_STATUS_MESSAGE_MAX + 32];
    char chord[48];
    char message[256];
    uint64_t now = SDL_GetTicks();

    if (s->status_routed_ms && now - s->status_routed_ms < 5000)
        return;
    if (!program_status_summary(s, summary, sizeof summary))
        return;
    s->status_routed_ms = now;
    if (keys_chord_for_action(&app->settings.keys, KEY_ACTION_NEXT_ATTENTION,
                              chord, sizeof chord))
        snprintf(message, sizeof message, TR("Tab %d \xC2\xB7 %s \xE2\x80\x94 %s"),
                 session_tab_number(app, s), summary, chord);
    else
        snprintf(message, sizeof message, TR("Tab %d \xC2\xB7 %s"),
                 session_tab_number(app, s), summary);
    toast_show(TOAST_WARNING, message);
}

/* IP-101: turn a pane's record changes since the last batch into attention
 * reasons, a notification, a redraw and one Lua event. False when Lua
 * closed the pane. */
bool app_take_program_status(App *app, Pane *pane, uint32_t pane_id,
                             bool window_focused, uint8_t *reasons)
{
    Session *s = pane->session;
    ProgramStatus *ps = &s->term.program_status;
    bool watched = pane_watched(app, pane, window_focused);

    /* Done and error records stay until the user looks at the pane. */
    if (watched && !s->status_watched && program_status_seen(ps))
        s->term.progress_changed = true;
    s->status_watched = watched;

    if (ps->raised) {
        uint8_t raised = ps->raised;

        ps->raised = 0;
        if (raised & (PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED) |
                      PROGRAM_STATUS_RAISED(PROGRAM_STATUS_ERROR))) {
            /* IP-203: a blocked or failed program goes in the inbox too. */
            char summary[PROGRAM_STATUS_APP_MAX + PROGRAM_STATUS_MESSAGE_MAX + 32];
            bool blocked = (raised & PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED)) != 0;
            if (!program_status_summary(s, summary, sizeof summary))
                summary[0] = '\0';
            inbox_ui_record(app, pane, blocked ? INBOX_BLOCKED : INBOX_FAILED,
                            blocked ? "Blocked" : "Failed", summary, watched);
            /* IP-306: a program that waits in its pane goes in the ledger. */
            int top = program_status_top(ps);
            if (blocked && top >= 0)
                approvals_ui_observed(app, pane, program_status_app(ps, top),
                                      ps->records[top].message);
        }
        if (raised & PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED))
            *reasons |= ATTENTION_BLOCKED;
        if (raised & PROGRAM_STATUS_RAISED(PROGRAM_STATUS_ERROR))
            *reasons |= ATTENTION_FAILED;
        if (raised & PROGRAM_STATUS_RAISED(PROGRAM_STATUS_DONE))
            *reasons |= ATTENTION_DONE;
        if (!window_focused &&
            (raised & (PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED) |
                       PROGRAM_STATUS_RAISED(PROGRAM_STATUS_ERROR))))
            notify_program_status(app, pane);
        else if (window_focused && !watched &&
                 (raised & PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED)))
            route_program_status(app, s);
    }
    if (ps->changed) {
        ps->changed = false;
        s->lua_tab_title_valid = false;
        app->needs_redraw = true;
        lua_engine_emit_program_status_changed(app->lua, app, s);
        if (!layout_find_pane(&app->layout, pane_id))
            return false;
    }
    return true;
}

static bool sync_session_and_git(App *app)
{
    Session *active;
    GitStatus result;
    bool more_output = false;
    uint32_t ids[LAYOUT_MAX_PANES];
    int count = app->layout.pane_count;
    for (int i = 0; i < count; i++)
        ids[i] = app->layout.panes[i]->id;
    bool window_focused = app_window_focused(app);
    Session *active_before = app_active_session(app);
    for (int i = 0; i < count; i++) {
        Pane *pane = layout_find_pane(&app->layout, ids[i]);
        if (!pane)
            continue;
        Session *s = pane->session;
        bool exited_now = false;
        bool more = false;
        bool prev_running = s->term.command_running;
        uint8_t reasons = 0;

        Tab *tab = layout_active_tab(&app->layout);
        if (session_pump(s, &exited_now, &more) && tab && s->tab_id == tab->id && pane->visible)
            app->needs_redraw = true;
        more_output = more_output || more;
        if (s->serial_changed) {
            /* Panels show the connection state. */
            s->serial_changed = false;
            ui_layout_mark_dirty(app->ui_layout, NULL);
            app->needs_redraw = true;
        }
        if (s->term.title_changed || s->term.pwd_changed ||
            prev_running != s->term.command_running) {
            s->lua_tab_title_valid = false;
            if (chrome_tab_strip_visible(app) &&
                lua_engine_has_hook(app->lua, LUA_HOOK_FORMAT_TAB_TITLE))
                app->needs_redraw = true;
        }
        {
            TermNotification notification;
            while (term_take_notification(&s->term, &notification)) {
                reasons |= ATTENTION_NOTIFICATION;
                /* IP-203: kept in the inbox whatever the desktop policy;
                 * it never leaves the window. */
                inbox_ui_record(app, pane, INBOX_NOTIFICATION, notification.title,
                                notification.body, pane_watched(app, pane, window_focused));
                bool allowed = (!app->mux || app->mux_controller) && notification_allowed(app, &notification);
                if (allowed && !app_notify_desktop(app, ids[i], notification.title,
                                                   notification.body))
                    toast_show(TOAST_WARNING, TR("The desktop could not display the notification"));
            }
        }
        {
            TermUserVar uv;
            while (term_take_user_var_event(&s->term, &uv)) {
                s->lua_tab_title_valid = false;
                if (app->lua_render)
                    lua_render_invalidate(app->lua_render);
                app->needs_redraw = true;
                lua_engine_emit_user_var_changed(app->lua, app, s,
                                                 uv.key, uv.value);
                lua_engine_mark_statusbar_dirty(app->lua);
                if (!layout_find_pane(&app->layout, ids[i]))
                    break;
            }
        }

        if (!layout_find_pane(&app->layout, ids[i]))
            continue;
        if (s->term.command_end_count != s->seen_command_ends) {
            s->seen_command_ends = s->term.command_end_count;
            reasons |= attention_for_command_end(s->term.last_command_known,
                                                 s->term.last_exit_code);
        }
        if (s->term.blocks.finished != s->seen_block_finishes) {
            /* D and the next prompt usually arrive together, so the newest
             * block is often a fresh prompt: report every block that has
             * finished since the last report, oldest first. */
            TermBlocks *tb = &s->term.blocks;
            uint64_t from = s->reported_block_id;

            s->seen_block_finishes = tb->finished;
            for (int k = tb->count - 1; k >= 0; k--) {
                const Block *block = blocks_newest(tb, k);

                if (block->id <= from || block->state != BLOCK_DONE)
                    continue;
                s->reported_block_id = block->id;
                lua_engine_emit_command_finished(app->lua, app, s, block);
                if (!layout_find_pane(&app->layout, ids[i]))
                    break;
            }
            app->needs_redraw = true;
        }
        /* IP-306: a command termica typed for an agent gets its block. */
        if (layout_find_pane(&app->layout, ids[i]))
            approvals_ui_pane_output(app, layout_find_pane(&app->layout, ids[i]));
        if (s->term.bell_rang) {
            if (s != active_before) {
                /* Consumed now: flashing later, when the pane is next
                 * focused, would point at nothing. */
                s->term.bell_rang = false;
                reasons |= ATTENTION_BELL;
            } else if (!window_focused) {
                reasons |= ATTENTION_BELL;
            }
        }
        if (!app_take_program_status(app, layout_find_pane(&app->layout, ids[i]), ids[i],
                                     window_focused, &reasons))
            continue;
        {
            GhosttyTerminalProgressState shown = GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE;
            int8_t value = -1;

            (void)term_effective_progress(&s->term, &shown, &value);
            if (shown != s->shown_progress_state || value != s->shown_progress) {
                if (shown == GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR &&
                    s->shown_progress_state != GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR)
                    reasons |= ATTENTION_FAILED;
                s->shown_progress_state = shown;
                s->shown_progress = value;
                if (chrome_tab_strip_visible(app))
                    app->needs_redraw = true;
            }
        }
        update_attention(app, layout_find_pane(&app->layout, ids[i]), reasons,
                         window_focused);
        if (s->term.title_changed) {
            s->term.title_changed = false;
            if (chrome_tab_strip_visible(app))
                app->needs_redraw = true;
            if (s == app_active_session(app))
                SDL_SetWindowTitle(app->window, APP_TITLE);
        }

        if (exited_now)
            close_pane(app, ids[i]);
    }
    /* A budget-limited drain leaves the PTY wake coalesced until its ring
     * empties. Queue one further turn instead of waiting for a timer; input
     * and rendering still run between bounded batches. */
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
        GhosttyTerminalProgressState state = GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE;
        int8_t value = -1;

        (void)term_effective_progress(&active->term, &state, &value);
        desktop_signal_progress(hwnd, (int)state, (int)value);
        active->term.progress_changed = false;
    }

    /* Handle BEL (0x07) according to [terminal] bell. */
    if (active->term.bell_rang) {
        active->term.bell_rang = false;
        if (app->settings.bell == SETTINGS_BELL_VISUAL) {
            app->bell_flash_until_ms = SDL_GetTicks() + 120;
            app->needs_redraw = true;
        } else if (app->settings.bell == SETTINGS_BELL_TASKBAR &&
                   !app_window_focused(app)) {
            window_flash_taskbar(app->window);
        }
    }

    /* Keep invalidations pending until the throttle permits a request. The
     * statusbar timer revisits this even when the shell produces no output. */
    if (active->term.pwd_changed) {
        active->term.pwd_changed = false;
        app->git_have = false;
        app->git_refresh_pending = true;
        app->needs_redraw = true;
        lua_engine_mark_statusbar_dirty(app->lua);
        lua_engine_emit_pane_cwd_changed(app->lua, app, active,
                                         term_pwd(&active->term));
        palette_ui_note_directory(app, term_pwd(&active->term));
        project_ui_directory(app, active, term_pwd(&active->term));
    }
    if (app->command_was_running && !active->term.command_running) {
        app->git_refresh_pending = true;
        lua_engine_mark_statusbar_dirty(app->lua);
    }
    app->command_was_running = active->term.command_running;

    /* Drain obsolete results before submitting the next request. */
    if (git_poll(app->git, &result) && !app->git_refresh_pending) {
        app->git_status = result;
        app->git_have = true;
        app->needs_redraw = true;
    }
    if (app->git_refresh_pending) {
        uint64_t now = SDL_GetTicks();
        if (now - app->last_git_request_ms >= GIT_REFRESH_MS) {
            git_request(app->git, term_pwd(&active->term));
            app->last_git_request_ms = now;
            app->git_refresh_pending = false;
        }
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
    bool restore_on_start = false;
    bool fresh = false;        /* --fresh: no autosave restore or attach */
    bool auto_attach = false;
    const char *attach_name = NULL;
    ConfigWatch *watch = NULL;
    bool size_override = false;
    float point_size = 0.0f;   /* 0 means "whatever the settings say" */
    int exit_code = 1;
    int index;
    int diagnostic_test;
    const char *diagnostics_option;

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

    if (argc > 1 && strcmp(argv[1], "ctl") == 0)
        return ipc_cli_main(argc, argv);

    if (argc > 1 && strcmp(argv[1], "themes") == 0)
        return theme_cli_main(argc, argv);
    if (argc > 1 && strcmp(argv[1], "doctor") == 0)
        return doctor_cli_main(argc, argv);
    if (argc > 1 && strcmp(argv[1], "update") == 0)   /* IP-305 */
        return update_cli_main(argc, argv);
    if (argc > 1 && strcmp(argv[1], "plugin") == 0)   /* IP-303 */
        return plugin_cli_main(argc, argv);
    if (argc > 1 && strcmp(argv[1], "mux") == 0) {
        const char *command = argc > 2 ? argv[2] : "";
        const char *name = argc > 3 ? argv[3] : "default";
        bool over_ssh = false;                       /* IP-304 */
        for (int i = 3; i < argc; i++)
            over_ssh |= strcmp(argv[i], "--ssh") == 0;
        if (strcmp(command, "proxy") == 0)
            return ssh_mux_proxy_main(name);
        if (strcmp(command, "relay") == 0)
            return ssh_mux_relay_main(argc, argv);
        if (over_ssh && strcmp(command, "ls") == 0)
            return ssh_mux_ls(argv[0], argc, argv);
        if (strcmp(command, "attach") != 0)
            return run_mux_cli(argv[0], command, name);
        if (over_ssh) {
            static char relay_name[64];
            int rc = ssh_mux_attach_prepare(argv[0], argc, argv, relay_name, sizeof relay_name);
            if (rc)
                return rc;
            name = relay_name;
        }
        attach_name = name;
    }

    diagnostics_option = getenv("TERMICA_DIAGNOSTICS");
    if (!diagnostics_init(!diagnostics_option || strcmp(diagnostics_option, "0") != 0))
        fprintf(stderr, "Could not initialize crash diagnostics\n");

    char startup_lua_err[256] = "";
    memset(&app, 0, sizeof app);
    app.last_input_ms = SDL_GetTicks();
    app.focus_override = -1;
    layout_init(&app.layout);
    app.ui_layout = ui_layout_create();
    app.fs_worker = fs_worker_create(APP_EVENT_FS);
    app.layout_ready = true;
    app.running = true;
    app.cursor_lit = true;
    cursor_fx_init(&app.cursor_fx);
    app.last_time_second = -1;
    /* Read before the config: a light/dark theme pair is resolved while it
     * is parsed, and this is what later appearance changes compare to. */
    app.appearance_light = appearance_system_is_light();
    (void)settings_load_lua(&app.lua_base_settings, &app.lua,
                            startup_lua_err, sizeof startup_lua_err);
    lua_ui_sync_after_reload(&app);
    ui_overrides_load(&app.ui_overrides);
    app.settings = app.lua_base_settings;
    ui_overrides_apply(&app.ui_overrides, &app.settings);
    a11y_app_apply(&app, &app.settings);   /* IP-301 */
    /* IP-302: before any chrome string, dialog or toast. */
    i18n_set_language(app.settings.language);
    statusbar_load(&app.base_statusbar);
    top_bar_load(&app.base_top_bar);
    (void)compose_effective_bar(&app, false, nullptr, nullptr, 0);
    (void)compose_effective_bar(&app, true, nullptr, nullptr, 0);

    /* Command-line arguments win over the file: the file is what the app
     * remembers, the arguments are what the user asked for this once. */
    app.session_name = "default";
    for (index = attach_name ? SDL_min(argc, 4) : 1; index < argc; index++) {
        float size;

        if (strcmp(argv[index], "--ipc") == 0) {
            app.settings.ipc = true;
        } else if (strcmp(argv[index], "--fresh") == 0) {
            fresh = true;
        } else if (strcmp(argv[index], "--session") == 0 ||
                   strcmp(argv[index], "--restore-session") == 0) {
            restore_on_start = strcmp(argv[index], "--restore-session") == 0;
            if (++index == argc) {
                fprintf(stderr, "Missing session name\n");
                goto cleanup;
            }
            app.session_name = argv[index];
        } else if (is_point_size(argv[index], &size)) {
            point_size = size;
            size_override = true;
        } else if (!requested_font) {
            requested_font = argv[index];
        }
    }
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
    desktop_signal_set_click_event(SDL_EVENT_USER, APP_EVENT_NOTIFY_CLICK);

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

    if (!open_grid_font(&app, &app.settings, &app.glyphs, point_size,
                        app.display_scale)) {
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

    {
        int corner_px = geometry_corner_radius_pt(app.settings.corner_radius,
                                                  app.display_scale);
        if (!panel_init_radius(&app.panel, app.renderer, app.display_scale,
                               corner_px)) {
            fprintf(stderr, "panel_init: %s\n", SDL_GetError());
            diagnostics_log("startup.panel_failed", 0);
            goto cleanup;
        }
        if (!glass_init_radius(&app.glass, app.renderer, app.display_scale,
                               corner_px)) {
            fprintf(stderr, "glass_init: %s\n", SDL_GetError());
            diagnostics_log("startup.glass_failed", 0);
            goto cleanup;
        }
    }
    glass_sync_window_rect(&app.glass, app.window);

    open_statusbar_font(&app, font_path);
    statusbar_identity(app.statusbar_user, sizeof app.statusbar_user,
                        app.statusbar_hostname, sizeof app.statusbar_hostname);

    /* Keep the material that is really in effect: Mica may be unavailable
     * on an older Windows, and the window falls back to the panel. */
    app.backdrop = window_sync_chrome(app.window, app.backdrop,
                                      app.decoration,
                                      chrome_corner_radius(&app));
    glass_set_wake_event(&app.glass, APP_EVENT_GLASS);
    if (app.backdrop != WINDOW_BACKDROP_PANEL)
        glass_request_capture(&app.glass, app.window,
                              app_want_behind_backdrop(&app));

    /* The status bar's git status comes from a background worker. */
    git_init(&app.git);
    app.busy_frame_count =
        statusbar_busy_frames(app.busy_frames, STATUSBAR_MAX_FRAMES);
    sync_cava(&app);
    app.resource_startup_directory = SDL_GetCurrentDirectory();
    approvals_ui_init(&app);
    a11y_app_init(&app);
    sync_ipc(&app);
    sync_copilot_poll(&app);

    /* Open the initial tab (measures the grid, spawns the shell, requests
     * initial git status). */
    /* IP-204: a plain launch attaches to terminal.attach when it is running. */
    if (!attach_name && !restore_on_start && !fresh) {
        attach_name = autosave_launch_attach(&app);
        auto_attach = attach_name != NULL;
    }
    if (attach_name) {
        char error[256] = "";
        fit_grid(&app);
        app.mux = mux_client_connect(attach_name, (uint16_t)SDL_min(512, app.columns),
                                     (uint16_t)SDL_min(512, app.rows), on_mux_event, NULL,
                                     error, sizeof error);
        if (!app.mux && auto_attach) {
            fprintf(stderr, "%s\n", error);
            toast_show(TOAST_WARNING, TR("Could not attach to the mux session; opened a new window"));
            attach_name = NULL;
        } else if (!app.mux) {
            fprintf(stderr, "%s\n", error);
            goto cleanup;
        }
        if (app.mux)
            SDL_strlcpy(app.mux_name, attach_name, sizeof app.mux_name);
        app.autosave.attached = app.mux && auto_attach;
    }
    if (restore_on_start && !app_restore_session(&app, app.session_name)) {
        fprintf(stderr, "Could not restore session '%s'\n", app.session_name);
        goto cleanup;
    }
    /* IP-204: or restores the autosaved layout. */
    bool autosaved = !attach_name && !restore_on_start && !fresh && autosave_restore(&app);
    if (!attach_name && !restore_on_start && !autosaved &&
        (!layout_add_workspace(&app.layout, "main") || !app_new_tab(&app))) {
        fprintf(stderr, "libghostty-vt setup failed\n");
        goto cleanup;
    }
    chrome_statusbar_tick(&app);
    watch = config_watch_start();
    if (!watch)
        toast_show(TOAST_WARNING, TR("Configuration watcher could not start"));
    else
        sync_watch_extra_paths(watch, &app);
    if (startup_lua_err[0])
        toast_show(TOAST_ERROR, startup_lua_err);

    app.blink_timer = SDL_AddTimer(500, on_blink_timer, &app);
    app.statusbar_timer = SDL_AddTimer(STATUSBAR_TIMER_MS, on_statusbar_timer,
                                       &app);

    uint64_t redraw_since_ms = 0;
    int wait_ms = -1;

    while (app.running) {
        SDL_Event event;

        console_flush();   /* messages go out whole, once per pass */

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

        poll_mux(&app);
        if (app.mux && !app.mux_ready)
            continue;
        (void)sync_session_and_git(&app);
        project_ui_tick(&app);
        autosave_tick(&app);
        recording_tick(&app);
        ipc_pump(app.ipc, &app);
        {
            unsigned changes = config_watch_take(watch);
            if (lua_engine_take_reload_request(app.lua))
                changes |= CONFIG_WATCH_SETTINGS;
            if (changes & (CONFIG_WATCH_STATUSBAR | CONFIG_WATCH_TOP_BAR)) {
                reload_files(&app, watch,
                             changes & (CONFIG_WATCH_STATUSBAR | CONFIG_WATCH_TOP_BAR),
                             requested_font, size_override);
            }
            if (changes & CONFIG_WATCH_SETTINGS) {
                app.pending_config_changes |= CONFIG_WATCH_SETTINGS;
                app.config_debounce_until_ms = SDL_GetTicks() + 50;
            }
            if (app.pending_config_changes &&
                SDL_GetTicks() >= app.config_debounce_until_ms) {
                unsigned pending = app.pending_config_changes;
                app.pending_config_changes = 0;
                app.config_debounce_until_ms = 0;
                reload_files(&app, watch, pending, requested_font, size_override);
            }
        }
        if (toast_tick())
            app.needs_redraw = true;
        a11y_app_tick(&app);
        if (lua_engine_statusbar_is_dirty(app.lua) &&
            lua_engine_tick_statusbar(app.lua, &app,
                                      &app.statusbar, !app.zen_mode && app.settings.statusbar,
                                      &app.top_bar, !app.zen_mode && app.settings.top_bar))
            app.needs_redraw = true;
        if (ui_layout_needs_frame(app.ui_layout))
            app.needs_redraw = true;

        /* Coalesce micro-bursts (e.g. ConPTY passthrough splitting a single
         * keystroke into DECTCEM hide -> move -> text -> DECTCEM show) and
         * pace presents to the display refresh cadence so DWM's sequential
         * swapchain does not build up a multi-frame backlog. */
        wait_ms = -1;
        if (app.pending_config_changes) {
            uint64_t now = SDL_GetTicks();
            wait_ms = app.config_debounce_until_ms > now
                ? (int)(app.config_debounce_until_ms - now) : 1;
            if (wait_ms < 1)
                wait_ms = 1;
        }
        if (app.settings.cursor_fx && app.cursor_wake_ms > 0) {
            uint64_t now = SDL_GetTicks();
            if (now >= app.cursor_wake_ms) {
                app.cursor_wake_ms = 0;
                app.needs_redraw = true;
            } else {
                int wake_wait = (int)(app.cursor_wake_ms - now);
                if (wake_wait < 1)
                    wake_wait = 1;
                if (wait_ms < 0 || wake_wait < wait_ms)
                    wait_ms = wake_wait;
            }
        }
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
                int frame_wait = (int)defer_ms;
                if (frame_wait < 1)
                    frame_wait = 1;
                if (wait_ms < 0 || frame_wait < wait_ms)
                    wait_ms = frame_wait;
            } else {
                app.needs_redraw = false;
                prepare_grid(&app, false);
                if (!app.running)
                    break;
                /* A build callback can request another grid change. Don't
                 * paint until the panel viewport and terminal fit agree. */
                if (ui_layout_has_pending_pty_refit(app.ui_layout)) {
                    if (wait_ms < 0 || min_frame_ms < (uint64_t)wait_ms)
                        wait_ms = (int)min_frame_ms;
                    continue;
                }
                render_frame(&app);
                app.last_render_ms = SDL_GetTicks();
                redraw_since_ms = 0;
                if ((app.needs_redraw || ui_layout_needs_frame(app.ui_layout)) &&
                    (wait_ms < 0 || min_frame_ms < (uint64_t)wait_ms))
                    wait_ms = (int)min_frame_ms;
                if (!app.needs_redraw && app.settings.cursor_fx &&
                    app.cursor_wake_ms > 0) {
                    uint64_t next_now = SDL_GetTicks();
                    int wake_wait = app.cursor_wake_ms > next_now
                        ? (int)(app.cursor_wake_ms - next_now) : 1;
                    if (wake_wait < 1)
                        wake_wait = 1;
                    if (wait_ms < 0 || wake_wait < wait_ms)
                        wait_ms = wake_wait;
                }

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
                if (app.lua_anim_timer) {
                    SDL_RemoveTimer(app.lua_anim_timer);
                    app.lua_anim_timer = 0;
                }
                if (app.lua_next_redraw_ms) {
                    uint64_t next_now = SDL_GetTicks();
                    Uint32 delay = app.lua_next_redraw_ms > next_now
                        ? (Uint32)(app.lua_next_redraw_ms - next_now) : 1;

                    if (delay < 16)
                        delay = 16;
                    app.lua_anim_timer = SDL_AddTimer(delay, on_lua_anim_timer, &app);
                }
            }
        } else {
            redraw_since_ms = 0;
        }
    }
    exit_code = app.mux_failed ? 1 : 0;
    autosave_exit(&app);

cleanup:
    /* UI edits are saved when made; closing never rewrites configuration. */
    config_watch_stop(watch);
    ipc_stop(app.ipc);
    app.ipc = NULL;
    /* Pending requests are cancelled and the ledger written out. */
    approvals_ui_shutdown(&app);
    a11y_app_shutdown(&app);
    mux_client_detach(app.mux);
    app.mux = NULL;
    copilot_poll_stop(app.copilot_poll);
    app.copilot_poll = NULL;
    if (app.statusbar_timer)
        SDL_RemoveTimer(app.statusbar_timer);
    if (app.blink_timer)
        SDL_RemoveTimer(app.blink_timer);
    if (app.autoscroll_timer)
        SDL_RemoveTimer(app.autoscroll_timer);
    if (app.image_timer)
        SDL_RemoveTimer(app.image_timer);
    if (app.lua_anim_timer)
        SDL_RemoveTimer(app.lua_anim_timer);
    if (app.cursor)
        SDL_DestroyCursor(app.cursor);
    lua_ui_detach(&app);
    fs_worker_destroy(app.fs_worker);
    app.fs_worker = NULL;
    lua_render_free(app.lua_render);
    lua_engine_destroy(app.lua);
    ui_layout_destroy(app.ui_layout);
    app.ui_layout = NULL;
    git_close(app.git);
    cava_close(app.statusbar_runtime.cava);
    cava_close(app.top_bar_runtime.cava);
    resources_close(app.statusbar_runtime.resources);
    resources_close(app.top_bar_runtime.resources);
    SDL_free(app.resource_startup_directory);
    project_ui_free(&app);
    tab_ui_free(&app);
    autosave_free(&app);
    recording_free(&app);
    if (app.snapshot)
        SDL_DestroySurface(app.snapshot);
    layout_free(&app.layout, release_pane, NULL);
    closed_tabs_clear(&app.closed_tabs);
    drop_reset(&app.drop);
    chrome_statusbar_images_invalidate(&app);
    render_free(&app);
    cursor_fx_free(&app.cursor_fx);
    images_free(&app.images);
    glass_free(&app.glass);
    panel_free(&app.panel);
    glyphs_close(&app.glyphs);
    glyphs_close(&app.statusbar_glyphs);
    glyphs_close(&app.top_bar_glyphs);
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
