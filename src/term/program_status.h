/*
 * termica - program status records (IP-101, OSC 7501).
 *
 * libghostty-vt parses OSC 7501 reports and hands each one over; keeping
 * them is the application's job. This is that store, one per pane: up to
 * PROGRAM_STATUS_MAX records keyed by id, following the rules in the
 * libghostty header (a report replaces its record, a clear removes a subtree,
 * a record without an app inherits its ancestor's, the oldest update is
 * evicted at the cap). Text is sanitised once, when stored, so every reader
 * sees the same clean string. Pure model: no SDL and no terminal, so it is
 * unit tested on its own.
 *
 * Strict C23.
 */
#ifndef TERMICA_PROGRAM_STATUS_H
#define TERMICA_PROGRAM_STATUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROGRAM_STATUS_MAX         64
#define PROGRAM_STATUS_ID_MAX      132   /* the spec allows 128 bytes */
#define PROGRAM_STATUS_APP_MAX     64
#define PROGRAM_STATUS_TITLE_MAX   128
#define PROGRAM_STATUS_MESSAGE_MAX 256

/* The values match GhosttyProgramStatusState and GhosttyProgramStatusKind. */
enum {
    PROGRAM_STATUS_IDLE    = 0,
    PROGRAM_STATUS_WORKING = 1,
    PROGRAM_STATUS_DONE    = 2,
    PROGRAM_STATUS_BLOCKED = 3,
    PROGRAM_STATUS_ERROR   = 4,
    PROGRAM_STATUS_STATE_COUNT
};

enum {
    PROGRAM_STATUS_KIND_NONE       = 0,
    PROGRAM_STATUS_KIND_PERMISSION = 1,
    PROGRAM_STATUS_KIND_QUESTION   = 2,
    PROGRAM_STATUS_KIND_AUTH       = 3,
};

/* `raised` bits: a record entered this state since the bits were taken. */
#define PROGRAM_STATUS_RAISED(state) ((uint8_t)(1u << (state)))

typedef struct ProgramStatusRecord {
    char     id[PROGRAM_STATUS_ID_MAX];       /* "" is the program itself */
    char     app[PROGRAM_STATUS_APP_MAX];     /* as sent; may be empty     */
    char     title[PROGRAM_STATUS_TITLE_MAX];
    char     message[PROGRAM_STATUS_MESSAGE_MAX];
    uint8_t  state;                           /* PROGRAM_STATUS_*          */
    uint8_t  kind;                            /* PROGRAM_STATUS_KIND_*     */
    int8_t   progress;                        /* 0..100, or -1             */
    uint64_t updated;                         /* sequence, for eviction    */
    uint64_t updated_ms;                      /* caller's clock            */
    uint64_t message_since_ms;                /* when message last changed */
} ProgramStatusRecord;

typedef struct ProgramStatus {
    ProgramStatusRecord *records;  /* allocated on the first report */
    int      count;
    uint64_t sequence;
    bool     changed;              /* any record changed; the reader clears */
    uint8_t  raised;               /* PROGRAM_STATUS_RAISED bits; reader clears */
} ProgramStatus;

void program_status_free(ProgramStatus *ps);

/* Store a report, replacing the record with the same id. Strings need not
 * be terminated. False only when the store cannot be allocated. */
bool program_status_put(ProgramStatus *ps, const char *id, size_t id_len,
                        uint8_t state, uint8_t kind, int8_t progress,
                        const char *app, size_t app_len,
                        const char *title, size_t title_len,
                        const char *message, size_t message_len,
                        uint64_t now_ms);

/* Remove the record `id` and every record beneath it ("id/..."); an empty
 * id removes everything. True when something was removed. */
bool program_status_clear(ProgramStatus *ps, const char *id, size_t id_len);

/* A new shell prompt: remove working, blocked and idle records. */
bool program_status_prompt_started(ProgramStatus *ps);

/* The user has seen the pane, or started a new command: remove done and
 * error records. */
bool program_status_seen(ProgramStatus *ps);

/* The record's app, or its nearest ancestor's when it has none (""). */
const char *program_status_app(const ProgramStatus *ps, int index);

/* Index of the most urgent record (blocked > error > working > done >
 * idle, then the newest), or -1 when there are none. */
int program_status_top(const ProgramStatus *ps);

/* Fill `order` with record indices sorted by id; returns the count. */
int program_status_sorted(const ProgramStatus *ps, int order[PROGRAM_STATUS_MAX]);

/* "idle", "working", "done", "blocked", "error"; kinds "permission",
 * "question", "auth", or nullptr for none. */
const char *program_status_state_name(uint8_t state);
const char *program_status_kind_name(uint8_t kind);

/* Copy `len` bytes of UTF-8 into `dst` (always terminated), dropping
 * control, bidi and zero-width characters and invalid bytes, and cutting on
 * a character boundary. Returns the bytes written. */
size_t program_status_sanitize(char *dst, size_t cap, const char *src, size_t len);

/* Display helpers for $program_status. A long message either scrolls right
 * to left (marquee): it holds still for PROGRAM_STATUS_HOLD_MS, then moves
 * one column every PROGRAM_STATUS_STEP_MS, with a gap before it repeats; or
 * it is cut with an ellipsis. Columns are counted per character. */
#define PROGRAM_STATUS_HOLD_MS 1500
#define PROGRAM_STATUS_STEP_MS 180
#define PROGRAM_STATUS_GAP     3

int program_status_columns(const char *text);

/* The scroll offset in columns after `elapsed_ms`, 0 while holding. */
int program_status_marquee_offset(uint64_t elapsed_ms, int text_columns);

/* Write `text` fitted to `width` columns (0 = no limit) into `dst`. */
void program_status_fit(char *dst, size_t cap, const char *text, int width,
                        bool marquee, uint64_t elapsed_ms);

/* Self tests; returns the failure count. */
int program_status_selftest(void);

#endif /* TERMICA_PROGRAM_STATUS_H */
