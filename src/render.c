/*
 * termica - frame rendering from libghostty's render state.
 * See render.h.
 */
#include "render.h"

#include "chrome.h"
#include "hyperlink.h"
#include "image.h"
#include "style.h"
#include "toast.h"

#include <limits.h>
#include <string.h>

/* Everything the cell drawing needs from the frame it belongs to. */
typedef struct FrameContext {
    App                      *app;
    GhosttyRenderStateColors  colors;
    SDL_Color                 default_foreground;
    SDL_Color                 default_background;
    SDL_Color                 cursor_color;
    GhosttyCursorStyle        cursor_style;
    const Hyperlink          *hovered_link;
    int                       grid_left;
    int                       grid_top;
    int                       columns;
    int                       rows;
    int                       col_offset; /* target x offset inside texture */
    int                       row_offset; /* target y offset inside texture */
    bool                      is_active;
} FrameContext;

typedef struct CellPaint {
    int             column;
    int             row;
    GhosttyStyle    style;
    bool            has_foreground;
    GhosttyColorRgb foreground;
    bool            has_background;
    GhosttyColorRgb background;
    const uint8_t  *text;
    size_t          text_length;
    bool            at_cursor;
    bool            selected;
    int             search_match;
    bool            wide;
    bool            hyperlink;
} CellPaint;

static float cell_x(const FrameContext *frame, int column)
{
    return (float)(frame->grid_left + column * frame->app->glyphs.cell_width -
                   frame->col_offset);
}

static float cell_y(const FrameContext *frame, int row)
{
    return (float)(frame->grid_top + row * frame->app->glyphs.cell_height -
                   frame->row_offset);
}

/* A block cursor covers the glyph, so the glyph is drawn again in the
 * background color: a real terminal's white-on-black cursor. */
static void draw_cell_glyph(const FrameContext *frame, const CellPaint *cell,
                            const CellStyle *style, bool covered)
{
    App *app = frame->app;

    if (style->hidden || cell->text_length == 0)
        return;
    glyphs_draw_text(&app->glyphs, (const char *)cell->text, cell->text_length,
                     cell_x(frame, cell->column), cell_y(frame, cell->row),
                     style->bold, style->italic,
                     covered ? frame->default_background : style->foreground);
}

static void draw_cell_cursor(const FrameContext *frame, const CellPaint *cell,
                             const CellStyle *style)
{
    App *app = frame->app;
    float x = cell_x(frame, cell->column);
    float y = cell_y(frame, cell->row);
    float width = (float)app->glyphs.cell_width;
    float height = (float)app->glyphs.cell_height;

    switch (frame->cursor_style) {
    case GHOSTTY_CURSOR_STYLE_BAR:
        chrome_fill_rect(app->renderer, x, y, 2.0f, height,
                         frame->cursor_color);
        break;
    case GHOSTTY_CURSOR_STYLE_UNDERLINE:
        chrome_fill_rect(app->renderer, x, y + height - 2.0f, width, 2.0f,
                         frame->cursor_color);
        break;
    case GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW:
        chrome_fill_rect(app->renderer, x, y, width, 1.0f,
                         frame->cursor_color);
        chrome_fill_rect(app->renderer, x, y + height - 1.0f, width, 1.0f,
                         frame->cursor_color);
        chrome_fill_rect(app->renderer, x, y, 1.0f, height,
                         frame->cursor_color);
        chrome_fill_rect(app->renderer, x + width - 1.0f, y, 1.0f, height,
                         frame->cursor_color);
        break;
    case GHOSTTY_CURSOR_STYLE_BLOCK:
    default:
        chrome_fill_rect(app->renderer, x, y, width, height,
                         frame->cursor_color);
        draw_cell_glyph(frame, cell, style, true);
        break;
    }
}

/* The decoration under a cell. Dotted and dashed patterns are phased from
 * the cell's own x, so a run of underlined cells reads as one continuous
 * line instead of one pattern per cell, and the curly kind gets exactly one
 * period per cell - which is what a spell-check wave looks like. */
static void draw_underline(App *app, float x, float base, float width,
                           SDL_Color color, int style)
{
    float offset;
    float phase;
    int pixel;
    int pixels;

    switch (style) {
    case GHOSTTY_SGR_UNDERLINE_DOUBLE:
        chrome_fill_rect(app->renderer, x, base, width, 1.0f, color);
        chrome_fill_rect(app->renderer, x, base - 3.0f, width, 1.0f, color);
        break;
    case GHOSTTY_SGR_UNDERLINE_CURLY:
        pixels = (int)(width + 0.5f);
        for (pixel = 0; pixel < pixels; pixel++) {
            float wave = SDL_sinf((float)pixel / (float)pixels * 6.2831855f);
            float y = base + (wave < 0.0f ? -1.0f : 0.0f);
            chrome_fill_rect(app->renderer, x + (float)pixel, y, 1.0f, 1.0f,
                             color);
        }
        break;
    case GHOSTTY_SGR_UNDERLINE_DOTTED:
        /* one pixel of ink, one pixel of gap, continuing across the row */
        phase = (float)((int)SDL_fmod(x, 2.0));
        for (offset = phase > 0.0f ? 2.0f - phase : 0.0f;
             offset + 1.0f <= width; offset += 2.0f)
            chrome_fill_rect(app->renderer, x + offset, base, 1.0f, 1.0f,
                             color);
        break;
    case GHOSTTY_SGR_UNDERLINE_DASHED:
        /* three pixels of ink, two of gap, continuing across the row */
        phase = (float)((int)SDL_fmod(x, 5.0));
        for (offset = phase > 0.0f ? 5.0f - phase : 0.0f; offset < width;
             offset += 5.0f) {
            float run = width - offset;
            if (run > 3.0f)
                run = 3.0f;
            chrome_fill_rect(app->renderer, x + offset, base, run, 1.0f, color);
        }
        break;
    case GHOSTTY_SGR_UNDERLINE_SINGLE:
    default:
        chrome_fill_rect(app->renderer, x, base, width, 2.0f, color);
        break;
    }
}

