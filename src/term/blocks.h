/*
 * termica - command blocks (IP-102).
 *
 * Each pane keeps the last 512 commands its shell reported through
 * OSC 133: where the prompt, the input, the output and the end are (as
 * tracked grid references, so they follow scrolling, scrollback pruning and
 * reflow), the command line, the exit code and the timing. The renderer
 * draws a status bar beside each block and can fold its output; actions
 * copy or rerun it.
 *
 * Strict C23.
 */
#ifndef TERMICA_BLOCKS_H
#define TERMICA_BLOCKS_H

#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BLOCKS_MAX         512
#define BLOCK_COMMAND_MAX  1024

typedef enum BlockState : uint8_t {
    BLOCK_PROMPT = 0,   /* 133;A seen, waiting for input       */
    BLOCK_INPUT,        /* 133;B: the user is typing           */
    BLOCK_RUNNING,      /* 133;C: the command is running       */
    BLOCK_DONE,         /* 133;D: finished                     */
} BlockState;

typedef struct Block {
    uint64_t              id;
    BlockState            state;
    bool                  has_exit;
    int32_t               exit_code;
    bool                  folded;
    bool                  command_from_shell; /* cmdline_url, not grid text */
    bool                  command_truncated;  /* cut at 1 KiB: never rerun   */
    uint64_t              started_ms, ended_ms;
    GhosttyTrackedGridRef prompt;   /* 133;A */
    GhosttyTrackedGridRef input;    /* 133;B */
    GhosttyTrackedGridRef output;   /* 133;C */
    GhosttyTrackedGridRef end;      /* 133;D */
    char                  command[BLOCK_COMMAND_MAX];
} Block;

typedef struct TermBlocks {
    Block   *ring;           /* BLOCKS_MAX entries, allocated on first use */
    int      head;           /* index of the oldest                          */
    int      count;
    uint64_t next_id;
    uint32_t finished;       /* bumped on every 133;D that ends a command    */
} TermBlocks;

/* Screen rows (the scrollbar's row space) of a block. `output_first` is
 * past `last` when the command printed nothing. False when the block has
 * left the scrollback. */
typedef struct BlockRows {
    uint64_t prompt;
    uint64_t output_first;
    uint64_t last;
    bool     has_output_start;
} BlockRows;

/* ---- display (folding) ---------------------------------------------------
 * Folding a block hides its output rows behind one summary row; the rows
 * above slide down to fill the window, so a fold near the prompt shows
 * more history. The renderer draws display row d from slot[d]. */

#define FOLD_ROWS_MAX 512

typedef enum FoldSlotKind : uint8_t {
    FOLD_SLOT_EMPTY = 0,
    FOLD_SLOT_VIEWPORT,   /* a row of the viewport: viewport_row        */
    FOLD_SLOT_SCREEN,     /* a row above the viewport: screen_row        */
    FOLD_SLOT_SUMMARY,    /* the summary of folded block block_id        */
} FoldSlotKind;

typedef struct FoldSlot {
    FoldSlotKind kind;
    int          viewport_row;
    uint64_t     screen_row;
    uint64_t     block_id;
} FoldSlot;

typedef struct FoldView {
    bool     active;
    uint32_t pane_id;
    int      rows;
    FoldSlot slot[FOLD_ROWS_MAX];
    int      display_of[FOLD_ROWS_MAX];   /* viewport row -> display row, -1 hidden */
} FoldView;

typedef struct FoldRange {
    uint64_t first, last;     /* hidden screen rows */
    uint64_t block_id;
} FoldRange;

/* Fill `view` for a viewport of `rows` rows whose top is screen row `top`,
 * with folded ranges sorted by first row. Pure; unit tested. */
void fold_layout(FoldView *view, uint64_t top, int rows, const FoldRange *ranges,
                 int range_count);

void blocks_free(TermBlocks *b);

/* The n-th newest block (0 = newest), or nullptr. */
Block *blocks_newest(TermBlocks *b, int n);
Block *blocks_find(TermBlocks *b, uint64_t id);

/* OSC 133 edges, with the cursor's position at that moment (active-area
 * coordinates, as the semantic prompt callback sees it). */
void blocks_prompt_start(TermBlocks *b, GhosttyTerminal t, int cx, int cy, uint64_t now_ms);
void blocks_input_start(TermBlocks *b, GhosttyTerminal t, int cx, int cy);
/* command may be empty; the caller fills the grid text afterwards. */
Block *blocks_output_start(TermBlocks *b, GhosttyTerminal t, int cx, int cy,
                           const char *command, size_t command_len, uint64_t now_ms);
Block *blocks_command_end(TermBlocks *b, GhosttyTerminal t, int cx, int cy,
                          bool has_exit, int32_t exit_code, uint64_t now_ms);

bool blocks_rows(const Block *block, uint64_t screen_total, BlockRows *out);

/* The point of a tracked reference in screen coordinates. */
bool blocks_ref_point(GhosttyTrackedGridRef ref, int *x, uint64_t *y);

#endif /* TERMICA_BLOCKS_H */
