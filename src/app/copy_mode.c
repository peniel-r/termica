/*
 * termica - copy mode and hints overlays (IP-105). See copy_mode.h.
 *
 * Strict C23.
 */
#include "copy_mode.h"

#include "chrome.h"
#include "hyperlink.h"
#include "input.h"
#include "pathlink_open.h"
#include "toast.h"
#include "i18n.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- shared --------------------------------------------------------------- */

static Session *active_session_for(App *app, uint32_t pane_id)
{
    Pane *pane = layout_active_pane(&app->layout);

    if (!pane || pane->id != pane_id)
        return nullptr;
    return pane->session;
}

static uint32_t active_pane_id(App *app)
{
    Pane *pane = layout_active_pane(&app->layout);

    return pane ? pane->id : 0;
}

static bool viewport_cell_rect(const App *app, int x, int y, SDL_FRect *r)
{
    if (x < 0 || y < 0 || x >= app->columns || y >= app->rows)
        return false;
    r->x = (float)app->grid_left + (float)(x * app->glyphs.cell_width);
    r->y = (float)app->grid_top + (float)(y * app->glyphs.cell_height);
    r->w = (float)app->glyphs.cell_width;
    r->h = (float)app->glyphs.cell_height;
    return true;
}

static void draw_badge(App *app, const char *text, SDL_Color bg, SDL_Color fg)
{
    float cw = (float)app->glyphs.cell_width;
    float w = (float)(strlen(text) + 2) * cw;
    float x = (float)app->grid_left + (float)(app->columns * app->glyphs.cell_width) - w;
    float y = (float)app->grid_top;

    chrome_fill_rect(app->renderer, x, y, w, (float)app->glyphs.cell_height, bg);
    glyphs_draw_text(&app->glyphs, text, strlen(text), x + cw, y, true, false, fg);
}

/* ---- copy mode ------------------------------------------------------------ */

static int grid_row(void *ctx, uint64_t y, uint32_t *cells, int max)
{
    return term_screen_row_cells((Term *)ctx, y, cells, max, nullptr);
}

static bool make_grid(Session *s, CopyGrid *g)
{
    GhosttyTerminalScrollbar bar = { 0 };

    if (!term_scrollbar(&s->term, &bar) || bar.total == 0)
        return false;
    g->columns = s->term.columns;
    g->total = bar.total;
    g->top = bar.offset;
    g->rows = s->term.rows;
    g->row = grid_row;
    g->ctx = &s->term;
    return true;
}

static void update_selection(App *app, Session *s)
{
    CopyModeState *cm = &app->copy_mode;
    CopyCursor a = cm->anchor, f = cm->cursor;

    switch (cm->visual) {
    case COPY_VISUAL_CHAR:
        term_selection_screen(&s->term, a.x, a.y, f.x, f.y, false);
        break;
    case COPY_VISUAL_BLOCK:
        term_selection_screen(&s->term, a.x, a.y, f.x, f.y, true);
        break;
    case COPY_VISUAL_LINE:
        if (a.y <= f.y)
            term_selection_screen(&s->term, 0, a.y, s->term.columns - 1, f.y, false);
        else
            term_selection_screen(&s->term, s->term.columns - 1, a.y, 0, f.y, false);
        break;
    default:
        break;
    }
}

/* After a motion: keep the cursor in view and the selection current. */
static void settle(App *app, Session *s)
{
    CopyGrid g;

    if (make_grid(s, &g)) {
        uint64_t top = copy_follow(&g, &app->copy_mode.cursor);

        if (top != g.top && top <= UINT32_MAX)
            term_scroll_row(&s->term, (uint32_t)top);
    }
    update_selection(app, s);
    app->needs_redraw = true;
}

void copy_mode_exit(App *app)
{
    app->copy_mode.active = false;
    app->copy_mode.visual = COPY_VISUAL_NONE;
    app->needs_redraw = true;
}