/* Resolve a cell's colours and decorations. Both drawing passes call this,
 * because the background texture and the text texture are built separately:
 * that split is what lets an image sit between a cell's background and its
 * glyph. */
static void resolve_cell_style(const FrameContext *frame, const CellPaint *cell,
                               CellStyle *style)
{
    App *app = frame->app;
    const ColorScheme *scheme = &app->settings.colors;
    bool custom_sel = cell->selected &&
                      (scheme->has_selection_bg || scheme->has_selection_fg);

    style_resolve(style, &cell->style,
                  cell->has_foreground, cell->foreground,
                  cell->has_background, cell->background,
                  &frame->colors, frame->default_foreground,
                  frame->default_background, app->panel_opacity,
                  cell->selected && !custom_sel);
    if (custom_sel) {
        if (scheme->has_selection_bg) {
            style->background.r = scheme->selection_bg.r;
            style->background.g = scheme->selection_bg.g;
            style->background.b = scheme->selection_bg.b;
            style->background.a = 255;
            style->has_background = true;
        }
        if (scheme->has_selection_fg) {
            style->foreground.r = scheme->selection_fg.r;
            style->foreground.g = scheme->selection_fg.g;
            style->foreground.b = scheme->selection_fg.b;
            style->foreground.a = 255;
        }
    }
    if (cell->search_match && !cell->selected) {
        style->background = cell->search_match == 2
            ? (SDL_Color){ 255, 164, 64, 255 }
            : (SDL_Color){ 235, 213, 94, 255 };
        style->foreground = (SDL_Color){ 24, 24, 24, 255 };
        style->has_background = true;
    }
}

static void draw_cell_background(const FrameContext *frame,
                                 const CellPaint *cell)
{
    App *app = frame->app;
    CellStyle style;
    float x = cell_x(frame, cell->column);
    float y = cell_y(frame, cell->row);
    float width = (float)app->glyphs.cell_width * (cell->wide ? 2.0f : 1.0f);
    float height = (float)app->glyphs.cell_height;

    resolve_cell_style(frame, cell, &style);
    if (style.has_background)
        chrome_fill_rect(app->renderer, x, y, width, height, style.background);
}

static void draw_cell_decorations(const FrameContext *frame,
                                  const CellPaint *cell,
                                  const CellStyle *style)
{
    App *app = frame->app;
    float x = cell_x(frame, cell->column);
    float y = cell_y(frame, cell->row);
    float width = (float)app->glyphs.cell_width * (cell->wide ? 2.0f : 1.0f);
    float height = (float)app->glyphs.cell_height;

    if (style->underline)
        draw_underline(app, x, y + height - 2.0f, width, style->decoration,
                       style->underline_style);
    else if (cell->hyperlink)
        chrome_fill_rect(app->renderer, x, y + height - 2.0f, width, 1.0f,
                         style->foreground);
    if (style->strikethrough)
        chrome_fill_rect(app->renderer, x, y + height / 2.0f, width, 1.0f,
                         style->decoration);
    if (style->overline)
        chrome_fill_rect(app->renderer, x, y, width, 1.0f, style->decoration);

    if (cell->at_cursor)
        draw_cell_cursor(frame, cell, style);
}

/* Where the IME should put its candidate window: the cell the terminal
 * cursor is in. The render state already knows it, so this is computed
 * while drawing rather than guessed from history. */
static void update_text_input_area(App *app)
{
    Session *s = app_active_session(app);
    GhosttyRenderStateCursor cursor_state =
        GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
    SDL_Rect area;

    if (!s || ghostty_render_state_get(s->term.render_state,
                                       GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                       &cursor_state) != GHOSTTY_SUCCESS)
        return;
    if (!cursor_state.visible || !cursor_state.viewport_has_value)
        return;

    /* Window coordinates, not pixels: divide the layout back out. */
    area.x = (int)((float)(app->grid_left +
                           cursor_state.viewport_x * app->glyphs.cell_width) /
                   app->display_scale);
    area.y = (int)((float)(app->grid_top +
                           cursor_state.viewport_y * app->glyphs.cell_height) /
                   app->display_scale);
    area.w = (int)((float)app->glyphs.cell_width / app->display_scale);
    area.h = (int)((float)app->glyphs.cell_height / app->display_scale);
    SDL_SetTextInputArea(app->window, &area, 0);
}

/* The text the IME is still composing. It is not in the screen buffer, so
 * without this the user types and sees nothing until the commit. */
static void draw_composition(const FrameContext *frame, int cursor_column,
                             int cursor_row)
{
    App *app = frame->app;
    const Session *s = app_active_session_const(app);
    const char *text = s ? s->composing : NULL;
    int column = cursor_column;

    if (!s || s->composing_length == 0)
        return;

    while (*text && column < frame->columns) {
        char utf8[8];
        char *end;
        Uint32 codepoint = SDL_StepUTF8(&text, NULL);

        if (codepoint == 0)
            break;
        end = SDL_UCS4ToUTF8(codepoint, utf8);
        *end = '\0';
        glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8),
                         cell_x(frame, column), cell_y(frame, cursor_row),
                         false, false, CHROME_STATUS_TEXT);
        column++;
    }
}

