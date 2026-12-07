/*
 * termica - shared application state and constants.
 *
 * App owns the window, renderer, fonts, settings, status bar and the active
 * Session. The event loop (main.c), input routing (input.c), frame rendering
 * (render.c) and window chrome (chrome.c) all operate on App.
 */
#ifndef TERMICA_APP_H
#define TERMICA_APP_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#include "cava.h"
#include "git.h"
#include "glass.h"
#include "glyph.h"
#include "layout.h"
#include "mux_client.h"
#include "panel.h"
#include "session.h"
#include "settings.h"
#include "statusbar.h"
#include "window.h"

/* Over a DWM backdrop the panel is only a light tint: the material is the
 * background, the tint just keeps the text readable. Liquid Glass uses a
 * clearer base veil because its own 3-stop gradient and bevel supply depth. */
#define BACKDROP_TINT 0.24f
#define GLASS_BACKDROP_TINT 0.18f

/* The name shown in the title bar, both custom-drawn and OS-managed. */
#define APP_TITLE "Termica"

/* What the built-in family is called, for the startup line. */
#define BUILT_IN_FONT "Lilex Nerd Font (built in)"

/* The status bar band: vertical padding around its text and the refresh
 * cadence of the spinner and clock. */
#define STATUSBAR_VPAD 4
#define STATUSBAR_TIMER_MS 100
/* Never wake twice for the same animation frame sooner than a 120 Hz
 * display could show it. */
#define IMAGE_MIN_FRAME_MS 8
#define GIT_REFRESH_MS 500
#define STATUSBAR_MAX_FRAMES 16
#define STATUSBAR_LINE_BYTES 4096
#define STATUSBAR_MAX_RUNS 64

/* Maximum simultaneous tabs in one window. */
#define APP_MAX_TABS 16

/* SDL_EVENT_USER codes pushed by timers and the pty reader thread. */
enum {
    APP_EVENT_BLINK      = 1,
    APP_EVENT_PTY        = 2,
    APP_EVENT_AUTOSCROLL = 3,
    APP_EVENT_STATUSBAR  = 4,
    APP_EVENT_SEARCH     = 5,
    APP_EVENT_IMAGE      = 6,
    APP_EVENT_CAVA       = 7,
    APP_EVENT_MUX        = 8
};

