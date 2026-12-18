/*
 * termica - the terminal half of the app.
 *
 * A thin layer between libghostty-vt and the renderer. It owns:
 *
 *   - the terminal itself (the screen state, the parser, the modes)
 *   - the render state a frame is read out of
 *   - the key encoder that turns key presses into the bytes a program
 *     expects
 *
 * The model is the one from the docs:
 * https://lib.ghostty.org/vt/first-terminal.html
 *
 * Strict C99.
 */

#ifndef TERMICA_TERM_H
#define TERMICA_TERM_H

#include <ghostty/vt.h>

#include "colors.h"
#include "blocks.h"
#include "program_status.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Term Term;

/* Called when the terminal needs bytes written back to the program. */
typedef void (*TermWriteFn)(void *userdata, const void *data, size_t length);

/* What the app did with a program's clipboard write request (OSC 52,
 * iTerm2 OSC 1337 and the kitty protocol all arrive here normalized). */
typedef enum {
    TERM_CLIPBOARD_ALLOWED,
    TERM_CLIPBOARD_DENIED,
    TERM_CLIPBOARD_UNSUPPORTED
} TermClipboardResult;

/* `text` is the first textual representation, NUL-terminated for
 * convenience; `length` excludes that NUL. `name` is the program's own
 * label and may be empty. The app decides - ask, allow or deny - and
 * answers so the library can reply to the program. */
typedef TermClipboardResult (*TermClipboardWriteFn)(void *userdata,
                                                    const char *text,
                                                    size_t length,
                                                    const char *name);

/* On success, the handler returns SDL-allocated UTF-8 text in *text; the
 * terminal frees it after answering the request. */
typedef TermClipboardResult (*TermClipboardReadFn)(void *userdata,
                                                   const char *name,
                                                   bool granted, char **text);

#define TERM_NOTIFICATION_QUEUE 16
#define TERM_NOTIFICATION_TITLE 256
#define TERM_NOTIFICATION_BODY 2048

/* How many bytes of Kitty graphics images a terminal keeps. Programs are
 * untrusted, so this is a cap rather than an invitation. */
#define TERM_IMAGE_STORAGE_LIMIT (32ull * 1024ull * 1024ull)
typedef struct TermNotification {
    char title[TERM_NOTIFICATION_TITLE];
    char body[TERM_NOTIFICATION_BODY];
} TermNotification;

#define TERM_USER_VARS_MAX        32
#define TERM_USER_VAR_KEY_MAX     64
#define TERM_USER_VAR_VAL_MAX     512
#define TERM_USER_VAR_EVENT_QUEUE 16
#define TERM_OSC_SCAN_BUF_MAX     1024

typedef struct TermUserVar {
    char key[TERM_USER_VAR_KEY_MAX];
    char value[TERM_USER_VAR_VAL_MAX];
} TermUserVar;

struct Term {
    GhosttyTerminal               handle;        /* the screen state      */
    uint64_t                      image_cache_id; /* window-cache namespace */
    GhosttyRenderState            render_state;  /* the frame we draw     */
    GhosttyRenderStateRowIterator row_iterator;  /* walks the rows        */
    GhosttyRenderStateRowCells    cell_iterator; /* walks a row's cells   */
    GhosttyRenderStateImageIterator image_iterator; /* image placements */
    GhosttyKeyEncoder             key_encoder;   /* key press -> bytes    */
    GhosttyKeyEvent               key_event;     /* the event we fill in  */
    GhosttyMouseEncoder           mouse_encoder; /* pointer -> bytes      */
    GhosttyMouseEvent             mouse_event;   /* the event we fill in  */
    GhosttyMouseEncoderSize       mouse_size;    /* grid geometry, pixels */

    /* Where the terminal's replies go: device status reports, mode
     * queries, XTWINOPS. Called synchronously, on the thread that wrote
     * into the terminal. */
    TermWriteFn writer;
    void       *writer_userdata;

    /* The cell where the left button went down, tracked while the drag is
     * in progress. NULL when there is no drag. */
    GhosttyTrackedGridRef drag_anchor;

    /* IP-102: the commands this pane's shell reported (OSC 133). */
    TermBlocks blocks;

    /* A program asked to put text on the clipboard. The app answers; the
     * library's reply is sent from inside the callback, so this must not
     * outlive it. */
    TermClipboardWriteFn clipboard_write;
    void                *clipboard_userdata;
    TermClipboardReadFn clipboard_read;
    void               *clipboard_read_userdata;