/* A row has two transparent layers. The background layer holds cell
 * backgrounds, so an image below the text can be composited between it and
 * the glyphs. The text layer holds glyphs and decorations; ink may extend
 * into the next row, and compositing layers in order preserves that overlap.
 * The pixels are premultiplied by SDL's normal blend into transparent
 * targets. */
typedef struct CachedRow {
    SDL_Texture *background;
    SDL_Texture *text;
    GhosttyRenderStateRowId id;
    bool valid;
    int selection_start, selection_end;
    int hover_start, hover_end;
    int cursor_column;
    GhosttyCursorStyle cursor_style;
} CachedRow;

struct RenderCache {
    CachedRow *row;
    CachedRow *scratch;
    uint8_t *search_cells;
    int width, height, rows, columns, grid_left, grid_top, cell_width, cell_height;
    Session *session;
    GhosttyRenderStateColors colors;
    ColorScheme scheme;
    float opacity;
    bool valid, unavailable, search_open;
};

static void cache_release_rows(struct RenderCache *cache)
{
    int i;
    if (cache->row) {
        for (i = 0; i < cache->rows; i++) {
            if (cache->row[i].background)
                SDL_DestroyTexture(cache->row[i].background);
            if (cache->row[i].text)
                SDL_DestroyTexture(cache->row[i].text);
        }
    }
    SDL_free(cache->row);
    SDL_free(cache->scratch);
    SDL_free(cache->search_cells);
    cache->row = NULL;
    cache->scratch = NULL;
    cache->search_cells = NULL;
    cache->valid = false;
}

void render_free_session(struct Session *s)
{
    if (!s || !s->render_cache)
        return;
    cache_release_rows(s->render_cache);
    SDL_free(s->render_cache);
    s->render_cache = NULL;
}

void render_invalidate(App *app)
{
    int i;

    if (!app)
        return;
    for (i = 0; i < app->layout.pane_count; i++) {
        Pane *p = app->layout.panes[i];
        if (p && p->session && p->session->render_cache) {
            p->session->render_cache->valid = false;
            p->session->render_cache->unavailable = false;
        }
    }
}

void render_free(App *app)
{
    int i;

    if (!app)
        return;
    for (i = 0; i < app->layout.pane_count; i++) {
        Pane *p = app->layout.panes[i];
        if (p && p->session)
            render_free_session(p->session);
    }
}

static struct RenderCache *cache_prepare(App *app, Session *session,
                                         int columns, int rows,
                                         int grid_left, int grid_top)
{
    struct RenderCache *cache = session->render_cache;
    int width = columns * app->glyphs.cell_width;
    int height = rows * app->glyphs.cell_height;
    bool changed;

    if (!cache) {
        cache = SDL_calloc(1, sizeof *cache);
        if (!cache)
            return NULL;
        session->render_cache = cache;
    }
    changed = cache->width != width || cache->height != height ||
              cache->rows != rows || cache->columns != columns ||
              cache->grid_left != grid_left || cache->grid_top != grid_top ||
              cache->cell_width != app->glyphs.cell_width ||
              cache->cell_height != app->glyphs.cell_height;
    if (changed) {
        cache_release_rows(cache);
        cache->unavailable = false;
        cache->width = width;
        cache->height = height;
        cache->rows = rows;
        cache->columns = columns;
        cache->grid_left = grid_left;
        cache->grid_top = grid_top;
        cache->cell_width = app->glyphs.cell_width;
        cache->cell_height = app->glyphs.cell_height;
    }
    if (cache->unavailable || width <= 0 || height <= 0 || rows <= 0 ||
        columns <= 0 || app->glyphs.cell_height <= 0 ||
        app->glyphs.cell_height > INT_MAX / 2 ||
        (size_t)rows > SIZE_MAX / (size_t)columns)
        return NULL;
    if (!cache->row) {
        cache->row = SDL_calloc((size_t)rows, sizeof *cache->row);
        cache->scratch = SDL_calloc((size_t)rows, sizeof *cache->scratch);
        cache->search_cells = SDL_calloc((size_t)rows * (size_t)columns, 1);
        if (!cache->row || !cache->scratch || !cache->search_cells) {
            cache_release_rows(cache);
            cache->unavailable = true;
            return NULL;
        }
    }
    return cache;
}

/* The grid is painted in two passes. Between them, image placements in the
 * below-text layer are drawn, which is exactly the order the Kitty protocol
 * asks for. */
typedef enum DrawPhase {
    DRAW_BACKGROUND,
    DRAW_TEXT
} DrawPhase;

/* A run of adjacent cells shaped as one string, so ligatures survive cell
 * boundaries. The cap keeps the buffer small; a longer row is split, which
 * can only cut a ligature at the seam. */
#define TEXT_RUN_BYTES 512

typedef struct TextRun {
    char      text[TEXT_RUN_BYTES];
    int       length;
    int       column;
    CellStyle style;
    bool      hyperlink;
} TextRun;

/* Only plain narrow ASCII leaves the per-cell path: fallbacks, wide cells,
 * combining clusters and the cursor need their own drawing rules. */
static bool run_can_hold(const Glyphs *glyphs, const CellPaint *cell,
                         const CellStyle *style)
{
    return !cell->wide && !cell->at_cursor && !style->hidden &&
           cell->text_length == 1 &&
           glyphs_can_join_run(glyphs, (const char *)cell->text,
                               cell->text_length, style->bold, style->italic);
}

/* A run's look has to stay identical, otherwise a ligature would be tinted
 * or underlined as one cell. Background and selection stay per cell, so
 * they do not split a run. */
