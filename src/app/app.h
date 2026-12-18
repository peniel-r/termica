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
#include "closed_tabs.h"
#include "drop.h"
#include "export.h"
#include "git.h"
#include "glass.h"
#include "glyph.h"
#include "layout.h"
#include "blocks_ui.h"
#include "copy_motion.h"
#include "palette.h"
#include "project_ui.h"
#include "tab_ui.h"
#include "autosave.h"
#include "inbox_ui.h"
#include "recording.h"
#include "dialogs.h"
#include "close_guard.h"
#include "panel.h"
#include "cursor_fx.h"
#include "session.h"
#include "settings.h"
#include "statusbar.h"
#include "resources.h"
#include "ui_settings.h"
#include "window.h"
#include "a11y_app.h"

typedef struct LuaEngine LuaEngine;
typedef struct LuaRenderState LuaRenderState;
typedef struct UiLayoutState UiLayoutState;
typedef struct FsWorker FsWorker;
typedef struct IpcServer IpcServer;
typedef struct MuxClient MuxClient;
typedef struct CopilotPoll CopilotPoll;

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

/* SDL_EVENT_USER codes pushed by timers and the pty reader thread. */
enum {
    APP_EVENT_BLINK      = 1,
    APP_EVENT_PTY        = 2,
    APP_EVENT_AUTOSCROLL = 3,
    APP_EVENT_STATUSBAR  = 4,
    APP_EVENT_SEARCH     = 5,
    APP_EVENT_IMAGE      = 6,
    APP_EVENT_CAVA       = 7,
    APP_EVENT_LUA_ANIM   = 8,
    APP_EVENT_IPC        = 9,
    APP_EVENT_GLASS      = 10,
    APP_EVENT_FS         = 11,
    APP_EVENT_NOTIFY_CLICK = 12,  /* data1: the notification's tag (IP-108) */
    APP_EVENT_PATH_PROBE   = 13,  /* data1: a finished path check (IP-104)  */
    APP_EVENT_APPROVALS    = 14   /* the approval queue's timer (IP-306)    */
};

/* IP-108: a desktop notification termica showed, and the pane it names. */
#define APP_NOTIFICATIONS 16
typedef struct AppNotification {
    uint32_t tag;          /* nonzero; passed back when it is clicked */
    uint32_t pane_id;
    uint64_t shown_ms;
    bool     clicked;
    char     title[64];
    char     body[320];
} AppNotification;

/* IP-108: a pane next_attention would visit, in order. */
typedef struct AppPendingAttention {
    uint32_t pane_id;
    uint8_t  reason;       /* ATTENTION_* top reason; 0 when only blocked */
    uint64_t waited_ms;
} AppPendingAttention;

/* Each visible bar owns its sampling, audio and renderer resources. */
typedef struct StatusbarRuntime {
    struct StatusbarImageCache *images; /* private to chrome.c */
    Resources       *resources;
    bool             resources_attempted;
    bool             resources_requested;
    unsigned         resource_flags;
    uint64_t         last_resource_request_ms;
    char             resource_directory[4096];
    StatusbarUsage   resource_ram;
    StatusbarUsage   resource_cpu;
    StatusbarUsage   resource_disk;
    Cava            *cava;
    int              cava_bars;
    int              cava_framerate;
    int              cava_max_level;
    float            cava_peak;
    uint64_t         cava_peak_ms;
    StatusbarUsage   copilot_usage;
    int              copilot_severity;
    uint64_t         last_copilot_check_ms;
    char             cava_path[512];
} StatusbarRuntime;

