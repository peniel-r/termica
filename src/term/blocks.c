/*
 * termica - command blocks (IP-102). See blocks.h.
 *
 * Strict C23.
 */
#include "blocks.h"

#include <stdlib.h>
#include <string.h>

static void free_ref(GhosttyTrackedGridRef *ref)
{
    if (*ref) {
        ghostty_tracked_grid_ref_free(*ref);
        *ref = nullptr;
    }
}

static void block_clear(Block *block)
{
    free_ref(&block->prompt);
    free_ref(&block->input);
    free_ref(&block->output);
    free_ref(&block->end);
    memset(block, 0, sizeof *block);
}

void blocks_free(TermBlocks *b)
{
    if (!b)
        return;
    for (int i = 0; b->ring && i < b->count; i++)
        block_clear(&b->ring[(b->head + i) % BLOCKS_MAX]);
    free(b->ring);
    memset(b, 0, sizeof *b);
}

Block *blocks_newest(TermBlocks *b, int n)
{
    if (!b || !b->ring || n < 0 || n >= b->count)
        return nullptr;
    return &b->ring[(b->head + b->count - 1 - n) % BLOCKS_MAX];
}

Block *blocks_find(TermBlocks *b, uint64_t id)
{
    for (int i = 0; b && i < b->count; i++) {
        Block *block = blocks_newest(b, i);

        if (block->id == id)
            return block;
    }
    return nullptr;
}

static GhosttyTrackedGridRef track(GhosttyTerminal t, int cx, int cy)
{
    GhosttyTrackedGridRef ref = nullptr;
    GhosttyPoint point = { 0 };

    if (!t || cx < 0 || cy < 0)
        return nullptr;
    point.tag = GHOSTTY_POINT_TAG_ACTIVE;
    point.value.coordinate.x = (uint16_t)cx;
    point.value.coordinate.y = (uint32_t)cy;
    if (ghostty_terminal_grid_ref_track(t, point, &ref) != GHOSTTY_SUCCESS)
        return nullptr;
    return ref;
}

static Block *push(TermBlocks *b)
{
    Block *block;

    if (!b->ring) {
        b->ring = (Block *)calloc(BLOCKS_MAX, sizeof *b->ring);
        if (!b->ring)
            return nullptr;
    }
    if (b->count == BLOCKS_MAX) {
        block_clear(&b->ring[b->head]);
        b->head = (b->head + 1) % BLOCKS_MAX;
        b->count--;
    }
    block = &b->ring[(b->head + b->count) % BLOCKS_MAX];
    memset(block, 0, sizeof *block);
    block->id = ++b->next_id;
    b->count++;
    return block;
}

void blocks_prompt_start(TermBlocks *b, GhosttyTerminal t, int cx, int cy, uint64_t now_ms)
{
    Block *last = blocks_newest(b, 0);
    Block *block;

    /* A command that never reported its end is over once a prompt shows. */
    if (last && last->state == BLOCK_RUNNING) {
        last->state = BLOCK_DONE;
        last->ended_ms = now_ms;
        free_ref(&last->end);
        last->end = track(t, 0, cy);
        b->finished++;
    }
    /* A prompt that never ran a command (Enter on an empty line, Ctrl+C)
     * is reused rather than kept as an empty block. */
    if (last && (last->state == BLOCK_PROMPT || last->state == BLOCK_INPUT)) {
        uint64_t id = last->id;

        block_clear(last);
        last->id = id;
        block = last;
    } else {
        block = push(b);
        if (!block)
            return;
    }
    block->state = BLOCK_PROMPT;
    block->started_ms = now_ms;
    block->prompt = track(t, 0, cy);
}

void blocks_input_start(TermBlocks *b, GhosttyTerminal t, int cx, int cy)
{
    Block *block = blocks_newest(b, 0);

    if (!block || block->state != BLOCK_PROMPT)
        return;
    block->state = BLOCK_INPUT;
    free_ref(&block->input);
    block->input = track(t, cx, cy);
}