static bool run_matches(const TextRun *run, const CellPaint *cell,
                        const CellStyle *style)
{
    return run->style.bold == style->bold &&
           run->style.italic == style->italic &&
           run->style.foreground.r == style->foreground.r &&
           run->style.foreground.g == style->foreground.g &&
           run->style.foreground.b == style->foreground.b &&
           run->style.foreground.a == style->foreground.a &&
           run->style.underline_style == style->underline_style &&
           run->style.decoration.r == style->decoration.r &&
           run->style.decoration.g == style->decoration.g &&
           run->style.decoration.b == style->decoration.b &&
           run->style.decoration.a == style->decoration.a &&
           run->style.strikethrough == style->strikethrough &&
           run->style.overline == style->overline &&
           run->hyperlink == cell->hyperlink;
}

/* Draw the shaped text once, then the per-cell decorations that belong to
 * it. If shaping fails, the same bytes fall back to one cell at a time. */
static void run_flush(const FrameContext *frame, const TextRun *run,
                      int row_position)
{
    App *app = frame->app;
    float x = cell_x(frame, run->column);
    float y = cell_y(frame, row_position);
    float width = (float)app->glyphs.cell_width;
    float height = (float)app->glyphs.cell_height;
    bool shaped;
    int i;

    shaped = glyphs_draw_run(&app->glyphs, run->text, (size_t)run->length, x,
                             y, run->style.bold, run->style.italic,
                             run->style.foreground);
    for (i = 0; i < run->length; i++) {
        float cell_x_pos = x + (float)i * (float)app->glyphs.cell_width;

        if (!shaped)
            glyphs_draw_text(&app->glyphs, &run->text[i], 1, cell_x_pos, y,
                             run->style.bold, run->style.italic,
                             run->style.foreground);
        if (run->style.underline)
            draw_underline(app, cell_x_pos, y + height - 2.0f, width,
                           run->style.decoration,
                           run->style.underline_style);
        else if (run->hyperlink)
            chrome_fill_rect(app->renderer, cell_x_pos, y + height - 2.0f,
                             width, 1.0f, run->style.foreground);
        if (run->style.strikethrough)
            chrome_fill_rect(app->renderer, cell_x_pos, y + height / 2.0f,
                             width, 1.0f, run->style.decoration);
        if (run->style.overline)
            chrome_fill_rect(app->renderer, cell_x_pos, y, width, 1.0f,
                             run->style.decoration);
    }
}

/* Paint one row with the same cell order as the direct renderer. */
static void paint_row(FrameContext *frame, Session *session, int row_position,
                      int selection_start, int selection_end,
                      bool cursor_drawn, int cursor_column, int cursor_row,
                      uint64_t search_offset, DrawPhase phase)
{
    Term *term = &session->term;
    App *app = frame->app;
    TextRun run;
    bool run_active = false;
    int column = 0;

    memset(&run, 0, sizeof run);
    while (ghostty_render_state_row_cells_next(term->cell_iterator)) {
        CellPaint cell;
        GhosttyCell raw_cell = 0;
        GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
        uint8_t text_bytes[128];
        GhosttyBuffer grapheme = { .ptr = text_bytes, .cap = sizeof text_bytes };

        ghostty_render_state_row_cells_get(term->cell_iterator,
            GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw_cell);
        ghostty_cell_get(raw_cell, GHOSTTY_CELL_DATA_WIDE, &wide);
        if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL) {
            column++;
            continue;
        }
        memset(&cell, 0, sizeof cell);
        cell.column = column;
        cell.row = row_position;
        cell.wide = wide == GHOSTTY_CELL_WIDE_WIDE;
        ghostty_render_state_row_cells_get(term->cell_iterator,
            GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &cell.style);
        cell.has_foreground = ghostty_render_state_row_cells_get(term->cell_iterator,
            GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &cell.foreground) == GHOSTTY_SUCCESS;
        cell.has_background = ghostty_render_state_row_cells_get(term->cell_iterator,
            GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &cell.background) == GHOSTTY_SUCCESS;
        ghostty_render_state_row_cells_get(term->cell_iterator,
            GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &grapheme);
        cell.text = grapheme.len <= grapheme.cap ? text_bytes : NULL;
        cell.text_length = cell.text ? grapheme.len : 0;
        cell.at_cursor = cursor_drawn && column == cursor_column && row_position == cursor_row;
        cell.selected = selection_start >= 0 && column >= selection_start && column <= selection_end;
        if (row_position >= 0)
            cell.search_match = search_cell(&session->search,
                search_offset + (uint64_t)row_position, (unsigned)column);
        cell.hyperlink = frame->hovered_link &&
            hyperlink_contains(frame->hovered_link, column, row_position);
        if (phase == DRAW_BACKGROUND) {
            draw_cell_background(frame, &cell);
        } else {
            CellStyle style;
            bool can_hold;

            resolve_cell_style(frame, &cell, &style);
            can_hold = app->settings.ligatures &&
                       run_can_hold(&app->glyphs, &cell, &style);
            if (run_active &&
                (run.length >= TEXT_RUN_BYTES || !can_hold ||
                 !run_matches(&run, &cell, &style))) {
                run_flush(frame, &run, row_position);
                run_active = false;
            }
            if (can_hold) {
                if (!run_active) {
                    run.column = column;
                    run.style = style;
                    run.hyperlink = cell.hyperlink;
                    run.length = 0;
                    run_active = true;
                }
                run.text[run.length++] = (char)cell.text[0];
            } else {
                draw_cell_glyph(frame, &cell, &style, false);
                draw_cell_decorations(frame, &cell, &style);
            }
        }
        column++;
    }
    if (phase == DRAW_TEXT && run_active)
        run_flush(frame, &run, row_position);
}

static SDL_Texture *cache_texture(App *app, const struct RenderCache *cache,
                                  int height_multiplier)
{
    SDL_Texture *texture = SDL_CreateTexture(app->renderer,
        SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, cache->width,
        cache->cell_height * height_multiplier);

    if (texture &&
        !SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND_PREMULTIPLIED)) {
        SDL_DestroyTexture(texture);
        texture = NULL;
    }
    return texture;
}