typedef struct App {
    SDL_Window      *window;
    SDL_Renderer    *renderer;
    Glyphs           glyphs;
    Panel            panel;
    Glass            glass;
    struct ImageCache  *images;       /* private to image.c                */

    Layout           layout;          /* workspaces, tabs, split panes     */
    MuxClient       *mux_client;      /* non-NULL when attached to daemon  */
    char             mux_session_name[64];
    char             session_store_name[64];
    bool             no_restore;
    bool             session_dirty;
    uint64_t         last_autosave_ms;

    int              tab_hover;       /* tab index under pointer, or -1    */
    bool             tab_new_hover;   /* '+' button under pointer          */
    bool             ws_pill_hover;   /* workspace badge under pointer     */
    SplitNode       *drag_divider;    /* split divider being dragged       */
    SplitNode       *hover_divider;   /* split divider under pointer       */

    bool             leader_active;   /* multiplexer leader chord armed    */
    uint64_t         leader_armed_ms;

    float            display_scale;
    char             font_path[512];  /* resolved grid font, or "" built-in */
    float            base_point_size; /* configured/CLI size for Ctrl+0     */
    float            current_point_size; /* live zoomed size                */
    float            panel_opacity;   /* 0..1                              */
    WindowBackdrop   backdrop;
    WindowDecoration decoration;
    bool             title_bar;       /* the custom title bar is drawn     */
    int              title_hover;     /* button under the pointer, or -1   */

    int              grid_left;       /* active pane pixel origin & dims   */
    int              grid_top;
    int              columns;
    int              rows;
    int              view_left;       /* full terminal area inside chrome  */
    int              view_top;
    int              view_width;
    int              view_height;

    Settings         settings;
    Statusbar        statusbar;
    Glyphs           statusbar_glyphs;
    Git             *git;
    Cava            *cava;
    int              cava_bars;
    int              cava_framerate;
    int              cava_max_level;
    char             cava_path[512];

    /* Cached git result for the current directory, and when we last asked
     * for a refresh. */
    GitStatus        git_status;
    bool             git_have;
    uint64_t         last_git_request_ms;

    /* Spinner frames from `[busy] symbols`, and which one is showing. */
    char             busy_frames[STATUSBAR_MAX_FRAMES][8];
    int              busy_frame_count;
    int              busy_frame_index;

    /* Last clock second the bar drew, so the clock only redraws on a
     * rollover. */
    int              last_time_second;
    bool             command_was_running;

    /* The pointer shape the program last asked for, and the cursor made
     * from it. NULL cursor means the system default. */
    GhosttyMouseShape shape;
    SDL_Cursor       *cursor;
    /* Pointer coordinates are re-resolved against the current viewport on
     * each redraw; hyperlink grid references must never survive writes. */
    float            link_pointer_x, link_pointer_y;
    bool             link_pointer_valid;
    bool             link_click_consumed;

    SDL_TimerID      autoscroll_timer;
    SDL_TimerID      blink_timer;
    SDL_TimerID      statusbar_timer;
    SDL_TimerID      image_timer;     /* one-shot for an animation frame   */
    uint64_t         image_next_ms;   /* 0 when no animation is playing    */

    bool             running;
    bool             restarting;      /* an elevated relaunch is taking over  */
    bool             needs_redraw;
    bool             swallow_text;    /* key encoder already sent this key  */
    bool             cursor_lit;      /* blink phase                       */
    bool             cursor_blinks;   /* the terminal asked for a blink    */
    uint64_t         bell_flash_until_ms; /* visual bell end tick, or 0    */
    uint64_t         last_render_ms;  /* last frame present tick           */
} App;

/* Active pane session, or NULL if no panes exist. */
static inline Session *app_active_session(App *app)
{
    Pane *p;

    if (!app)
        return NULL;
    p = layout_active_pane(&app->layout);
    return p ? p->session : NULL;
}

static inline const Session *app_active_session_const(const App *app)
{
    Pane *p;

    if (!app)
        return NULL;
    p = layout_active_pane(&app->layout);
    return p ? p->session : NULL;
}

/* Live font zoom (PLAN 1.3): re-open grid glyphs at `point_size`, refit the
 * grid and resize all sessions. Does not modify settings.point_size. */
void app_set_font_size(App *app, float point_size);

/* Recompute split rects and resize panes after divider drags / layout edits. */
void app_fit_layout(App *app);

/* Tab management (PLAN 2.2). Closing the last tab sets app->running = false. */
bool app_new_tab(App *app);
void app_close_tab(App *app, int index);
void app_switch_tab(App *app, int index);
void app_next_tab(App *app, int delta);

/* Native split panes, workspaces, session persistence, and mux daemon. */
bool app_split_pane(App *app, SplitDir dir);
void app_close_pane(App *app, uint32_t pane_id);
void app_focus_pane(App *app, uint32_t pane_id);
void app_focus_direction(App *app, FocusDir dir);
void app_resize_pane(App *app, FocusDir dir, float delta);
void app_swap_pane(App *app, int delta);
void app_toggle_pane_zoom(App *app);
bool app_new_workspace(App *app, const char *name);
void app_switch_workspace(App *app, int index);
void app_next_workspace(App *app, int delta);
void app_mux_detach(App *app);
void app_save_session(App *app, bool show_toast);
bool app_restore_session(App *app, bool show_toast);

/* Save the layout and relaunch termica with an elevated token so programs
 * that require administrator rights can run in its panes. Returns false when
 * the restart is unavailable, refused, or dismissed at the UAC prompt. */
bool app_restart_elevated(App *app);

#endif /* TERMICA_APP_H */