void copy_mode_toggle(App *app)
{
    CopyModeState *cm = &app->copy_mode;
    Session *s;
    CopyGrid g;
    uint16_t cx = 0, cy = 0;

    if (cm->active) {
        copy_mode_exit(app);
        return;
    }
    hints_close(app);
    s = app_active_session(app);
    if (!s || !make_grid(s, &g))
        return;
    memset(cm, 0, sizeof *cm);
    cm->active = true;
    cm->pane_id = active_pane_id(app);
    if (term_viewport_at_bottom(&s->term) && s->term.handle &&
        ghostty_terminal_get(s->term.handle, GHOSTTY_TERMINAL_DATA_CURSOR_X, &cx) ==
            GHOSTTY_SUCCESS &&
        ghostty_terminal_get(s->term.handle, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cy) ==
            GHOSTTY_SUCCESS) {
        cm->cursor.x = cx < g.columns ? cx : g.columns - 1;
        cm->cursor.y = g.total - (uint64_t)g.rows + cy;
    } else {
        cm->cursor.x = 0;
        cm->cursor.y = g.top + (uint64_t)(g.rows - 1);
    }
    if (cm->cursor.y >= g.total)
        cm->cursor.y = g.total - 1;
    s->search.open = false;
    app->needs_redraw = true;
}

static void move(App *app, Session *s, CopyMotion motion)
{
    CopyGrid g;
    int count = app->copy_mode.count > 0 ? app->copy_mode.count : 1;

    app->copy_mode.count = 0;
    app->copy_mode.pending_g = false;
    if (!make_grid(s, &g))
        return;
    copy_motion(&g, &app->copy_mode.cursor, motion, count);
    settle(app, s);
}

static void start_visual(App *app, Session *s, CopyVisual kind)
{
    CopyModeState *cm = &app->copy_mode;

    if (cm->visual == kind) {
        cm->visual = COPY_VISUAL_NONE;
        term_selection_clear(&s->term);
    } else {
        if (cm->visual == COPY_VISUAL_NONE)
            cm->anchor = cm->cursor;
        cm->visual = kind;
        update_selection(app, s);
    }
    app->needs_redraw = true;
}

static void yank(App *app, Session *s)
{
    CopyModeState *cm = &app->copy_mode;

    if (cm->visual == COPY_VISUAL_NONE) {
        /* Like yy: the cursor's line. */
        cm->anchor = cm->cursor;
        cm->visual = COPY_VISUAL_LINE;
        update_selection(app, s);
    }
    if (session_copy_selection(s))
        toast_show(TOAST_INFO, TR("Copied"));
    copy_mode_exit(app);
}

/* After the find bar moves to a match, put the cursor on it. */
static void cursor_to_search_match(App *app, Session *s)
{
    GhosttyTerminalScrollbar bar = { 0 };

    if (!term_scrollbar(&s->term, &bar))
        return;
    for (int y = 0; y < s->term.rows; y++)
        for (int x = 0; x < s->term.columns; x++)
            if (search_cell(&s->search, bar.offset + (uint64_t)y, (unsigned)x) == 2) {
                app->copy_mode.cursor.x = x;
                app->copy_mode.cursor.y = bar.offset + (uint64_t)y;
                settle(app, s);
                return;
            }
}

static void jump_prompt(App *app, Session *s, int delta)
{
    GhosttyTerminalScrollbar bar = { 0 };

    term_scroll_prompt(&s->term, delta);
    if (term_scrollbar(&s->term, &bar)) {
        app->copy_mode.cursor.y = bar.offset;
        app->copy_mode.cursor.x = 0;
    }
    update_selection(app, s);
    app->needs_redraw = true;
}