typedef struct App {
    SDL_Window      *window;
    SDL_Renderer    *renderer;
    Glyphs           glyphs;
    Panel            panel;
    Glass            glass;
    struct RenderCache *render_cache; /* private to render.c               */
    CursorFx         cursor_fx;
    uint64_t         cursor_wake_ms;
    struct ImageCache  *images;       /* private to image.c                */

    Layout           layout;
    ClosedTabs       closed_tabs;   /* reopen stack (IP-002)              */
    DropState        drop;          /* files being dropped (IP-004)       */
    uint64_t         attention_clock; /* orders attention raises (IP-006) */
    AppNotification  notifications[APP_NOTIFICATIONS]; /* ring (IP-108)     */
    uint32_t         notification_tag; /* last tag handed out             */
    int8_t           focus_override;  /* automation: -1 real, 0 or 1 forced */
    char             screenshot_path[512]; /* automation: save next frame */
    Palette          palette;              /* IP-103 command palette      */
    ProjectUiState   project;              /* IP-201 project workspaces   */
    TabUiState       tab_ui;               /* IP-202 tab and pane UX      */
    AutosaveState    autosave;             /* IP-204 layout autosave      */
    int              palette_prompt;       /* IP-202: the palette asks for text */
    bool             palette_inbox;        /* IP-203: the palette shows the inbox */
    bool             palette_approvals;    /* IP-306: ...the approval queue */
    bool             palette_ledger;       /* IP-306: ...the agent run ledger */
    bool             palette_policy;       /* IP-307: ...security and privacy */
    bool             palette_ssh;          /* IP-304: ...SSH hosts         */
    bool             secure_input;         /* IP-307: see policy_ui.h      */
    struct ApprovalsUi *approvals;         /* IP-306 approval queue       */
    Inbox            inbox;                /* IP-203 notification inbox   */
    Recording        recording;            /* IP-205 asciinema recording  */
    uint32_t         snapshot_pane;        /* IP-205: capture this pane next frame */
    SDL_Surface     *snapshot;             /* ...here, for save_screen's PNG */
    char             automation_answer[64];    /* next app_ask answer (tests) */
    char             automation_save_path[1024]; /* next save dialog path (tests) */
    CopyModeState    copy_mode;            /* IP-105                      */
    AppA11y          a11y;                 /* IP-301 accessibility        */
    HintState        hints;                /* IP-105                      */
    BlocksUiState    blocks_ui;            /* IP-102                      */
    char             recent_dirs[20][512]; /* OSC 7 folders, newest first */
    int              recent_dir_count;
    bool             appearance_light; /* system appearance last seen (IP-007) */
    bool             layout_ready;
    const char      *session_name;  /* borrowed from argv, or "default" */
    MuxClient       *mux;
    bool             mux_controller;
    bool             mux_ready;
    uint32_t         mux_request;
    uint32_t         mux_acked_request;
    uint32_t         mux_created_tab;
    bool             mux_failed;
    char             mux_name[64];    /* the attached mux session, for messages */
    SplitNode       *drag_divider;    /* cleared before any topology edit */
    float            drag_ratio;
    float            drag_origin;
    int              drag_extent;
    int              tab_hover;       /* tab index under pointer, or -1    */
    bool             tab_new_hover;   /* '+' button under pointer          */

    float            display_scale;
    char             font_path[512];  /* resolved grid font, or "" built-in */
    float            base_point_size; /* configured/CLI size for Ctrl+0     */
    float            current_point_size; /* live zoomed size                */
    float            panel_opacity;   /* 0..1                              */
    WindowBackdrop   backdrop;
    WindowDecoration decoration;
    bool             title_bar;       /* the custom title bar is drawn     */
    bool             zen_mode;
    bool             zen_was_maximized;
    SDL_Rect         zen_restore_bounds;
    int              title_hover;     /* button under the pointer, or -1   */

    int              grid_left;       /* pixel position of cell 0,0        */
    int              grid_top;
    int              columns;
    int              rows;

    Settings         settings;
    Settings         lua_base_settings;
    UiOverrides      ui_overrides;
    CopilotPoll     *copilot_poll;
    LuaEngine       *lua;
    LuaRenderState  *lua_render;
    UiLayoutState   *ui_layout;
    FsWorker        *fs_worker;
    IpcServer       *ipc;
    Statusbar        statusbar;
    Glyphs           statusbar_glyphs;
    Statusbar        top_bar;
    Glyphs           top_bar_glyphs;
    Statusbar        base_statusbar;
    Statusbar        base_top_bar;
    StatusbarRuntime statusbar_runtime;
    StatusbarRuntime top_bar_runtime;
    char             statusbar_user[1024];
    char             statusbar_hostname[1024];
    char            *resource_startup_directory;
    Git             *git;

    /* Cached git result for the current directory, and when we last asked
     * for a refresh. */
    GitStatus        git_status;
    bool             git_have;
    bool             git_refresh_pending;
    uint64_t         last_git_request_ms;

    /* Spinner frames from `[busy] symbols`, and which one is showing. */
    char             busy_frames[STATUSBAR_MAX_FRAMES][8];
    int              busy_frame_count;
    int              busy_frame_index;
    int              program_status_offset; /* last drawn marquee step, -1 none */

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
    SDL_TimerID      lua_anim_timer;  /* one-shot for Lua render animation */
    uint64_t         lua_next_redraw_ms;
    uint64_t         config_debounce_until_ms;
    unsigned         pending_config_changes;

    bool             running;
    bool             needs_redraw;
    bool             swallow_text;    /* key encoder already sent this key  */
    bool             cursor_lit;      /* blink phase                       */
    bool             cursor_blinks;   /* the terminal asked for a blink    */
    uint64_t         bell_flash_until_ms; /* visual bell end tick, or 0    */
    uint64_t         last_render_ms;  /* last frame present tick           */
    uint64_t         last_input_ms;   /* keyboard/mouse event in this window */
} App;