/* Read one row's selection, hover and cursor state. */
static void row_geometry(const FrameContext *frame,
                         GhosttyRenderStateRowIterator iterator, int32_t y,
                         bool cursor_drawn, int cursor_column, int cursor_row,
                         int *selection_start, int *selection_end,
                         int *hover_start, int *hover_end, int *cursor)
{
    GhosttyRenderStateRowSelection selection =
        GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);

    *selection_start = -1;
    *selection_end = -1;
    *hover_start = -1;
    *hover_end = -1;
    *cursor = -1;
    if (ghostty_render_state_row_get(iterator,
            GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selection) == GHOSTTY_SUCCESS) {
        *selection_start = selection.start_x;
        *selection_end = selection.end_x;
    }
    if (frame->hovered_link && y >= frame->hovered_link->start_y &&
        y <= frame->hovered_link->end_y) {
        *hover_start = y == frame->hovered_link->start_y
                           ? frame->hovered_link->start_x : 0;
        *hover_end = y == frame->hovered_link->end_y
                         ? frame->hovered_link->end_x : frame->columns - 1;
    }
    if (cursor_drawn && y == cursor_row)
        *cursor = cursor_column;
}

/* Match incoming viewport rows to previously cached rows by RowId so a
 * scroll reuses existing row textures instead of repainting every visible
 * line. Unmatched slots inherit the leftover textures without reallocation. */
static bool cache_remap_rows(Term *term, struct RenderCache *cache, int rows)
{
    int y, src, dst;
    bool any_shifted = false;

    if (ghostty_render_state_get(term->render_state,
            GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,
            &term->row_iterator) != GHOSTTY_SUCCESS)
        return false;

    memset(cache->scratch, 0, (size_t)rows * sizeof *cache->scratch);
    while (ghostty_render_state_row_iterator_next(term->row_iterator)) {
        int32_t vy = 0;
        GhosttyRenderStateRowId id = {0};

        if (ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &vy) != GHOSTTY_SUCCESS ||
            vy < 0 || vy >= rows)
            continue;
        if (ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_ID, &id) != GHOSTTY_SUCCESS)
            continue;

        /* Fast path: same viewport slot as last frame. */
        if (cache->row[vy].valid &&
            cache->row[vy].id.bits[0] == id.bits[0] &&
            cache->row[vy].id.bits[1] == id.bits[1]) {
            cache->scratch[vy] = cache->row[vy];
            memset(&cache->row[vy], 0, sizeof cache->row[vy]);
            continue;
        }
        for (src = 0; src < rows; src++) {
            if (cache->row[src].valid &&
                cache->row[src].id.bits[0] == id.bits[0] &&
                cache->row[src].id.bits[1] == id.bits[1]) {
                cache->scratch[vy] = cache->row[src];
                memset(&cache->row[src], 0, sizeof cache->row[src]);
                any_shifted = true;
                break;
            }
        }
    }

    /* Recycle textures from rows that scrolled off-screen into empty slots. */
    src = 0;
    for (dst = 0; dst < rows; dst++) {
        if (cache->scratch[dst].valid)
            continue;
        while (src < rows && !cache->row[src].background && !cache->row[src].text)
            src++;
        if (src < rows) {
            cache->scratch[dst].background = cache->row[src].background;
            cache->scratch[dst].text = cache->row[src].text;
            cache->row[src].background = NULL;
            cache->row[src].text = NULL;
            src++;
        }
    }
    /* Free any remaining unreferenced textures (should not happen, defensive). */
    for (y = 0; y < rows; y++) {
        if (cache->row[y].background)
            SDL_DestroyTexture(cache->row[y].background);
        if (cache->row[y].text)
            SDL_DestroyTexture(cache->row[y].text);
    }
    memcpy(cache->row, cache->scratch, (size_t)rows * sizeof *cache->row);
    (void)any_shifted;
    return true;
}

/* Rebuild only the damaged row textures. Both layers are rendered here, but
 * they are composited separately in render_frame, with the image layers in
 * between. */