bool copy_mode_text(App *app, const char *text)
{
    CopyModeState *cm = &app->copy_mode;
    Session *s;

    if (!cm->active)
        return false;
    s = active_session_for(app, cm->pane_id);
    if (!s) {
        copy_mode_exit(app);
        return false;
    }
    for (const char *p = text; p && *p; p++) {
        char c = *p;

        if ((c >= '1' && c <= '9') || (c == '0' && cm->count > 0)) {
            if (cm->count < 10000)
                cm->count = cm->count * 10 + (c - '0');
            continue;
        }
        if (c != 'g')
            cm->pending_g = false;
        switch (c) {
        case 'h': move(app, s, COPY_LEFT); break;
        case 'j': move(app, s, COPY_DOWN); break;
        case 'k': move(app, s, COPY_UP); break;
        case 'l': move(app, s, COPY_RIGHT); break;
        case 'w': move(app, s, COPY_WORD_NEXT); break;
        case 'b': move(app, s, COPY_WORD_PREV); break;
        case 'e': move(app, s, COPY_WORD_END); break;
        case '0': move(app, s, COPY_LINE_START); break;
        case '^': move(app, s, COPY_LINE_FIRST_NONBLANK); break;
        case '$': move(app, s, COPY_LINE_END); break;
        case 'G': move(app, s, COPY_BOTTOM); break;
        case 'H': move(app, s, COPY_VIEW_TOP); break;
        case 'M': move(app, s, COPY_VIEW_MIDDLE); break;
        case 'L': move(app, s, COPY_VIEW_BOTTOM); break;
        case 'g':
            if (cm->pending_g) {
                move(app, s, COPY_TOP);
            } else {
                cm->pending_g = true;
            }
            break;
        case 'v': start_visual(app, s, COPY_VISUAL_CHAR); break;
        case 'V': start_visual(app, s, COPY_VISUAL_LINE); break;
        case 'y': yank(app, s); return true;
        case '/':
            input_run_action(app, KEY_ACTION_SEARCH, -2, false);
            return true;
        case 'n':
        case 'N':
            if (s->search.length) {
                search_navigate(&s->search, &s->term, c == 'n' ? 1 : -1);
                cursor_to_search_match(app, s);
            }
            break;
        case '[': jump_prompt(app, s, -1); break;
        case ']': jump_prompt(app, s, 1); break;
        case 'q': copy_mode_exit(app); return true;
        default: break;
        }
    }
    return true;
}

bool copy_mode_key(App *app, const SDL_KeyboardEvent *event, KeyAction action)
{
    CopyModeState *cm = &app->copy_mode;
    Session *s;
    bool ctrl = (event->mod & SDL_KMOD_CTRL) != 0;

    if (!cm->active)
        return false;
    s = active_session_for(app, cm->pane_id);
    if (!s) {
        copy_mode_exit(app);
        return false;
    }
    if (action == KEY_ACTION_COPY_MODE) {
        copy_mode_exit(app);
        return true;
    }
    /* Chords that leave the pane still work. */
    if (action == KEY_ACTION_QUIT || action == KEY_ACTION_NEW_TAB ||
        action == KEY_ACTION_NEXT_TAB || action == KEY_ACTION_PREV_TAB ||
        action == KEY_ACTION_COMMAND_PALETTE || action == KEY_ACTION_NEXT_ATTENTION) {
        copy_mode_exit(app);
        return false;
    }
    switch (event->key) {
    case SDLK_ESCAPE:
        if (cm->visual != COPY_VISUAL_NONE) {
            cm->visual = COPY_VISUAL_NONE;
            term_selection_clear(&s->term);
            app->needs_redraw = true;
        } else {
            copy_mode_exit(app);
        }
        break;
    case SDLK_U: if (ctrl) move(app, s, COPY_HALF_UP); break;
    case SDLK_D: if (ctrl) move(app, s, COPY_HALF_DOWN); break;
    case SDLK_V: if (ctrl) start_visual(app, s, COPY_VISUAL_BLOCK); break;
    case SDLK_LEFT:  move(app, s, COPY_LEFT); break;
    case SDLK_RIGHT: move(app, s, COPY_RIGHT); break;
    case SDLK_UP:    move(app, s, COPY_UP); break;
    case SDLK_DOWN:  move(app, s, COPY_DOWN); break;
    case SDLK_PAGEUP:   move(app, s, COPY_HALF_UP); move(app, s, COPY_HALF_UP); break;
    case SDLK_PAGEDOWN: move(app, s, COPY_HALF_DOWN); move(app, s, COPY_HALF_DOWN); break;
    case SDLK_HOME: move(app, s, COPY_LINE_START); break;
    case SDLK_END:  move(app, s, COPY_LINE_END); break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        yank(app, s);
        break;
    default:
        break;
    }
    /* Letters, digits and symbols arrive as text. */
    app->swallow_text = false;
    return true;
}

