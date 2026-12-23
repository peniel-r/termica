/*
 * termica - per-session terminal, ConPTY, selection and IME state.
 *
 * One Session owns one libghostty-vt terminal, its child ConPTY, its
 * pointer/selection gesture state, and its uncommitted IME text. Splitting
 * this out of App keeps main.c small and prepares for multi-session tabs.
 */
#ifndef TERMICA_SESSION_H
#define TERMICA_SESSION_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pty.h"
#include "settings.h"
#include "term.h"
#include "search.h"
#include "shell_path.h"
#include "spawn_profile.h"
#include "attention.h"

/* Room for uncommitted IME text. SDL3 hands the string over for the
 * duration of the event, so the session keeps its own copy; 128 bytes is
 * several dozen composed characters. */
#define SESSION_COMPOSING_MAX 128

/* What a left-drag means: single cells, whole words, or whole lines. */
enum {
    SELECT_CELLS = 0,
    SELECT_WORDS = 1,
    SELECT_LINES = 2
};

/* A left-button gesture. Coordinates are viewport cells, so a selection
 * stays where it is while the user scrolls through history. */
typedef struct SelectionDrag {
    bool dragging;
    bool moved;
    bool rectangle;
    int  mode;
    int  anchor_x;
    int  anchor_y;
    int  focus_x;
    int  focus_y;
} SelectionDrag;

typedef struct Session {
    uint64_t      tab_id;           /* monotonic per-window tab identifier  */
    Term          term;
    Pty          *pty;              /* the shell behind the grid            */
    bool (*remote_send)(void *, uint32_t, const void *, size_t);
    void *remote_ctx;
    uint32_t remote_id;
    bool remote_synced;            /* received the initial VT checkpoint */

    SelectionDrag select;
    Search        search;          /* independent find bar and results     */
    SDL_MouseButtonFlags mouse_held; /* buttons whose press went to the program */
    bool          bar_drag;         /* the scrollbar thumb is being dragged */
    int           autoscroll;       /* -1 up, 0 off, +1 down while dragging */

    /* In-progress IME text, drawn at the cursor until it is committed.
     * SDL hands the string over for the duration of the event only, so it
     * is copied here. */
    char          composing[SESSION_COMPOSING_MAX];
    int           composing_length;

    char          lua_tab_title[128];
    bool          lua_tab_title_valid;

    bool          shell_exited;
    /* The program spawned in this session, classified when it starts; used
     * to quote dropped paths (IP-004). Unknown for mux replicas. */
    ShellKind     shell_kind;
    /* The program and extra environment Lua or IPC asked for, so a
     * duplicate or reopened tab starts the same thing (IP-005). Empty for
     * the configured shell and for mux replicas. */
    SpawnProfile  profile;
    /* Reasons to look at this pane, raised while it is not watched
     * (IP-006), and the OSC 9;4 progress last shown on its tab. */
    Attention     attention;
    GhosttyTerminalProgressState shown_progress_state;
    int8_t        shown_progress;
    /* IP-101: whether the pane was watched at the last check (done and
     * error records go when it becomes watched), and when it last sent a
     * program status notification. */
    bool          status_watched;
    uint32_t      seen_command_ends; /* term.command_end_count handled */
    uint32_t      seen_block_finishes; /* IP-102: command-finished sent */
    uint64_t      reported_block_id;   /* newest block reported to Lua   */
    char         *startup_input;       /* IP-201: typed at the first prompt */
    uint64_t      startup_deadline;    /* ...or at this tick without one   */
    uint64_t      status_notified_ms;
    uint64_t      status_routed_ms;    /* in-window routing toast (IP-108) */
    uint64_t      attention_raised_ms; /* when attention became pending     */
    struct CastWriter *cast;           /* IP-205: recording; not owned     */
    /* Serial console (profile.is_serial): pty is NULL while disconnected,
     * and the pane stays open to be reconnected with these. */
    PtyNotifyFn   serial_notify;
    void         *serial_notify_userdata;
    bool          serial_changed;      /* state changed; the app clears it */
    bool          serial_last_cr;      /* last received byte was a CR      */
} Session;

typedef struct SessionSpawnOptions {
    const char *const *command;
    int                command_argc;
    const char        *cwd;
    const SettingsEnv *env;
    int                env_count;
    const char        *ipc_path;
    const SerialConfig *serial;  /* a serial console instead of a program */
} SessionSpawnOptions;