static bool grid_build(FrameContext *frame, Session *session,
                       struct RenderCache *cache, bool cursor_drawn,
                       int cursor_column, int cursor_row, uint64_t search_offset,
                       bool *out_full)
{
    App *app = frame->app;
    Term *term = &session->term;
    GhosttyRenderStateDirty damage = GHOSTTY_RENDER_STATE_DIRTY_FULL;
    bool full = !cache->valid;
    int i;

    if (ghostty_render_state_get(term->render_state,
            GHOSTTY_RENDER_STATE_DATA_DIRTY, &damage) != GHOSTTY_SUCCESS ||
        cache->session != session ||
        memcmp(&cache->colors, &frame->colors, sizeof cache->colors) != 0 ||
        memcmp(&cache->scheme, &app->settings.colors, sizeof cache->scheme) != 0 ||
        cache->opacity != app->panel_opacity)
        full = true;
    if (!full && damage != GHOSTTY_RENDER_STATE_DIRTY_FALSE) {
        if (!cache_remap_rows(term, cache, frame->rows))
            return false;
    }
    if (ghostty_render_state_get(term->render_state,
            GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &term->row_iterator) != GHOSTTY_SUCCESS)
        return false;
    while (ghostty_render_state_row_iterator_next(term->row_iterator)) {
        int32_t y = 0;
        int selection_start, selection_end, hover_start, hover_end, cursor;
        bool dirty = true;
        GhosttyRenderStateRowId id = {0};
        CachedRow *row;

        if (ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &y) != GHOSTTY_SUCCESS ||
            y < 0 || y >= frame->rows)
            continue;
        row_geometry(frame, term->row_iterator, y, cursor_drawn,
                     cursor_column, cursor_row, &selection_start, &selection_end,
                     &hover_start, &hover_end, &cursor);

        {
            bool row_dirty = true;
            bool id_valid;
            uint8_t *search = cache->search_cells +
                              (size_t)y * (size_t)frame->columns;
            row = &cache->row[y];
            id_valid = ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_ID, &id) == GHOSTTY_SUCCESS;
            if (ghostty_render_state_row_get(term->row_iterator,
                    GHOSTTY_RENDER_STATE_ROW_DATA_DIRTY, &row_dirty) != GHOSTTY_SUCCESS)
                row_dirty = true;
            dirty = full || !row->valid || row_dirty || !id_valid ||
                id.bits[0] != row->id.bits[0] || id.bits[1] != row->id.bits[1] ||
                selection_start != row->selection_start ||
                selection_end != row->selection_end ||
                hover_start != row->hover_start || hover_end != row->hover_end ||
                cursor != row->cursor_column ||
                (cursor >= 0 && frame->cursor_style != row->cursor_style);
            if (session->search.open || cache->search_open) {
                for (i = 0; i < frame->columns; i++) {
                    uint8_t match = (uint8_t)search_cell(&session->search,
                        search_offset + (uint64_t)y, (unsigned)i);
                    if (search[i] != match) {
                        search[i] = match;
                        dirty = true;
                    }
                }
            }
        }
        if (!dirty)
            continue;
        if (!row->background) {
            row->background = cache_texture(app, cache, 1);
            if (!row->background)
                return false;
        }
        if (!row->text) {
            row->text = cache_texture(app, cache, 2);
            if (!row->text)
                return false;
        }
        frame->col_offset = frame->grid_left;
        frame->row_offset = frame->grid_top + y * app->glyphs.cell_height;
        for (i = 0; i < 2; i++) {
            SDL_Texture *target = i == 0 ? row->background : row->text;

            if (!SDL_SetRenderTarget(app->renderer, target) ||
                !SDL_SetRenderDrawColor(app->renderer, 0, 0, 0, 0) ||
                !SDL_RenderClear(app->renderer) ||
                !SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_BLEND))
                return false;
            if (ghostty_render_state_row_get(term->row_iterator,
                    GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                    &term->cell_iterator) != GHOSTTY_SUCCESS)
                return false;
            paint_row(frame, session, y, selection_start, selection_end,
                      cursor_drawn, cursor_column, cursor_row, search_offset,
                      i == 0 ? DRAW_BACKGROUND : DRAW_TEXT);
        }
        row->id = id;
        row->selection_start = selection_start;
        row->selection_end = selection_end;
        row->hover_start = hover_start;
        row->hover_end = hover_end;
        row->cursor_column = cursor;
        row->cursor_style = frame->cursor_style;
        row->valid = true;
    }
    frame->col_offset = 0;
    frame->row_offset = 0;
    if (!SDL_SetRenderTarget(app->renderer, NULL))
        return false;
    *out_full = full;
    return true;
}

/* Composite one layer of every cached row. Transparent pixels leave whatever
 * was drawn underneath alone, which is what keeps image layers visible. */
static bool grid_composite(const FrameContext *frame, struct RenderCache *cache,
                           DrawPhase phase)
{
    App *app = frame->app;
    int i;

    for (i = 0; i < cache->rows; i++) {
        SDL_Texture *texture;
        float dest_height = (float)(cache->cell_height *
                                    (phase == DRAW_BACKGROUND ? 1 : 2));
        SDL_FRect destination = { (float)frame->grid_left,
            (float)(frame->grid_top + i * app->glyphs.cell_height),
            (float)cache->width, dest_height };
        if (!cache->row[i].valid)
            continue;
        texture = phase == DRAW_BACKGROUND ? cache->row[i].background
                                           : cache->row[i].text;
        if (!texture || !SDL_RenderTexture(app->renderer, texture, NULL,
                                           &destination))
            return false;
    }
    return true;
}

/* Paint the grid directly, when a render target is unavailable. The caller
 * runs both phases so the image layers still land in the right order. */
static bool grid_direct(FrameContext *frame, Session *session, DrawPhase phase,
                        bool cursor_drawn, int cursor_column, int cursor_row,
                        uint64_t search_offset)
{
    Term *term = &session->term;

    frame->col_offset = 0;
    frame->row_offset = 0;
    if (ghostty_render_state_get(term->render_state,
            GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,
            &term->row_iterator) != GHOSTTY_SUCCESS)
        return false;
    while (ghostty_render_state_row_iterator_next(term->row_iterator)) {
        int32_t y = 0;
        int selection_start, selection_end, hover_start, hover_end, cursor;

        if (ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &y) != GHOSTTY_SUCCESS ||
            y < 0 || y >= frame->rows)
            continue;
        row_geometry(frame, term->row_iterator, y, cursor_drawn,
                     cursor_column, cursor_row, &selection_start, &selection_end,
                     &hover_start, &hover_end, &cursor);
        if (ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                &term->cell_iterator) != GHOSTTY_SUCCESS)
            return false;
        paint_row(frame, session, y, selection_start, selection_end,
                  cursor_drawn, cursor_column, cursor_row, search_offset,
                  phase);
    }
    return true;
}

/* Draw one image layer, clipped to the cell grid. */
static void draw_image_layer(const FrameContext *frame, Session *session,
                             GhosttyImageLayer layer)
{
    App *app = frame->app;

    images_draw(&app->images, app->renderer, &session->term, layer,
                frame->grid_left, frame->grid_top,
                frame->columns * app->glyphs.cell_width,
                frame->rows * app->glyphs.cell_height);
}