static inline int app_tab_count(const App *app)
{
    const Workspace *ws = app ? layout_active_workspace(&app->layout) : NULL;
    return ws ? ws->tab_count : 0;
}

static inline int app_tab_index(const App *app)
{
    const Workspace *ws = app ? layout_active_workspace(&app->layout) : NULL;
    return ws ? ws->active_tab : 0;
}

static inline Session *app_tab_session(const App *app, int index)
{
    const Workspace *ws = app ? layout_active_workspace(&app->layout) : NULL;
    if (!ws || index < 0 || index >= ws->tab_count)
        return NULL;
    Pane *pane = layout_find_pane(&app->layout, ws->tabs[index]->active_pane_id);
    return pane ? pane->session : NULL;
}

static inline bool app_has_session(const App *app, const Session *session)
{
    for (int i = 0; session && i < app->layout.pane_count; i++)
        if (app->layout.panes[i]->session == session)
            return true;
    return false;
}

static inline Session *app_active_session(App *app)
{
    return app_tab_session(app, app_tab_index(app));
}

static inline const Session *app_active_session_const(const App *app)
{
    return app_tab_session(app, app_tab_index(app));
}

/* Live font zoom (PLAN 1.3): re-open grid glyphs at `point_size`, refit the
 * grid and resize all sessions. Does not modify settings.point_size. */
void app_set_font_size(App *app, float point_size);

/* Tab management (PLAN 2.2). Closing the last tab sets app->running = false. */
bool app_new_tab(App *app);
bool app_new_tab_ex(App *app, const SessionSpawnOptions *opts, bool activate,
                    uint64_t *out_tab_id);
/* IP-005: a tab next to the current one running the active pane's program in
 * its folder; a tab at the end running the configured shell in that folder. */
bool app_duplicate_tab(App *app);
bool app_new_tab_here(App *app);
/* IP-006: the attention reasons of every pane in tab index of the active
 * workspace; the OSC 9;4 progress one of them reports (false when none);
 * and a jump to the pane that has waited longest (false when none waits). */
uint8_t app_tab_attention(const App *app, int index);
/* IP-202: a pane in the tab is running a command. */
bool app_tab_running(const App *app, int index);
/* Replaces the layout with a saved session and starts its shells. */
bool app_restore_session(App *app, const char *name);
/* Ask before closing panes with running programs (IP-002). */
bool app_confirm_close_panes(App *app, CloseGuardScope scope, Pane *const *panes, int count);
bool app_tab_progress(const App *app, int index, GhosttyTerminalProgressState *state,
                      int8_t *progress);

