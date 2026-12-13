/*
 * termica - copy mode motions and hint labels (IP-105).
 *
 * Pure: vi-style cursor motions over a grid read through a callback, and
 * the scanner and labels for hint mode. No SDL and no terminal, so both
 * are unit tested.
 *
 * Strict C23.
 */
#ifndef TERMICA_COPY_MOTION_H
#define TERMICA_COPY_MOTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COPY_MAX_COLUMNS 1024

typedef struct CopyGrid {
    int      columns;
    uint64_t total;   /* rows in the screen (scrollback + active area) */
    uint64_t top;     /* first row of the viewport                     */
    int      rows;    /* viewport rows                                  */
    /* Code points of row y, 0 for an empty cell; returns the count. */
    int    (*row)(void *ctx, uint64_t y, uint32_t *cells, int max);
    void    *ctx;
} CopyGrid;

typedef struct CopyCursor {
    int      x;
    uint64_t y;
} CopyCursor;

typedef enum CopyMotion {
    COPY_LEFT, COPY_RIGHT, COPY_UP, COPY_DOWN,
    COPY_WORD_NEXT, COPY_WORD_PREV, COPY_WORD_END,
    COPY_LINE_START, COPY_LINE_FIRST_NONBLANK, COPY_LINE_END,
    COPY_TOP, COPY_BOTTOM,
    COPY_VIEW_TOP, COPY_VIEW_MIDDLE, COPY_VIEW_BOTTOM,
    COPY_HALF_UP, COPY_HALF_DOWN,
} CopyMotion;

void copy_motion(const CopyGrid *g, CopyCursor *c, CopyMotion m, int count);

/* The viewport top that keeps the cursor visible, moving as little as
 * possible from g->top. */
uint64_t copy_follow(const CopyGrid *g, const CopyCursor *c);

/* ---- hints --------------------------------------------------------------- */

typedef enum HintKind : uint8_t {
    HINT_URL = 0,
    HINT_PATH,
    HINT_HASH,     /* git commit hash, 7 to 40 hex digits */
    HINT_UUID,
    HINT_IP,       /* IPv4, optionally with :port         */
} HintKind;

typedef struct HintMatch {
    size_t   begin, end;   /* bytes in the scanned text */
    HintKind kind;
} HintMatch;

/* Matches in one line of text, left to right, not overlapping. */
int hints_scan(const char *text, size_t length, HintMatch *out, int max);

/* Labels from the home row, all the same length (1, 2 or 3 letters), so no
 * label is a prefix of another. Returns the label length. */
int hints_labels(int count, char (*out)[4]);

/* ---- overlay state (kept in App) ----------------------------------------- */

typedef enum CopyVisual : uint8_t {
    COPY_VISUAL_NONE = 0,
    COPY_VISUAL_CHAR,
    COPY_VISUAL_LINE,
    COPY_VISUAL_BLOCK,
} CopyVisual;

typedef struct CopyModeState {
    bool       active;
    uint32_t   pane_id;
    CopyCursor cursor;        /* screen coordinates */
    CopyCursor anchor;
    CopyVisual visual;
    bool       pending_g;     /* first g of gg      */
    int        count;         /* numeric prefix     */
} CopyModeState;

#define HINTS_MAX      128
#define HINT_TEXT_MAX  512

typedef struct HintItem {
    int      x, y;            /* viewport cell of the first character */
    HintKind kind;
    char     label[4];
    char     text[HINT_TEXT_MAX];
} HintItem;

typedef struct HintState {
    bool     active;
    uint32_t pane_id;
    int      count;
    char     typed[4];
    HintItem items[HINTS_MAX];
} HintState;

int copy_motion_selftest(void);

#endif /* TERMICA_COPY_MOTION_H */
