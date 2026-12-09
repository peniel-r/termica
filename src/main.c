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
#include "ipc.h"
#include "copilot_poll.h"
#include "toast.h"
#include "console.h"
#include "embed.h"
#include "geometry.h"
#include "font_lookup.h"
#include "input.h"
#include "image.h"
#include "lua_engine.h"
#include "theme.h"
#include "theme_gogh.h"
#include "lua_render.h"
#include "render.h"
#include "ui_settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Grid layout and pty/timer wake callbacks                                   */
/* ------------------------------------------------------------------------- */

/* Fit the grid to the window: below the drag strip, above the status line,
 * inside the side padding. Resizes the terminal when the grid changed. */
static void fit_grid(App *app)
{
    int pixel_width;
    int pixel_height;
    int padding;
    int columns;
    int rows;
    int grid_right;
    int grid_bottom;
    int i;

    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    padding = chrome_padding(app);
    app->grid_left = padding;
    app->grid_top = chrome_top(app);

    columns = (pixel_width - 2 * padding) / app->glyphs.cell_width;
    rows = (pixel_height - app->grid_top - padding -
            chrome_statusbar_bottom_height(app)) /
           app->glyphs.cell_height;
    if (columns < 1)
        columns = 1;
    if (rows < 1)
        rows = 1;

    if (columns != app->columns || rows != app->rows) {
        app->columns = columns;
        app->rows = rows;
        for (i = 0; i < app->session_count; i++) {
            session_resize(app->sessions[i], (uint16_t)columns, (uint16_t)rows,
                           (uint32_t)app->glyphs.cell_width,
                           (uint32_t)app->glyphs.cell_height);
        }
    }
    /* The window region, Liquid Glass screen coordinates and clickable tab
     * region follow the window size. */
    window_sync_chrome(app->window, app->backdrop, app->decoration,
                       chrome_corner_radius(app));
    if (app->backdrop != WINDOW_BACKDROP_PANEL)
        glass_sync_window_rect(&app->glass, app->window);
    chrome_sync_tab_hit_region(app);

    grid_right = app->grid_left + app->columns * app->glyphs.cell_width;
    grid_bottom = app->grid_top + app->rows * app->glyphs.cell_height;
    for (i = 0; i < app->session_count; i++) {
        session_update_geometry(app->sessions[i], (uint32_t)pixel_width,
                                (uint32_t)pixel_height,
                                (uint32_t)app->grid_left,
                                (uint32_t)app->grid_top, (uint32_t)grid_right,
                                (uint32_t)grid_bottom);
    }
    app->needs_redraw = true;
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
    for (int i = 0; i < app->session_count; i++) {
        if (app->sessions[i])
            app->sessions[i]->lua_tab_title_valid = false;
    }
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

int app_find_tab_by_id(const App *app, uint64_t tab_id)
{
    if (!app || tab_id == 0)
        return -1;
    for (int i = 0; i < app->session_count; i++) {
        if (app->sessions[i] && app->sessions[i]->tab_id == tab_id)
            return i;
    }
    return -1;
}

bool app_new_tab_ex(App *app, const SessionSpawnOptions *opts, bool activate,
                    uint64_t *out_tab_id)
{
    Session *s;
    SessionSpawnOptions effective = { 0 };
    uint16_t cols = (uint16_t)(app->columns > 0 ? app->columns : 80);
    uint16_t rows = (uint16_t)(app->rows > 0 ? app->rows : 24);

    if (out_tab_id)
        *out_tab_id = 0;
    if (app->session_count >= APP_MAX_TABS) {
        toast_show(TOAST_WARNING, "Maximum number of tabs reached");
        return false;
    }
    s = (Session *)calloc(1, sizeof *s);
    if (!s)
        return false;
    if (!session_init(s, cols, rows, input_handle_clipboard_write, app)) {
        free(s);
        return false;
    }
    s->tab_id = ++app->next_tab_id;
    term_set_clipboard_read(&s->term, clipboard_handle_read, app);
    term_set_scrollback_lines(&s->term, (size_t)app->settings.scrollback_lines);
    s->term.progress_changed = true;
    term_set_colors(&s->term, &app->settings.colors);
    if (app->glyphs.cell_width > 0 && app->glyphs.cell_height > 0) {
        term_resize(&s->term, cols, rows, (uint32_t)app->glyphs.cell_width,
                    (uint32_t)app->glyphs.cell_height);
    }

    input_autoscroll_start(app, 0);
    app->sessions[app->session_count] = s;
    if (activate || app->session_count == 0)
        app->active_session = app->session_count;
    app->session_count++;
    render_invalidate(app);

    /* Refit first if the tab strip just appeared, so the new shell spawns at
     * the exact post-strip grid dimensions. */
    fit_grid(app);
    if (opts)
        effective = *opts;
    if (!effective.ipc_path && app->ipc)
        effective.ipc_path = ipc_path(app->ipc);
    session_spawn_shell_ex(s, &app->settings, &effective,
                           (uint16_t)app->columns, (uint16_t)app->rows,
                           on_pty_output, app);
    invalidate_lua_tab_titles(app);
    refresh_git_for_active(app);
    app->needs_redraw = true;
    if (out_tab_id)
        *out_tab_id = s->tab_id;
    return true;
}

bool app_new_tab(App *app)
{
    return app_new_tab_ex(app, NULL, true, NULL);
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
        toast_show(TOAST_WARNING, err[0] ? err : "Could not start local IPC server");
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
        toast_show(TOAST_WARNING, "Could not start Copilot usage poller");
}

void app_close_tab(App *app, int index)
{
    int i;

    if (index < 0 || index >= app->session_count)
        return;
    render_invalidate(app);
    input_autoscroll_start(app, 0);
    session_free(app->sessions[index]);
    free(app->sessions[index]);
    for (i = index; i + 1 < app->session_count; i++)
        app->sessions[i] = app->sessions[i + 1];
    app->session_count--;
    app->sessions[app->session_count] = NULL;
    app->tab_hover = -1;
    app->tab_new_hover = false;

    if (app->session_count == 0) {
        app->active_session = 0;
        app->running = false;
        return;
    }
    if (app->active_session >= app->session_count)
        app->active_session = app->session_count - 1;
    else if (index < app->active_session)
        app->active_session--;
    app->sessions[app->active_session]->term.progress_changed = true;

    invalidate_lua_tab_titles(app);
    fit_grid(app);
    refresh_git_for_active(app);
    app->needs_redraw = true;
}

void app_switch_tab(App *app, int index)
{
    if (app->session_count <= 0)
        return;
    if (index < 0)
        index = 0;
    if (index >= app->session_count)
        index = app->session_count - 1;
    if (index == app->active_session)
        return;
    input_autoscroll_start(app, 0);
    app->active_session = index;
    render_invalidate(app);
    app->sessions[index]->term.progress_changed = true;
    app->command_was_running = app->sessions[index]->term.command_running;
    invalidate_lua_tab_titles(app);
    refresh_git_for_active(app);
    app->needs_redraw = true;
}

void app_next_tab(App *app, int delta)
{
    int next;

    if (app->session_count <= 1)
        return;
    next = (app->active_session + delta) % app->session_count;
    if (next < 0)
        next += app->session_count;
    app_switch_tab(app, next);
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

bool app_apply_theme(App *app, const char *name, char *error, size_t error_cap)
{
    ColorScheme next_colors = {};
    ThemeMeta meta = {};
    int i;

    if (!app || !name || !name[0])
        return false;
    if (!theme_load(name, &next_colors, &meta, error, error_cap))
        return false;

    app->settings.colors = next_colors;
    for (i = 0; i < app->session_count; i++)
        term_set_colors(&app->sessions[i]->term, &app->settings.colors);
    render_invalidate(app);
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    ui_settings_save(app, "theme");
    app->needs_redraw = true;
    return true;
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
        snprintf(msg, sizeof msg, "Theme: %s", label);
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
        return;
    }
    max_level = statusbar_cava_glyph_count(sb) - 1;
    if (runtime->cava && runtime->cava_bars == m->bars &&
        runtime->cava_framerate == m->framerate &&
        runtime->cava_max_level == max_level &&
        strcmp(runtime->cava_path, m->cava_path) == 0)
        return;

    cava_close(runtime->cava);
    runtime->cava_bars = m->bars;
    runtime->cava_framerate = m->framerate;
    runtime->cava_max_level = max_level;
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
        toast_show(TOAST_WARNING, "Unable to change Zen mode decoration");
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
    char error[256] = "Configuration reload failed";
    unsigned reload_bar_fonts = 0;
    bool refit = false;

    if (changes & CONFIG_WATCH_SETTINGS) {
        Settings next_base = {};
        LuaEngine *next_lua = nullptr;

        if (!settings_evaluate_lua(&next_base, &next_lua, error, sizeof error)) {
            toast_show(TOAST_ERROR, error);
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
                font_ok = open_grid_font(app, &next_glyphs, next_size,
                                         app->display_scale);
            }
            if (!font_ok) {
                lua_engine_destroy(next_lua);
                SDL_strlcpy(app->font_path, old_path, sizeof app->font_path);
                toast_show(TOAST_ERROR, "Configuration reload: unable to open font");
            } else {
                int i;
                bool warned = false;

                app->settings = next;
                app->lua_base_settings = next_base;
                app->ui_overrides = next_ov;
                if (ov_changed)
                    (void)ui_overrides_save(&app->ui_overrides);
                lua_engine_destroy(app->lua);
                app->lua = next_lua;
                sync_watch_extra_paths(watch, app);
                if (app->lua_render)
                    lua_render_invalidate(app->lua_render);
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
                    for (i = 0; i < app->session_count; i++)
                        term_set_colors(&app->sessions[i]->term, &next.colors);
                }
                if (diff & SETTINGS_DIFF_TERMINAL) {
                    if (next.cursor_shape != old.cursor_shape)
                        render_invalidate(app);
                    for (i = 0; i < app->session_count; i++)
                        term_set_scrollback_lines(&app->sessions[i]->term,
                                                  (size_t)next.scrollback_lines);
                    sync_ipc(app);
                    sync_copilot_poll(app);
                }
                if (diff & SETTINGS_DIFF_WINDOW) {
                    WindowDecoration decoration = (WindowDecoration)next.decoration;
                    if (app->zen_mode && decoration == WINDOW_DECORATION_NATIVE)
                        decoration = WINDOW_DECORATION_ROUNDED;
                    bool title_bar = !app->zen_mode && next.title_bar &&
                                     decoration != WINDOW_DECORATION_NATIVE;
                    if ((decoration != app->decoration || title_bar != app->title_bar) &&
                        !window_set_decoration(app->window, decoration, title_bar)) {
                        toast_show(TOAST_WARNING, "Configuration reload: unable to change window frame");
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
                if (!warned)
                    toast_show(TOAST_INFO, "Configuration reloaded");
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
            toast_show(TOAST_ERROR, error);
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
            toast_show(TOAST_ERROR, error);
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
        if (app->backdrop != WINDOW_BACKDROP_PANEL)
            glass_sync_window_rect(&app->glass, app->window);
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
    case SDL_EVENT_RENDER_TARGETS_RESET:
        chrome_statusbar_images_invalidate(app);
        render_invalidate(app);
        glass_invalidate(&app->glass);
        lua_render_invalidate(app->lua_render);
        app->needs_redraw = true;
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
        chrome_statusbar_images_invalidate(app);
        render_free(app);
        lua_render_invalidate_textures(app->lua_render);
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
            else
                glass_sync_window_rect(&app->glass, app->window);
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

static bool sync_session_and_git(App *app)
{
    Session *active;
    GitStatus result;
    bool more_output = false;
    int i;

    /* Drain every session's output so background tabs never stall their pty
     * ring buffers, and close any tab whose shell has exited. */
    for (i = 0; i < app->session_count; ) {
        Session *s = app->sessions[i];
        bool exited_now = false;
        bool more = false;
        bool prev_running = s->term.command_running;

        if (session_pump(s, &exited_now, &more) && i == app->active_session)
            app->needs_redraw = true;
        more_output = more_output || more;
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
                bool allowed = notification_allowed(app, &notification);
                if (allowed && !desktop_signal_notify(true, notification.title,
                        strlen(notification.title), notification.body,
                        strlen(notification.body)))
                    toast_show(TOAST_WARNING, "The desktop could not display the notification");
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
            }
        }

        if (s->term.title_changed) {
            s->term.title_changed = false;
            if (chrome_tab_strip_visible(app))
                app->needs_redraw = true;
            if (i == app->active_session)
                SDL_SetWindowTitle(app->window, APP_TITLE);
        }

        if (exited_now) {
            app_close_tab(app, i);
            continue;
        }
        i++;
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

    /* Keep invalidations pending until the throttle permits a request. The
     * statusbar timer revisits this even when the shell produces no output. */
    if (active->term.pwd_changed) {
        active->term.pwd_changed = false;
        app->git_have = false;
        app->git_refresh_pending = true;
        app->needs_redraw = true;
        lua_engine_mark_statusbar_dirty(app->lua);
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

    diagnostics_option = getenv("TERMICA_DIAGNOSTICS");
    if (!diagnostics_init(!diagnostics_option || strcmp(diagnostics_option, "0") != 0))
        fprintf(stderr, "Could not initialize crash diagnostics\n");

    char startup_lua_err[256] = "";
    memset(&app, 0, sizeof app);
    app.running = true;
    app.cursor_lit = true;
    app.last_time_second = -1;
    (void)settings_load_lua(&app.lua_base_settings, &app.lua,
                            startup_lua_err, sizeof startup_lua_err);
    ui_overrides_load(&app.ui_overrides);
    app.settings = app.lua_base_settings;
    ui_overrides_apply(&app.ui_overrides, &app.settings);
    statusbar_load(&app.base_statusbar);
    top_bar_load(&app.base_top_bar);
    (void)compose_effective_bar(&app, false, nullptr, nullptr, 0);
    (void)compose_effective_bar(&app, true, nullptr, nullptr, 0);

    /* Command-line arguments win over the file: the file is what the app
     * remembers, the arguments are what the user asked for this once. */
    for (index = 1; index < argc; index++) {
        float size;

        if (strcmp(argv[index], "--ipc") == 0) {
            app.settings.ipc = true;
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

    /* The status bar's git status comes from a background worker. */
    git_init(&app.git);
    app.busy_frame_count =
        statusbar_busy_frames(app.busy_frames, STATUSBAR_MAX_FRAMES);
    sync_cava(&app);
    app.resource_startup_directory = SDL_GetCurrentDirectory();
    sync_ipc(&app);
    sync_copilot_poll(&app);

    /* Open the initial tab (measures the grid, spawns the shell, requests
     * initial git status). */
    if (!app_new_tab(&app)) {
        fprintf(stderr, "libghostty-vt setup failed\n");
        goto cleanup;
    }
    chrome_statusbar_tick(&app);
    watch = config_watch_start();
    if (!watch)
        toast_show(TOAST_WARNING, "Configuration watcher could not start");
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
        if (lua_engine_statusbar_is_dirty(app.lua) &&
            lua_engine_tick_statusbar(app.lua, &app,
                                      &app.statusbar, !app.zen_mode && app.settings.statusbar,
                                      &app.top_bar, !app.zen_mode && app.settings.top_bar))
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
    exit_code = 0;

cleanup:
    /* UI edits are saved when made; closing never rewrites configuration. */
    config_watch_stop(watch);
    ipc_stop(app.ipc);
    app.ipc = NULL;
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
    lua_render_free(app.lua_render);
    lua_engine_destroy(app.lua);
    git_close(app.git);
    cava_close(app.statusbar_runtime.cava);
    cava_close(app.top_bar_runtime.cava);
    resources_close(app.statusbar_runtime.resources);
    resources_close(app.top_bar_runtime.resources);
    SDL_free(app.resource_startup_directory);
    for (index = 0; index < app.session_count; index++) {
        session_free(app.sessions[index]);
        free(app.sessions[index]);
        app.sessions[index] = NULL;
    }
    app.session_count = 0;
    chrome_statusbar_images_invalidate(&app);
    render_free(&app);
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