Block *blocks_output_start(TermBlocks *b, GhosttyTerminal t, int cx, int cy,
                           const char *command, size_t command_len, uint64_t now_ms)
{
    Block *block = blocks_newest(b, 0);

    if (!block || (block->state != BLOCK_PROMPT && block->state != BLOCK_INPUT)) {
        /* Output without a prompt (integration loaded mid-session). */
        block = push(b);
        if (!block)
            return nullptr;
        block->prompt = track(t, 0, cy);
    }
    block->state = BLOCK_RUNNING;
    block->started_ms = now_ms;
    free_ref(&block->output);
    block->output = track(t, cx, cy);
    if (command && command_len) {
        size_t n = command_len < sizeof block->command - 1 ? command_len
                                                           : sizeof block->command - 1;

        /* Never end inside a UTF-8 sequence. */
        while (n > 0 && n < command_len && ((unsigned char)command[n] & 0xC0) == 0x80)
            n--;
        memcpy(block->command, command, n);
        block->command[n] = '\0';
        block->command_from_shell = true;
        block->command_truncated = n < command_len;
    }
    return block;
}

Block *blocks_command_end(TermBlocks *b, GhosttyTerminal t, int cx, int cy,
                          bool has_exit, int32_t exit_code, uint64_t now_ms)
{
    Block *block = blocks_newest(b, 0);

    if (!block || block->state != BLOCK_RUNNING)
        return nullptr;
    block->state = BLOCK_DONE;
    block->has_exit = has_exit;
    block->exit_code = exit_code;
    block->ended_ms = now_ms;
    free_ref(&block->end);
    block->end = track(t, cx, cy);
    b->finished++;
    return block;
}

void fold_layout(FoldView *view, uint64_t top, int rows, const FoldRange *ranges,
                 int range_count)
{
    int64_t y = (int64_t)top + rows - 1;
    int r = range_count - 1;

    view->active = range_count > 0;
    view->rows = rows < FOLD_ROWS_MAX ? rows : FOLD_ROWS_MAX;
    for (int i = 0; i < view->rows; i++)
        view->display_of[i] = -1;
    /* Fill from the bottom up: the prompt stays where it is. */
    for (int d = view->rows - 1; d >= 0; d--) {
        FoldSlot *slot = &view->slot[d];

        while (r >= 0 && ranges[r].first > (uint64_t)(y < 0 ? 0 : y))
            r--;
        if (y < 0) {
            slot->kind = FOLD_SLOT_EMPTY;
            continue;
        }
        if (r >= 0 && (uint64_t)y >= ranges[r].first && (uint64_t)y <= ranges[r].last) {
            slot->kind = FOLD_SLOT_SUMMARY;
            slot->block_id = ranges[r].block_id;
            slot->screen_row = ranges[r].first;
            y = (int64_t)ranges[r].first - 1;
            r--;
            continue;
        }
        slot->screen_row = (uint64_t)y;
        if ((uint64_t)y >= top && (uint64_t)y < top + (uint64_t)rows) {
            slot->kind = FOLD_SLOT_VIEWPORT;
            slot->viewport_row = (int)((uint64_t)y - top);
            view->display_of[slot->viewport_row] = d;
        } else {
            slot->kind = FOLD_SLOT_SCREEN;
        }
        y--;
    }
}

bool blocks_ref_point(GhosttyTrackedGridRef ref, int *x, uint64_t *y)
{
    GhosttyPointCoordinate point;

    if (!ref || !ghostty_tracked_grid_ref_has_value(ref) ||
        ghostty_tracked_grid_ref_point(ref, GHOSTTY_POINT_TAG_SCREEN, &point) !=
            GHOSTTY_SUCCESS)
        return false;
    if (x)
        *x = point.x;
    if (y)
        *y = point.y;
    return true;
}

bool blocks_rows(const Block *block, uint64_t screen_total, BlockRows *out)
{
    int x = 0;
    uint64_t y = 0;

    memset(out, 0, sizeof *out);
    if (!block || !blocks_ref_point(block->prompt, nullptr, &out->prompt))
        return false;
    out->last = out->prompt;
    if (blocks_ref_point(block->input, nullptr, &y) && y > out->last)
        out->last = y;
    if (blocks_ref_point(block->output, &x, &y)) {
        out->has_output_start = true;
        /* Shells send C either at the end of the input line (before the
         * newline) or at the start of the first output line. */
        out->output_first = x > 0 ? y + 1 : y;
        if (y > out->last)
            out->last = y;
    } else {
        out->output_first = out->last + 1;
    }
    if (block->state == BLOCK_DONE && blocks_ref_point(block->end, &x, &y)) {
        uint64_t end_row = x == 0 && y > 0 ? y - 1 : y;

        if (end_row > out->last)
            out->last = end_row;
    } else if (block->state == BLOCK_RUNNING && screen_total > 0) {
        out->last = screen_total - 1;
    }
    return true;
}