    /* Effects are collected inside VT callbacks and consumed afterwards. */
    TermNotification *notifications; /* allocated only on first notification */
    unsigned notification_head;
    unsigned notification_count;
    bool progress_changed;
    GhosttyTerminalProgressReport progress;

    /* OSC 7501 program status records (IP-101). progress_changed is also
     * set when they change, since they feed the same progress display. */
    ProgramStatus program_status;

    uint16_t columns;
    uint16_t rows;
    uint32_t cell_width;
    uint32_t cell_height;
    uint64_t grid_change_ms; /* last bytes fed to the VT grid */

    /* The program set a new window title (OSC 0 or OSC 2). The app picks
     * this up and applies it to the window. */
    bool title_changed;
    char title[128];

    /* The shell reported a working directory (OSC 7, OSC 9 or OSC 1337).
     * Stored decoded: a file:// URI becomes a bare path with percent
     * escapes resolved, so the status bar and git runner can use it
     * directly. Empty until the shell reports one. */
    bool pwd_changed;
    char pwd[4096];

    /* OSC 133 command state. Some integrations omit C: in that case a
     * plain Enter at the marked prompt is an approximate start time. */
    bool     command_running;
    /* Commands that have ended (OSC 133 D after C or typed input), so a
     * start and end inside one output batch are not missed. */
    uint32_t command_end_count;
    bool     last_command_known;
    bool     last_duration_known;
    bool     prompt_input_active;
    bool     command_start_pending;
    int32_t  last_exit_code;
    uint64_t last_command_ms;
    uint64_t command_started_at;

    /* Set by the BEL (0x07) callback; cleared by the main loop. */
    bool     bell_rang;

    /* OSC 1337 SetUserVar=<key>=<base64> store (allocated lazily on first
     * use) and pending change queue for main-loop Lua/UI notifications. */
    TermUserVar *user_vars;
    unsigned     user_var_count;
    TermUserVar *user_var_events;
    unsigned     user_var_event_head;
    unsigned     user_var_event_count;
    uint8_t      osc_scan_state;
    uint16_t     osc_scan_len;
    bool         osc_scan_overflow;
    char        *osc_scan_buf;
};

/* Apply a colour scheme (foreground, background, cursor and 16-colour
 * palette) to the terminal through libghostty's palette API. */
void term_set_colors(Term *term, const ColorScheme *scheme);

/* Install the sink for term_write replies (usually pty_write). */
void term_set_writer(Term *term, TermWriteFn writer, void *userdata);

/* Install the handler for program clipboard writes. Without one the
 * library's requests are ignored (and the kitty protocol answers ENOSYS). */
void term_set_clipboard_write(Term *term, TermClipboardWriteFn write,
                              void *userdata);

/* Install the policy handler for clipboard reads. NULL denies requests. */
void term_set_clipboard_read(Term *term, TermClipboardReadFn read,
                             void *userdata);

/* Configure retained history; Ghostty prunes in page-sized increments. */
bool term_set_scrollback_lines(Term *term, size_t lines);

/* The progress to show for this terminal: its OSC 9;4 report when it has
 * one, otherwise its most urgent program status record (IP-101). False when
 * there is nothing to show. */
bool term_effective_progress(const Term *term, GhosttyTerminalProgressState *state,
                             int8_t *progress);

/* Retrieve one queued OSC 9/777 notification, if present. */
bool term_take_notification(Term *term, TermNotification *out);

/* Set or clear a per-session user variable (empty/NULL value removes key).
 * Queues a change event for the main loop. Returns false on invalid key or
 * when the table is full. */
bool term_set_user_var(Term *term, const char *key, const char *value);

/* Look up a user variable by name, or NULL if unset. */
const char *term_get_user_var(const Term *term, const char *key);

/* Enumerate currently set user variables. */
unsigned term_user_var_count(const Term *term);
const TermUserVar *term_user_var_at(const Term *term, unsigned index);

/* Retrieve one queued user-variable change event, if present. */
bool term_take_user_var_event(Term *term, TermUserVar *out);

/* Create the terminal and everything around it. False on failure. */
bool term_init(Term *term, uint16_t columns, uint16_t rows);
bool term_init_snapshot(Term *term, uint16_t columns, uint16_t rows,
                        const uint8_t *bytes, size_t length);

/* Advance playing Kitty graphics animations to `now_ms`. Returns true and
 * writes the next frame's time when a redraw is due, false when nothing is
 * playing. The caller schedules one redraw at that time. */
bool term_animation_tick(Term *term, uint64_t now_ms, uint64_t *next_ms);

/* Free everything. Safe to call on a zeroed struct. */
void term_free(Term *term);