/* IP-101: take a pane's OSC 7501 changes since the last output batch: done
 * and error records go once the pane becomes watched, entered states add
 * attention reasons (and notify while the window is unfocused), and a change
 * redraws and emits the Lua event. False when Lua closed the pane. */
bool app_take_program_status(App *app, Pane *pane, uint32_t pane_id,
                             bool window_focused, uint8_t *reasons);
bool app_next_attention(App *app);
/* IP-306: raise attention reasons on a pane (cleared at once when the user
 * is looking at it). */
void app_raise_attention(App *app, Pane *pane, uint8_t reasons);
/* IP-108: whether the window has input focus (automation may force it). */
bool app_window_focused(const App *app);
/* IP-108: show a desktop notification for a pane and remember it, so a
 * click on it focuses that pane. False when the desktop refused it. */
bool app_notify_desktop(App *app, uint32_t pane_id, const char *title,
                        const char *body);
/* IP-108: a notification was clicked; raise the window and focus its pane.
 * False when the tag is unknown or the pane has closed. */
bool app_handle_notification_click(App *app, uint32_t tag);
/* IP-108: the panes next_attention would visit, in order. */
int app_pending_attention(App *app, AppPendingAttention *out, int cap);
/* IP-008: the active pane's whole buffer to a file through the save dialog,
 * or to the clipboard (text, plus HTML on Windows). app_export_pane gives a
 * pane's scope as text or a standalone HTML page; the caller frees it. */
void app_save_scrollback(App *app);
/* IP-205: the visible screen as text, HTML or a PNG snapshot. */
void app_save_screen(App *app);
void app_copy_scrollback(App *app);
char *app_export_pane(App *app, Session *s, TermExportScope scope,
                      ExportFormat format, size_t *out_length);
Session *app_session_by_tab_id(const App *app, uint64_t id, int *index);
bool app_focus_tab_id(App *app, uint64_t id);
bool app_close_tab_id(App *app, uint64_t id);
bool app_set_session_user_var(App *app, Session *s, const char *key, const char *value);
void app_close_tab(App *app, int index);
void app_switch_tab(App *app, int index);
void app_switch_workspace(App *app, int index);
void app_next_tab(App *app, int delta);
void app_toggle_tab_bar(App *app);
void app_toggle_zen_mode(App *app);
bool app_split_pane(App *app, SplitDir direction);
/* The same, starting the new pane with `opts` (its folder, program, env). */
bool app_split_pane_ex(App *app, SplitDir direction, const SessionSpawnOptions *opts);
/* Show these colours without saving them (IP-201 project themes). */
void app_show_colors(App *app, const ColorScheme *colors);
/* After changing the active workspace, tab or pane directly. */
void app_refresh_focus(App *app);
void app_close_active_pane(App *app);

/* User-initiated closes (IP-002). Each asks first when the panes it would
 * close have running work (session_is_busy), then closes. Quitting a mux
 * client only detaches, so it does not ask. Scripted closes (Lua, IPC) and
 * shell exits use the plain functions above and never ask. */
void app_request_close_tab(App *app, int index);
void app_request_close_active_pane(App *app);
void app_request_quit(App *app);

/* Reopen the most recently closed tab: same splits, ratios, focus, titles
 * and working directories, with new shells, at its old position. False when
 * there is nothing to reopen or it could not be rebuilt. */
bool app_reopen_closed_tab(App *app);
void app_focus_pane(App *app, uint32_t id);
void app_pane_action(App *app, KeyAction action);
void app_refit_layout(App *app);
void app_finish_divider_drag(App *app);

/* Apply a named theme (TOML file or built-in preset) live across all tabs,
 * persist to ui_overrides.toml, and trigger redraw. */
bool app_apply_theme(App *app, const char *name, char *error, size_t error_cap);
/* Show a theme without saving it (theme picker preview, system appearance). */
bool app_preview_theme(App *app, const char *name, char *error, size_t error_cap);

/* Cycle through available themes (built-in + TOML files) by `delta`. */
void app_cycle_theme(App *app, int delta);

#endif /* TERMICA_APP_H */