/* True when closing this session would end work the user started: shell
 * integration (OSC 133) reports a running or just-entered command, or,
 * when the integration does not report an idle prompt, the shell has child
 * processes. Remote (mux) replicas rely on OSC 133 only. */
bool session_is_busy(Session *s);

/* Initialise the terminal and wire its writer and clipboard callbacks. */
bool session_init(Session *s, uint16_t columns, uint16_t rows,
                  TermClipboardWriteFn clipboard_fn, void *clipboard_userdata);

/* Tear down the pty (if any) and the terminal. Safe on a zeroed session. */
void session_free(Session *s);

/* Spawn the configured shell (or custom command/cwd/env) at the given grid
 * dimensions. Spawn errors are printed into the session's own grid so the
 * user sees why nothing started. */
void session_spawn_shell(Session *s, const Settings *settings, uint16_t columns,
                         uint16_t rows, PtyNotifyFn on_output,
                         void *output_userdata);
void session_spawn_shell_ex(Session *s, const Settings *settings,
                            const SessionSpawnOptions *opts, uint16_t columns,
                            uint16_t rows, PtyNotifyFn on_output,
                            void *output_userdata);


/* A serial console. Losing the device keeps the pane and its scrollback;
 * pressing Enter in it, or session_serial_connect, opens the port again.
 * Results and errors are also printed in the grid. */
bool session_is_serial(const Session *s);
bool session_serial_connected(const Session *s);
bool session_serial_connect(Session *s);
void session_serial_disconnect(Session *s);
/* Use new settings. A different port reconnects; otherwise an open port is
 * changed in place and, if it refuses, the old settings stay. */
bool session_serial_configure(Session *s, const SerialConfig *config,
                              char *error, size_t error_size);
bool session_serial_set_line(Session *s, SerialLine line, bool on);

/* Send raw bytes to the child shell (no-op if the pty is not running). */
void session_send(Session *s, const void *data, size_t length);

/* Write an app-level message into the terminal grid. */
void session_show_message(Session *s, const char *text);

/* Resize both the terminal grid and the underlying pseudoconsole. */
void session_resize(Session *s, uint16_t columns, uint16_t rows,
                    uint32_t cell_width, uint32_t cell_height);

/* Update the terminal's mouse-encoder pixel geometry and reset in-flight
 * pointer gestures whose cell coordinates are no longer valid. */
void session_update_geometry(Session *s, uint32_t pixel_width,
                             uint32_t pixel_height, uint32_t grid_left,
                             uint32_t grid_top, uint32_t grid_right,
                             uint32_t grid_bottom);

/* Drain a bounded chunk of ConPTY output on the main thread. Returns true
 * if any bytes were parsed. *more may be set when another drain is needed;
 * *exited_now is set the first time the direct child reports an exit code. */
bool session_pump(Session *s, bool *exited_now, bool *more);

/* Snap the viewport back to the active area if scrolled into history. */
void session_jump_to_bottom(Session *s);

/* Copy the active selection to the system clipboard. */
bool session_copy_selection(Session *s);

/* Rebuild the selection from s->select using libghostty's word/line/cell
 * semantics. */
void session_selection_update(Session *s);

/* Send layout/IME text to the shell, stripping stray CRs that SDL reports
 * alongside the Return key event. */
void session_send_text(Session *s, const char *text);

/* Record or clear uncommitted IME composition text. */
void session_set_composing(Session *s, const char *text);
void session_clear_composing(Session *s);

/* Paste from the system clipboard through libghostty's bracketed paste
 * path. Text the paste guard flags (line breaks without bracketed paste,
 * control or bidi characters, an end-of-paste marker) is previewed in a
 * modal Paste / Paste and run / Cancel dialog over `window` first. */
bool session_paste(Session *s, SDL_Window *window);
/* The same for given text: text that could run or hide something is shown
 * to the user first (Run / Insert / Cancel). */
bool session_paste_guarded(Session *s, SDL_Window *window, const char *text);

/* Paste text the app built itself (dropped paths) through the same
 * bracketed-paste path, without the paste guard dialog. The caller must
 * have refused control and bidi characters already; libghostty's own
 * unsafe-paste check still applies. Never presses Enter. */
bool session_paste_text(Session *s, const char *text, size_t length);

#endif /* TERMICA_SESSION_H */