/* Feed bytes a program wrote. The parser handles every escape sequence:
 * SGR colors and attributes, cursor movement, erase, scroll, OSC, ... */
void term_write(Term *term, const void *data, size_t length);

/* The current working directory the shell reported, decoded to a bare
 * path. NULL or empty until the shell emits one (OSC 7/9/1337). */
const char *term_pwd(const Term *term);

/* Resize the grid. cell_width and cell_height are in pixels. */
void term_resize(Term *term, uint16_t columns, uint16_t rows,
                 uint32_t cell_width, uint32_t cell_height);

/* Encode one key press the way the terminal's current modes want it.
 * Returns the number of bytes written into buffer; 0 means the key
 * produced no bytes at all (a plain letter, for example, which arrives as
 * text instead). */
size_t term_encode_key(Term *term, GhosttyKeyAction action, GhosttyKey key,
                       GhosttyMods modifiers, uint32_t unshifted_codepoint,
                       uint8_t *buffer, size_t capacity);

/* Paste clipboard text the way the program asked for it: bracketed by
 * \x1b[200~ / \x1b[201~ when mode 2004 is set, or as a kitty paste event
 * when the clipboard protocol is on. Then the text goes to the writer.
 *
 * Unsafe text (line breaks outside bracketed paste, an embedded paste-end
 * sequence) is refused unless allow_unsafe is set; *rejected says so.
 * Returns false when nothing was written. */
bool term_paste(Term *term, const char *text, size_t length,
                bool allow_unsafe, bool *rejected);

/* True when the program turned on bracketed paste (mode 2004). Inside a
 * bracketed paste, line breaks do not run commands. */
bool term_bracketed_paste(const Term *term);

/* What term_export covers: the scrollback and screen, the viewport, or the
 * current selection. */
typedef enum TermExportScope {
    TERM_EXPORT_ALL,
    TERM_EXPORT_VISIBLE,
    TERM_EXPORT_SELECTION,
} TermExportScope;

/* The scope as plain UTF-8 text (trailing spaces trimmed), or as
 * libghostty's styled HTML fragment when html is set. The caller frees the
 * result. NULL when the scope is empty or on failure. */
char *term_export(Term *term, TermExportScope scope, bool html,
                  size_t *out_length);

/* The terminal's current default foreground and background, as RGB. */
bool term_export_colors(Term *term, uint8_t foreground[3], uint8_t background[3]);

/* Run the self test from the docs. Returns the number of failures. */
int term_selftest(void);

/* ------------------------------------------------------------------------- */
/* Mouse reporting (milestone 3)                                              */
/* ------------------------------------------------------------------------- */

/* Where the grid sits inside the window, in pixels. The cell size comes
 * from term_resize. The mouse encoder turns surface-space pointer
 * positions into the cell coordinates programs expect. */
void term_set_geometry(Term *term, uint32_t screen_width,
                       uint32_t screen_height, uint32_t padding_left,
                       uint32_t padding_top, uint32_t padding_right,
                       uint32_t padding_bottom);

/* Whether a button is held down, so the encoder can tell a hover from a
 * drag. */
void term_set_mouse_button(Term *term, bool pressed);

/* Encode one pointer event for the terminal's current tracking mode.
 * Returns the number of bytes written; 0 means the program is not
 * listening for this kind of event. */
size_t term_encode_mouse(Term *term, GhosttyMouseAction action,
                         GhosttyMouseButton button, GhosttyMods modifiers,
                         float x, float y, uint8_t *buffer, size_t capacity);

/* Whether any mouse tracking mode is on. When it is, pointer events belong
 * to the program unless the user holds Shift. */
bool term_mouse_tracking(Term *term);

/* The pointer shape the program asked for (OSC 22). Initially
 * GHOSTTY_MOUSE_SHAPE_TEXT, which over a cell grid is what an I-beam is
 * for. False when the terminal has nothing to say, in which case the app
 * keeps its own cursor. */
bool term_mouse_shape(Term *term, GhosttyMouseShape *out_shape);

/* ------------------------------------------------------------------------- */
/* Focus reporting (milestone 3)                                              */
/* ------------------------------------------------------------------------- */

/* Whether the program asked for focus events (mode 1004). */
bool term_focus_reporting(Term *term);

/* Whether the terminal cursor is currently visible (DECTCEM, mode 25). */
bool term_cursor_visible(const Term *term);

/* Whether the program is mid-frame in synchronized output (DECSET 2026). */
bool term_synchronized_output(const Term *term);

/* The bytes for a focus gained/lost report. */
size_t term_encode_focus(Term *term, bool gained, uint8_t *buffer,
                         size_t capacity);