void copy_mode_draw(App *app)
{
    CopyModeState *cm = &app->copy_mode;
    Session *s;
    GhosttyTerminalScrollbar bar = { 0 };
    SDL_FRect r;
    SDL_Color accent = { 236, 190, 90, 255 };
    SDL_Color dark = { 24, 26, 30, 255 };
    static const char *const names[] = { "COPY", "VISUAL", "V-LINE", "V-BLOCK" };

    if (!cm->active)
        return;
    s = active_session_for(app, cm->pane_id);
    if (!s) {
        cm->active = false;
        return;
    }
    if (term_scrollbar(&s->term, &bar) && cm->cursor.y >= bar.offset &&
        viewport_cell_rect(app, cm->cursor.x, (int)(cm->cursor.y - bar.offset), &r)) {
        float t = 2.0f * app->display_scale;

        chrome_fill_rect(app->renderer, r.x, r.y, r.w, t, accent);
        chrome_fill_rect(app->renderer, r.x, r.y + r.h - t, r.w, t, accent);
        chrome_fill_rect(app->renderer, r.x, r.y, t, r.h, accent);
        chrome_fill_rect(app->renderer, r.x + r.w - t, r.y, t, r.h, accent);
    }
    draw_badge(app, names[cm->visual], accent, dark);
}

/* ---- hints ---------------------------------------------------------------- */

void hints_close(App *app)
{
    if (app->hints.active)
        app->needs_redraw = true;
    app->hints.active = false;
    app->hints.typed[0] = '\0';
}

static void add_hints_from_line(HintState *h, const LinkLine *line, int rows)
{
    HintMatch matches[64];
    int n = hints_scan(line->text, line->length, matches, 64);

    for (int i = 0; i < n && h->count < HINTS_MAX; i++) {
        int cell = line->byte_cell[matches[i].begin];
        int x = cell % line->columns;
        int y = line->start_y + cell / line->columns;
        size_t len = matches[i].end - matches[i].begin;
        HintItem *item;

        if (y < 0 || y >= rows)
            continue;
        item = &h->items[h->count++];
        item->x = x;
        item->y = y;
        item->kind = matches[i].kind;
        if (len >= sizeof item->text)
            len = sizeof item->text - 1;
        memcpy(item->text, line->text + matches[i].begin, len);
        item->text[len] = '\0';
    }
}

void hints_toggle(App *app)
{
    HintState *h = &app->hints;
    Session *s;
    LinkLine *line;
    char (*labels)[4];
    int last_line_end = -1;

    if (h->active) {
        hints_close(app);
        return;
    }
    copy_mode_exit(app);
    s = app_active_session(app);
    if (!s)
        return;
    line = (LinkLine *)malloc(sizeof *line);
    labels = (char (*)[4])malloc(HINTS_MAX * sizeof *labels);
    if (!line || !labels) {
        free(line);
        free(labels);
        return;
    }
    h->count = 0;
    for (int y = 0; y < s->term.rows && h->count < HINTS_MAX; y++) {
        if (y <= last_line_end)
            continue;   /* a later row of a wrapped line already read */
        if (!hyperlink_line_at(&s->term, 0, y, line)) {
            /* An empty row: hyperlink_line_at needs text under the cell. */
            continue;
        }
        last_line_end = line->start_y +
                        (line->length ? line->byte_cell[line->length - 1] : 0) / line->columns;
        add_hints_from_line(h, line, s->term.rows);
    }
    free(line);
    if (h->count == 0) {
        free(labels);
        toast_show(TOAST_INFO, TR("Nothing to pick on screen"));
        return;
    }
    hints_labels(h->count, labels);
    for (int i = 0; i < h->count; i++)
        memcpy(h->items[i].label, labels[i], sizeof labels[i]);
    free(labels);
    h->typed[0] = '\0';
    h->pane_id = active_pane_id(app);
    h->active = true;
    app->needs_redraw = true;
}