void render_frame(App *app)
{
    SDL_Renderer *renderer = app->renderer;
    Tab *tab = layout_active_tab(&app->layout);
    Pane *panes[LAYOUT_MAX_PANES];
    int pane_count = 0;
    Term *painted_terms[LAYOUT_MAX_PANES];
    int painted_count = 0;
    int pixel_width = 0;
    int pixel_height = 0;
    SDL_Color default_fg = { 216, 222, 233, 255 };
    SDL_Color default_bg;
    FrameContext active_frame;
    int active_cursor_col = 0;
    int active_cursor_row = 0;
    bool active_cursor_valid = false;
    bool have_active_frame = false;
    uint64_t now_ms = SDL_GetTicks();
    uint64_t earliest_anim = 0;
    bool all_ok = true;
    int pi;

    if (!tab)
        return;
    pane_count = layout_collect_tab_panes(&app->layout, tab, panes,
                                          LAYOUT_MAX_PANES);
    if (pane_count <= 0)
        return;

    default_bg.r = app->settings.colors.background.r;
    default_bg.g = app->settings.colors.background.g;
    default_bg.b = app->settings.colors.background.b;
    default_bg.a = 255;

    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);

    /* 1. Clear to fully transparent; everything below blends over this. */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);

    /* 2. Background panel/glass & title/tab chrome. */
    if (window_backdrop_is_glass(app->backdrop)) {
        glass_draw(&app->glass, renderer, pixel_width, pixel_height,
                   chrome_corner_radius(app), default_bg,
                   app->panel_opacity,
                   app->backdrop == WINDOW_BACKDROP_GLASS_DARK,
                   app->link_pointer_valid,
                   app->link_pointer_x * app->display_scale,
                   app->link_pointer_y * app->display_scale);
    } else {
        panel_draw(&app->panel, renderer, pixel_width, pixel_height,
                   chrome_corner_radius(app), chrome_panel_fill_color(app),
                   CHROME_PANEL_BORDER);
    }
    chrome_draw_title_bar(app, pixel_width, pixel_height);

    memset(&active_frame, 0, sizeof active_frame);

    /* 3. Render each visible split pane within its own clipped rect. */
    for (pi = 0; pi < pane_count; pi++) {
        Pane *pane = panes[pi];
        Session *session = pane ? pane->session : NULL;
        Term *term = session ? &session->term : NULL;
        GhosttyRenderStateColors state_colors =
            GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
        GhosttyRenderStateCursor cursor_state =
            GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
        GhosttyTerminalScrollbar search_bar = {0};
        Hyperlink hovered_link;
        bool have_hovered_link = false;
        FrameContext frame;
        struct RenderCache *cache;
        int cursor_column = 0;
        int cursor_row = 0;
        bool cursor_drawn = false;
        bool cursor_valid = false;
        bool grid_painted = false;
        bool full = false;
        SDL_Rect pane_clip;
        uint64_t anim_ms = 0;

        if (!pane || !pane->visible || !term || !term->handle)
            continue;

        if (session->search.open) {
            search_refresh(&session->search, term);
            term_scrollbar(term, &search_bar);
        }
        if (app->link_pointer_valid && app->glyphs.cell_width > 0 &&
            app->glyphs.cell_height > 0 &&
            app->link_pointer_x >= (float)pane->grid_left &&
            app->link_pointer_y >= (float)pane->grid_top &&
            chrome_search_hit(app, app->link_pointer_x, app->link_pointer_y) ==
                CHROME_SEARCH_NONE) {
            int lx = (int)((app->link_pointer_x - (float)pane->grid_left) /
                           (float)app->glyphs.cell_width);
            int ly = (int)((app->link_pointer_y - (float)pane->grid_top) /
                           (float)app->glyphs.cell_height);
            if (lx >= 0 && lx < pane->columns && ly >= 0 && ly < pane->rows)
                have_hovered_link = hyperlink_at(term, lx, ly, &hovered_link);
        }

        if (term_animation_tick(term, now_ms, &anim_ms)) {
            uint64_t next = anim_ms ? anim_ms : now_ms + IMAGE_MIN_FRAME_MS;
            if (earliest_anim == 0 || next < earliest_anim)
                earliest_anim = next;
        }

        if (ghostty_render_state_update(term->render_state, term->handle)
                != GHOSTTY_SUCCESS) {
            render_invalidate(app);
            all_ok = false;
            continue;
        }

        ghostty_render_state_get(term->render_state,
                                 GHOSTTY_RENDER_STATE_DATA_COLORS,
                                 &state_colors);
        memset(&frame, 0, sizeof frame);
        frame.app = app;
        frame.colors = state_colors;
        frame.default_foreground = style_color(state_colors.foreground, 1.0f);
        frame.default_background = default_bg;
        frame.cursor_color = state_colors.cursor_has_value
                             ? style_color(state_colors.cursor, 1.0f)
                             : frame.default_foreground;
        frame.cursor_style = GHOSTTY_CURSOR_STYLE_BLOCK;
        frame.grid_left = pane->grid_left;
        frame.grid_top = pane->grid_top;
        frame.columns = pane->columns;
        frame.rows = pane->rows;
        frame.hovered_link = have_hovered_link ? &hovered_link : NULL;
        frame.is_active = (pane->id == tab->active_pane_id);

        if (frame.is_active)
            default_fg = frame.default_foreground;

        if (ghostty_render_state_get(term->render_state,
                                     GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                     &cursor_state) == GHOSTTY_SUCCESS) {
            frame.cursor_style = cursor_state.visual_style;
            if (frame.is_active)
                app->cursor_blinks = cursor_state.blinking;
            if (cursor_state.visible && cursor_state.viewport_has_value) {
                cursor_column = cursor_state.viewport_x;
                cursor_row = cursor_state.viewport_y;
                cursor_drawn = true;
                cursor_valid = true;
            }
        }
        if (frame.is_active) {
            if (app->cursor_blinks && !app->cursor_lit)
                cursor_drawn = false;
            active_frame = frame;
            active_cursor_col = cursor_column;
            active_cursor_row = cursor_row;
            active_cursor_valid = cursor_valid;
            have_active_frame = true;
        } else {
            frame.cursor_style = GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
        }

        pane_clip.x = pane->x;
        pane_clip.y = pane->y;
        pane_clip.w = pane->w;
        pane_clip.h = pane->h;
        SDL_SetRenderClipRect(renderer, &pane_clip);

        cache = cache_prepare(app, session, pane->columns, pane->rows,
                              pane->grid_left, pane->grid_top);
        grid_painted = cache && grid_build(&frame, session, cache, cursor_drawn,
                                           cursor_column, cursor_row,
                                           search_bar.offset, &full);
        if (grid_painted) {
            draw_image_layer(&frame, session,
                             GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND);
            grid_painted = grid_composite(&frame, cache, DRAW_BACKGROUND);
            if (grid_painted) {
                draw_image_layer(&frame, session,
                                 GHOSTTY_IMAGE_LAYER_BELOW_TEXT);
                grid_painted = grid_composite(&frame, cache, DRAW_TEXT);
            }
            if (grid_painted)
                draw_image_layer(&frame, session,
                                 GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
            if (!grid_painted) {
                SDL_SetRenderTarget(renderer, NULL);
                cache_release_rows(cache);
                cache->unavailable = true;
            } else {
                cache->valid = true;
                if (full) {
                    cache->session = session;
                    cache->colors = frame.colors;
                    cache->scheme = app->settings.colors;
                    cache->opacity = app->panel_opacity;
                }
                cache->search_open = session->search.open;
            }
        } else if (cache) {
            SDL_SetRenderTarget(renderer, NULL);
            cache_release_rows(cache);
            cache->unavailable = true;
        }
        if (!grid_painted) {
            SDL_SetRenderClipRect(renderer, &pane_clip);
            draw_image_layer(&frame, session,
                             GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND);
            grid_painted = grid_direct(&frame, session, DRAW_BACKGROUND,
                                       cursor_drawn, cursor_column, cursor_row,
                                       search_bar.offset);
            if (grid_painted) {
                draw_image_layer(&frame, session,
                                 GHOSTTY_IMAGE_LAYER_BELOW_TEXT);
                grid_painted = grid_direct(&frame, session, DRAW_TEXT,
                                           cursor_drawn, cursor_column,
                                           cursor_row, search_bar.offset);
            }
            if (grid_painted)
                draw_image_layer(&frame, session,
                                 GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
        }

        if (!frame.is_active && pane_count > 1 &&
            tab->zoomed_pane_id == 0 &&
            app->settings.inactive_pane_dim > 0.0f) {
            Uint8 dim_alpha = (Uint8)(app->settings.inactive_pane_dim *
                                      255.0f + 0.5f);
            chrome_fill_rect(renderer, (float)pane->x, (float)pane->y,
                             (float)pane->w, (float)pane->h,
                             (SDL_Color){ 0, 0, 0, dim_alpha });
        }

        chrome_draw_scrollbar_for_pane(app, pane);
        SDL_SetRenderClipRect(renderer, NULL);

        if (grid_painted)
            painted_terms[painted_count++] = term;
        else
            all_ok = false;
    }

    app->image_next_ms = earliest_anim;

    /* 4. Split dividers and active-pane indicator. */
    chrome_draw_splits(app);

    /* 5. Uncommitted IME preedit on active pane. */
    if (have_active_frame && active_cursor_valid) {
        const Session *active_sess = app_active_session_const(app);
        if (active_sess && !active_sess->search.open) {
            draw_composition(&active_frame, active_cursor_col,
                             active_cursor_row);
            update_text_input_area(app);
        }
    }

    /* 6. Status bar. */
    chrome_draw_statusbar(app, pixel_width, pixel_height, default_fg);

    /* 7. Visual bell flash overlay, search bar, leader badge, toasts. */
    if (app->bell_flash_until_ms > 0 &&
        SDL_GetTicks() < app->bell_flash_until_ms) {
        SDL_Color no_border = { 0, 0, 0, 0 };
        bool light_bg = ((int)app->settings.colors.background.r +
                         (int)app->settings.colors.background.g +
                         (int)app->settings.colors.background.b) > 384;
        SDL_Color flash = light_bg ? (SDL_Color){ 0, 0, 0, 32 }
                                   : (SDL_Color){ 255, 255, 255, 40 };

        panel_draw(&app->panel, renderer, pixel_width, pixel_height,
                   chrome_corner_radius(app), flash, no_border);
    }
    chrome_draw_search(app);
    chrome_draw_leader_badge(app, pixel_width, pixel_height);
    toast_render(app);

    /* Only mark damage consumed if the complete frame is presented. */
    if (SDL_RenderPresent(renderer) && all_ok) {
        for (pi = 0; pi < painted_count; pi++)
            ghostty_render_state_clean(painted_terms[pi]->render_state);
    } else {
        render_invalidate(app);
    }
    {
        Session *active_sess = app_active_session(app);
        if (active_sess && search_pending(&active_sess->search)) {
            SDL_Event event;
            SDL_zero(event);
            event.type = SDL_EVENT_USER;
            event.user.code = APP_EVENT_SEARCH;
            SDL_PushEvent(&event);
        }
    }
}