/* ------------------------------------------------------------------------- */
/* Scrollback (milestone 3)                                                   */
/* ------------------------------------------------------------------------- */

/* Scroll by a number of rows (negative is up), or to an end. */
void term_scroll_rows(Term *term, intptr_t delta);
void term_scroll_top(Term *term);
void term_scroll_bottom(Term *term);

/* Scroll so that `row` becomes the first visible row. The row space is the
 * same one GhosttyTerminalScrollbar reports as `offset`, which is what makes
 * a scrollbar drag land where the thumb was. */
void term_scroll_row(Term *term, uint32_t row);
/* Scroll to the delta-th shell prompt (OSC 133 A) before (negative) or
 * after (positive) the viewport. */
void term_scroll_prompt(Term *term, intptr_t delta);
/* A full-screen program (vim, less) has the alternate screen up. */
bool term_alternate_screen(Term *term);
/* Select between two cells in screen coordinates (the row space of the
 * scrollbar's offset), so either end may be off the viewport. */
bool term_selection_screen(Term *term, int ax, uint64_t ay, int fx, uint64_t fy,
                           bool rectangle);
/* The code points of screen row y (0 for an empty cell); *wraps when the
 * row continues on the next. Returns the cell count. */
int term_screen_row_cells(Term *term, uint64_t y, uint32_t *cells, int max, bool *wraps);
/* Text of screen rows first_y..last_y, starting at first_x on the first
 * row: soft-wrapped rows are joined, trailing blanks dropped and rows
 * separated by "\n". At most max_bytes (cut at a character). malloc'd. */
/* A grid reference to a cell in screen coordinates. */
bool term_screen_ref(Term *term, int x, uint64_t y, GhosttyGridRef *out_ref);
/* One code point as UTF-8 (out has room for 4). The byte count, 0 if invalid. */
size_t term_utf8_encode(uint32_t cp, char *out);
char *term_screen_range_text(Term *term, uint64_t first_y, int first_x, uint64_t last_y,
                             size_t max_bytes);
/* IP-306: what the user has typed at the current prompt (from the 133;B
 * input start to the end of the screen), trimmed; NULL when the shell has
 * no prompt open or does not report one. malloc'd. */
char *term_current_input(Term *term, size_t max_bytes);

/* Whether the viewport is following the active area (at the bottom). */
bool term_viewport_at_bottom(Term *term);

/* The rows needed to draw a scrollbar: total area, viewport offset and
 * viewport length. False when the terminal cannot say. */
bool term_scrollbar(Term *term, GhosttyTerminalScrollbar *out);

/* ------------------------------------------------------------------------- */
/* Selection (milestone 3)                                                    */
/* ------------------------------------------------------------------------- */

/* All coordinates are viewport cells: x 0..columns-1, y 0..rows-1, with y
 * counted from the top of what is on screen, scrolled or not. */

void term_selection_clear(Term *term);
bool term_selection_cells(Term *term, int start_x, int start_y, int end_x,
                          int end_y, bool rectangle);
bool term_selection_word(Term *term, int x, int y);
bool term_selection_word_between(Term *term, int x1, int y1, int x2, int y2);
bool term_selection_line(Term *term, int x, int y);
/* An in-progress drag. The anchor is a tracked reference, so output that
 * scrolls or reflows the screen while the button is held keeps the
 * selection anchored to the text it started on instead of sliding onto
 * whatever moved into those viewport cells. Call drag_start on press, one of
 * the three update functions while the pointer moves, and drag_end on
 * release. */
bool term_selection_drag_start(Term *term, int x, int y);
bool term_selection_drag_cells(Term *term, int focus_x, int focus_y,
                               bool rectangle);
bool term_selection_drag_words(Term *term, int focus_x, int focus_y);
bool term_selection_drag_line(Term *term);
void term_selection_drag_end(Term *term);

bool term_selection_has(Term *term);

/* The selected text as UTF-8, trailing spaces of each line trimmed. The
 * caller frees the result. NULL when nothing is selected or it is empty. */
char *term_selection_text(Term *term, size_t *out_length);
/* Plain UTF-8 text of the currently visible viewport, trailing spaces
 * trimmed. Caller frees the result. NULL if empty or unavailable. */
char *term_visible_text(Term *term, size_t *out_length);

/* Plain UTF-8 text of the terminal buffer (scrollback + active screen).
 * When max_lines > 0, returns at most the last max_lines lines. Caller
 * frees the result. NULL if empty or unavailable. */
char *term_screen_text(Term *term, int max_lines, size_t *out_length);


#endif /* TERMICA_TERM_H */
