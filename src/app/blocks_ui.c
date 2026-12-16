/*
 * termica - command blocks on screen (IP-102). See blocks_ui.h.
 *
 * Strict C23.
 */
#include "blocks_ui.h"

#include "app.h"
#include "chrome.h"
#include "toast.h"
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK_COPY_MAX (8u * 1024u * 1024u)

static const char *const button_labels[BLOCK_BUTTON_COUNT] = {
    N_("cmd"), N_("out"), N_("all"), N_("rerun"), N_("fold"),
};

/* Columns a UTF-8 label takes (one per code point). */
static size_t utf8_cols(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

static Session *focused_session(App *app)
{
    return app_active_session(app);
}

/* ---- text ------------------------------------------------------------------ */

char *blocks_ui_output_text(Session *s, const Block *block)
{
    GhosttyTerminalScrollbar bar = { 0 };
    BlockRows rows;

    if (!s || !block || !term_scrollbar(&s->term, &bar) ||
        !blocks_rows(block, bar.total, &rows) || rows.last < rows.output_first)
        return nullptr;
    return term_screen_range_text(&s->term, rows.output_first, 0, rows.last, BLOCK_COPY_MAX);
}

char *blocks_ui_all_text(Session *s, const Block *block)
{
    char *output = blocks_ui_output_text(s, block);
    size_t n = strlen(block->command) + (output ? strlen(output) : 0) + 4;
    char *all = (char *)malloc(n);

    if (all)
        snprintf(all, n, "%s%s%s", block->command, output && output[0] ? "\n" : "",
                 output ? output : "");
    free(output);
    return all;
}

/* Copies text, or says it is empty; both messages are whole sentences so
 * they translate (IP-302). */
static void copy_text(const char *text, const char *copied, const char *empty)
{
    if (!text || !text[0]) {
        toast_show(TOAST_WARNING, empty);
        return;
    }
    SDL_SetClipboardText(text);
    toast_show(TOAST_INFO, copied);
}

/* ---- finding blocks ---------------------------------------------------------- */

static Block *last_done(TermBlocks *b, bool failed_only)
{
    for (int i = 0; i < b->count; i++) {
        Block *block = blocks_newest(b, i);

        if (block->state != BLOCK_DONE)
            continue;
        if (failed_only && !(block->has_exit && block->exit_code != 0))
            continue;
        return block;
    }
    return nullptr;
}

static void rerun(App *app, Session *s, const Block *block)
{
    if (!block || !block->command[0]) {
        toast_show(TOAST_WARNING, TR("No command to run again"));
        return;
    }
    if (block->command_truncated) {
        toast_show(TOAST_WARNING, TR("Not running: the command is longer than 1 KiB and was cut"));
        return;
    }
    if (term_alternate_screen(&s->term)) {
        toast_show(TOAST_WARNING, TR("Not running: a full-screen program is open"));
        return;
    }
    {
        Block *newest = blocks_newest(&s->term.blocks, 0);

        if (newest && newest->state == BLOCK_RUNNING) {
            toast_show(TOAST_WARNING, TR("Not running: a command is still running"));
            return;
        }
    }
    if (strchr(block->command, '\n') || strchr(block->command, '\r')) {
        /* More than one line runs several commands: the paste guard shows
         * them first. */
        session_paste_guarded(s, app->window, block->command);
        return;
    }
    session_jump_to_bottom(s);
    session_send(s, block->command, strlen(block->command));
    session_send(s, "\r", 1);
}

/* ---- folding ------------------------------------------------------------------ */

static int fold_ranges(Session *s, uint64_t total, FoldRange *out, int max)
{
    TermBlocks *b = &s->term.blocks;
    int n = 0;

    /* Oldest first, so the ranges come out sorted. */
    for (int i = b->count - 1; i >= 0 && n < max; i--) {
        Block *block = blocks_newest(b, i);
        BlockRows rows;

        if (!block->folded || block->state != BLOCK_DONE ||
            !blocks_rows(block, total, &rows) || rows.last < rows.output_first)
            continue;
        if (n > 0 && rows.output_first <= out[n - 1].last)
            continue;   /* overlapping after a reflow: skip */
        out[n].first = rows.output_first;
        out[n].last = rows.last;
        out[n].block_id = block->id;
        n++;
    }
    return n;
}

const FoldView *blocks_ui_prepare(App *app, Session *s, int rows)
{
    BlocksUiState *ui = &app->blocks_ui;
    GhosttyTerminalScrollbar bar = { 0 };
    FoldRange ranges[64];
    int n;

    ui->view.active = false;
    /* Folding is part of the on-screen blocks (terminal.command_blocks). */
    if (!app->settings.command_blocks)
        return nullptr;
    if (!s || rows <= 0 || term_alternate_screen(&s->term) || !term_scrollbar(&s->term, &bar))
        return nullptr;
    n = fold_ranges(s, bar.total, ranges, (int)SDL_arraysize(ranges));
    /* Only folds that end at or above the bottom of the screen matter. */
    while (n > 0 && ranges[n - 1].first >= bar.offset + (uint64_t)rows)
        n--;
    if (n == 0)
        return nullptr;
    fold_layout(&ui->view, bar.offset, rows, ranges, n);
    ui->view_top = bar.offset;
    return ui->view.active ? &ui->view : nullptr;
}

int blocks_ui_viewport_row(const App *app, int display_row)
{
    const FoldView *view = &app->blocks_ui.view;

    if (!view->active)
        return display_row;
    if (display_row < 0 || display_row >= view->rows)
        return -1;
    return view->slot[display_row].kind == FOLD_SLOT_VIEWPORT
        ? view->slot[display_row].viewport_row : -1;
}

/* The screen row shown on display row d, or false for an empty row. */
static bool shown_row(const App *app, uint64_t top, int d, uint64_t *y)
{
    const FoldView *view = &app->blocks_ui.view;

    if (!view->active) {
        *y = top + (uint64_t)d;
        return true;
    }
    if (d >= view->rows || view->slot[d].kind == FOLD_SLOT_EMPTY)
        return false;
    *y = view->slot[d].screen_row;
    return true;
}

static void fold_successful(Session *s, bool fold)
{
    TermBlocks *b = &s->term.blocks;
    int changed = 0;

    for (int i = 0; i < b->count; i++) {
        Block *block = blocks_newest(b, i);
        bool ok = block->state == BLOCK_DONE && (!block->has_exit || block->exit_code == 0);

        if (fold ? (ok && !block->folded) : block->folded) {
            block->folded = fold;
            changed++;
        }
    }
    if (!changed)
        toast_show(TOAST_INFO, fold ? TR("No successful command output to fold") : TR("Nothing is folded"));
}

/* ---- actions ------------------------------------------------------------------ */

bool blocks_ui_action(App *app, KeyAction action)
{
    Session *s = focused_session(app);
    Block *block;
    char *text;

    switch (action) {
    case KEY_ACTION_PREV_PROMPT:
    case KEY_ACTION_NEXT_PROMPT:
        if (s)
            term_scroll_prompt(&s->term, action == KEY_ACTION_PREV_PROMPT ? -1 : 1);
        break;
    case KEY_ACTION_COPY_LAST_COMMAND:
        if (!s)
            break;
        block = last_done(&s->term.blocks, false);
        copy_text(block ? block->command : nullptr, TR("Copied the last command"),
                  TR("Nothing to copy: the last command is empty"));
        break;
    case KEY_ACTION_COPY_LAST_OUTPUT:
        if (!s)
            break;
        text = blocks_ui_output_text(s, last_done(&s->term.blocks, false));
        copy_text(text, TR("Copied the last command's output"),
                  TR("Nothing to copy: the last command's output is empty"));
        free(text);
        break;
    case KEY_ACTION_COPY_LAST_FAILURE:
        if (!s)
            break;
        block = last_done(&s->term.blocks, true);
        if (!block) {
            toast_show(TOAST_INFO, TR("No failed command"));
            break;
        }
        text = blocks_ui_all_text(s, block);
        copy_text(text, TR("Copied the failed command and its output"),
                  TR("Nothing to copy: the failed command and its output are empty"));
        free(text);
        break;
    case KEY_ACTION_RERUN_LAST_COMMAND:
        if (s)
            rerun(app, s, last_done(&s->term.blocks, false));
        break;
    case KEY_ACTION_FOLD_SUCCESSFUL:
    case KEY_ACTION_UNFOLD_ALL:
        if (!app->settings.command_blocks) {
            toast_show(TOAST_INFO, TR("Folding needs command blocks: set config.terminal.command_blocks = true"));
            break;
        }
        if (s)
            fold_successful(s, action == KEY_ACTION_FOLD_SUCCESSFUL);
        break;
    default:
        return false;
    }
    app->needs_redraw = true;
    return true;
}

/* ---- drawing -------------------------------------------------------------------- */

static SDL_Color block_color(const Block *block)
{
    if (block->state == BLOCK_RUNNING)
        return (SDL_Color){ 97, 175, 239, 255 };
    if (block->state != BLOCK_DONE || !block->has_exit)
        return (SDL_Color){ 128, 128, 128, 200 };
    return block->exit_code == 0 ? (SDL_Color){ 80, 200, 120, 255 }
                                 : (SDL_Color){ 230, 85, 85, 255 };
}

static void format_duration(uint64_t ms, char *out, size_t size)
{
    if (ms < 1000)
        snprintf(out, size, "%llu ms", (unsigned long long)ms);
    else if (ms < 60000)
        snprintf(out, size, "%.1f s", (double)ms / 1000.0);
    else
        snprintf(out, size, "%llum %llus", (unsigned long long)(ms / 60000),
                 (unsigned long long)(ms / 1000 % 60));
}

/* glyphs_draw_text draws one cell's grapheme: draw a line cell by cell. */
static void draw_cells(App *app, const char *text, float x, float y, SDL_Color color)
{
    float cw = (float)app->glyphs.cell_width;

    for (const char *p = text; *p;) {
        size_t n = 1;

        while (p[n] && ((unsigned char)p[n] & 0xC0) == 0x80)
            n++;
        if (*p != ' ')
            glyphs_draw_text(&app->glyphs, p, n, x, y, false, false, color);
        x += cw;
        p += n;
    }
}

static void summary_text(const Block *block, const BlockRows *rows, char *out, size_t size)
{
    char duration[32] = "";
    char exit_text[32] = "";
    uint64_t lines = rows->last - rows->output_first + 1;

    if (block->ended_ms >= block->started_ms)
        format_duration(block->ended_ms - block->started_ms, duration, sizeof duration);
    if (block->has_exit)
        snprintf(exit_text, sizeof exit_text, TR(" \xC2\xB7 exit %d"), block->exit_code);
    snprintf(out, size, TRN(lines, "\xE2\x96\xB8 %llu line%s%s%s", "\xE2\x96\xB8 %llu lines%s%s%s"),
             (unsigned long long)lines, exit_text, duration[0] ? " \xC2\xB7 " : "", duration);
}

void blocks_ui_draw(App *app, Session *s, float grid_left, float grid_top, int columns,
                    int rows)
{
    BlocksUiState *ui = &app->blocks_ui;
    GhosttyTerminalScrollbar bar = { 0 };
    TermBlocks *b;
    float cw = (float)app->glyphs.cell_width;
    float ch = (float)app->glyphs.cell_height;
    int pointer_row = -1;

    ui->buttons_shown = false;
    ui->summary_count = 0;
    ui->hover_id = 0;
    /* IP-102 visuals are opt-in: the block model, prompt jumps, copy and
     * rerun actions and the Lua API work without them. */
    if (!app->settings.command_blocks)
        return;
    if (!s || cw <= 0 || ch <= 0 ||
        term_alternate_screen(&s->term) || !term_scrollbar(&s->term, &bar))
        return;
    b = &s->term.blocks;
    if (app->link_pointer_valid && app->link_pointer_y >= grid_top &&
        app->link_pointer_x >= grid_left - 6.0f &&
        app->link_pointer_x < grid_left + (float)columns * cw)
        pointer_row = (int)((app->link_pointer_y - grid_top) / ch);

    /* The topmost screen row on display: with folds, history slides in. */
    uint64_t visible_top = bar.offset;

    for (int d = 0; d < rows; d++) {
        uint64_t y;

        if (shown_row(app, bar.offset, d, &y)) {
            visible_top = y;
            break;
        }
    }

    for (int i = 0; i < b->count; i++) {
        Block *block = blocks_newest(b, i);
        BlockRows br;
        int first = -1, last = -1;

        if (block->state < BLOCK_RUNNING || !blocks_rows(block, bar.total, &br))
            continue;
        if (br.last < visible_top)
            break;   /* this block and all older ones are above the screen */
        /* The display rows this block covers: one pass over the screen,
         * however long the output is. */
        for (int d = 0; d < rows; d++) {
            uint64_t y;

            if (!shown_row(app, bar.offset, d, &y) || y < br.prompt || y > br.last)
                continue;
            if (first < 0)
                first = d;
            last = d;
        }
        if (first < 0)
            continue;
        chrome_fill_rect(app->renderer, grid_left - 5.0f, grid_top + (float)first * ch,
                         3.0f, (float)(last - first + 1) * ch, block_color(block));

        /* The summary row of a folded block. */
        if (block->folded && ui->view.active) {
            for (int d = 0; d < ui->view.rows; d++) {
                const FoldSlot *slot = &ui->view.slot[d];
                char text[128];
                const ColorRgb *f = &app->settings.colors.foreground;
                SDL_Color fg = { f->r, f->g, f->b, 200 };

                if (slot->kind != FOLD_SLOT_SUMMARY || slot->block_id != block->id)
                    continue;
                summary_text(block, &br, text, sizeof text);
                chrome_fill_rect(app->renderer, grid_left, grid_top + (float)d * ch,
                                 (float)columns * cw, ch,
                                 (SDL_Color){ f->r, f->g, f->b, 24 });
                draw_cells(app, text, grid_left + cw, grid_top + (float)d * ch, fg);
                if (ui->summary_count < (int)SDL_arraysize(ui->summary)) {
                    ui->summary[ui->summary_count] = (SDL_FRect){ grid_left,
                        grid_top + (float)d * ch, (float)columns * cw, ch };
                    ui->summary_id[ui->summary_count++] = block->id;
                }
            }
        }

        /* Hover buttons on the block's first row. */
        if (block->state == BLOCK_DONE && pointer_row >= first && pointer_row <= last &&
            !ui->buttons_shown) {
            float x = grid_left + (float)columns * cw;
            float y = grid_top + (float)first * ch;
            SDL_Color bg = { 40, 44, 52, 230 };
            SDL_Color fg = { 220, 220, 220, 255 };

            ui->hover_id = block->id;
            for (int k = BLOCK_BUTTON_COUNT - 1; k >= 0; k--) {
                const char *label = TR(k == BLOCK_BUTTON_FOLD && block->folded ? N_("unfold")
                                                                               : button_labels[k]);
                float w = (float)(utf8_cols(label) + 2) * cw;

                x -= w + 2.0f;
                ui->buttons[k] = (SDL_FRect){ x, y, w, ch };
                chrome_fill_rect(app->renderer, x, y, w, ch, bg);
                draw_cells(app, label, x + cw, y, fg);
            }
            ui->buttons_shown = true;
        }
    }
}

static bool in_rect(const SDL_FRect *r, float x, float y)
{
    return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

bool blocks_ui_mouse_down(App *app, float x, float y)
{
    BlocksUiState *ui = &app->blocks_ui;
    Session *s = focused_session(app);
    Block *block;
    char *text;

    if (!s)
        return false;
    if (ui->buttons_shown && (block = blocks_find(&s->term.blocks, ui->hover_id))) {
        for (int k = 0; k < BLOCK_BUTTON_COUNT; k++) {
            if (!in_rect(&ui->buttons[k], x, y))
                continue;
            switch ((BlockButton)k) {
            case BLOCK_BUTTON_COMMAND:
                copy_text(block->command, TR("Copied the command"),
                  TR("Nothing to copy: the command is empty"));
                break;
            case BLOCK_BUTTON_OUTPUT:
                text = blocks_ui_output_text(s, block);
                copy_text(text, TR("Copied the output"), TR("Nothing to copy: the output is empty"));
                free(text);
                break;
            case BLOCK_BUTTON_ALL:
                text = blocks_ui_all_text(s, block);
                copy_text(text, TR("Copied the command and its output"),
                  TR("Nothing to copy: the command and its output are empty"));
                free(text);
                break;
            case BLOCK_BUTTON_RERUN:
                rerun(app, s, block);
                break;
            case BLOCK_BUTTON_FOLD:
            default:
                block->folded = !block->folded;
                break;
            }
            app->needs_redraw = true;
            return true;
        }
    }
    for (int i = 0; i < ui->summary_count; i++) {
        if (in_rect(&ui->summary[i], x, y) &&
            (block = blocks_find(&s->term.blocks, ui->summary_id[i]))) {
            block->folded = false;
            app->needs_redraw = true;
            return true;
        }
    }
    return false;
}