static const char *hint_copied_message(HintKind kind)
{
    switch (kind) {
    case HINT_URL:  return TR("Copied the link");
    case HINT_PATH: return TR("Copied the path");
    case HINT_HASH: return TR("Copied the hash");
    case HINT_UUID: return TR("Copied the UUID");
    case HINT_IP:   return TR("Copied the address");
    }
    return TR("Copied the text");
}

static void hint_act(App *app, Session *s, const HintItem *item, bool open)
{
    HintItem chosen = *item;
    hints_close(app);
    if (open && chosen.kind == HINT_URL) {
        if (!hyperlink_open(chosen.text))
            toast_show(TOAST_ERROR, TR("Could not open the link"));
        return;
    }
    if (open && chosen.kind == HINT_PATH) {
        if (!pathlink_open_at(app, s, chosen.x, chosen.y))
            toast_show(TOAST_INFO, TR("Not a file path that can be opened"));
        return;
    }
    if (SDL_SetClipboardText(chosen.text)) {
        toast_show(TOAST_INFO, hint_copied_message(chosen.kind));
    }
}

bool hints_text(App *app, const char *text)
{
    HintState *h = &app->hints;
    Session *s;

    if (!h->active)
        return false;
    s = active_session_for(app, h->pane_id);
    if (!s) {
        hints_close(app);
        return false;
    }
    for (const char *p = text; p && *p; p++) {
        bool open = isupper((unsigned char)*p) != 0;
        char c = (char)tolower((unsigned char)*p);
        size_t n = strlen(h->typed);
        bool any = false;

        if (!strchr("asdfjklgh", c) || n + 1 >= sizeof h->typed)
            continue;
        h->typed[n] = c;
        h->typed[n + 1] = '\0';
        for (int i = 0; i < h->count; i++) {
            if (strcmp(h->items[i].label, h->typed) == 0) {
                hint_act(app, s, &h->items[i], open);
                return true;
            }
            any = any || strncmp(h->items[i].label, h->typed, n + 1) == 0;
        }
        if (!any)
            h->typed[n] = '\0';   /* no such label: ignore the letter */
    }
    app->needs_redraw = true;
    return true;
}

bool hints_key(App *app, const SDL_KeyboardEvent *event, KeyAction action)
{
    HintState *h = &app->hints;

    if (!h->active)
        return false;
    if (action == KEY_ACTION_HINTS || event->key == SDLK_ESCAPE) {
        hints_close(app);
        return true;
    }
    if (event->key == SDLK_BACKSPACE) {
        size_t n = strlen(h->typed);

        if (n)
            h->typed[n - 1] = '\0';
        app->needs_redraw = true;
    }
    app->swallow_text = false;
    return true;
}

void hints_draw(App *app)
{
    HintState *h = &app->hints;
    size_t typed = strlen(h->typed);
    SDL_Color bg = { 236, 190, 90, 255 };
    SDL_Color done = { 150, 120, 60, 255 };
    SDL_Color fg = { 24, 26, 30, 255 };

    if (!h->active)
        return;
    if (!active_session_for(app, h->pane_id)) {
        h->active = false;
        return;
    }
    for (int i = 0; i < h->count; i++) {
        const HintItem *item = &h->items[i];
        size_t len = strlen(item->label);
        SDL_FRect r;

        if (strncmp(item->label, h->typed, typed) != 0 ||
            !viewport_cell_rect(app, item->x, item->y, &r))
            continue;
        chrome_fill_rect(app->renderer, r.x, r.y, r.w * (float)len, r.h, bg);
        for (size_t k = 0; k < len; k++) {
            char letter[2] = { item->label[k], 0 };

            if (k < typed)
                chrome_fill_rect(app->renderer, r.x + r.w * (float)k, r.y, r.w, r.h, done);
            glyphs_draw_text(&app->glyphs, letter, 1, r.x + r.w * (float)k, r.y, true, false,
                             fg);
        }
    }
    draw_badge(app, "HINTS", bg, fg);
}
