/*
 * termica - frame rendering from libghostty's render state.
 * See render.h.
 */
#include "render.h"
#include "policy_ui.h"

#include "chrome.h"
#include "copy_mode.h"
#include "palette_ui.h"
#include "hyperlink.h"
#include "image.h"
#include "lua_render.h"
#include "style.h"
#include "toast.h"
#include "approvals_ui.h"
#include "ui_render.h"

#include <limits.h>
#include <math.h>
#include <string.h>

/* Everything the cell drawing needs from the frame it belongs to. */
typedef struct FrameContext {
    App                      *app;
    int                       grid_left, grid_top, columns, rows;
    bool                      focused;
    GhosttyRenderStateColors  colors;
    SDL_Color                 default_foreground;
    SDL_Color                 default_background;
    SDL_Color                 cursor_color;
    GhosttyCursorStyle        cursor_style;
    const Hyperlink          *hovered_link;
    int                       row_offset; /* window y mapped to target y */
    const FoldView           *fold;       /* IP-102: folded output, or NULL */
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
    return (float)(frame->grid_left + column * frame->app->glyphs.cell_width);
}

static float cell_y(const FrameContext *frame, int row)
{
    return (float)(frame->grid_top + row * frame->app->glyphs.cell_height);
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
                     cell_x(frame, cell->column),
                     cell_y(frame, cell->row) - frame->row_offset,
                     style->bold, style->italic,
                     covered ? frame->default_background : style->foreground);
}

static void draw_cell_cursor(const FrameContext *frame, const CellPaint *cell,
                             const CellStyle *style)
{
    App *app = frame->app;
    float x = cell_x(frame, cell->column);
    float y = cell_y(frame, cell->row) - frame->row_offset;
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
    float y = cell_y(frame, cell->row) - frame->row_offset;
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
    float y = cell_y(frame, cell->row) - frame->row_offset;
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
static void update_text_input_area(const FrameContext *frame, int cursor_column,
                                   int cursor_row)
{
    App *app = frame->app;
    /* Window coordinates, not pixels: divide the layout back out. */
    SDL_Rect area = {
        (int)(cell_x(frame, cursor_column) / app->display_scale),
        (int)(cell_y(frame, cursor_row) / app->display_scale),
        (int)((float)app->glyphs.cell_width / app->display_scale),
        (int)((float)app->glyphs.cell_height / app->display_scale),
    };
    SDL_SetTextInputArea(app->window, &area, 0);
}

/* The text the IME is still composing. It is not in the screen buffer, so
 * without this the user types and sees nothing until the commit. */
static void draw_composition(const FrameContext *frame, const Session *session,
                             int cursor_column, int cursor_row)
{
    App *app = frame->app;
    const char *text = session->composing;
    int column = cursor_column;

    if (session->composing_length == 0)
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
    uint32_t pane_id;
    GhosttyRenderStateColors colors;
    ColorScheme scheme;
    float opacity;
    bool valid, unavailable, search_open;

    /* Cached window.background_image texture and squircle-masked composite. */
    SDL_Texture          *bg_src_tex;
    int                   bg_src_w, bg_src_h;
    char                  bg_path[512];
    int                   bg_req_w, bg_req_h;
    bool                  bg_attempted;
    SDL_Texture          *bg_masked_tex;
    int                   bg_masked_w, bg_masked_h, bg_masked_radius;
    SettingsBackgroundFit bg_masked_fit;
    float                 bg_masked_align_x, bg_masked_align_y;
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

static void cache_release_background_image(struct RenderCache *cache)
{
    if (!cache)
        return;
    if (cache->bg_src_tex) {
        SDL_DestroyTexture(cache->bg_src_tex);
        cache->bg_src_tex = NULL;
    }
    if (cache->bg_masked_tex) {
        SDL_DestroyTexture(cache->bg_masked_tex);
        cache->bg_masked_tex = NULL;
    }
    cache->bg_src_w = 0;
    cache->bg_src_h = 0;
    cache->bg_req_w = 0;
    cache->bg_req_h = 0;
    cache->bg_path[0] = '\0';
    cache->bg_attempted = false;
    cache->bg_masked_w = 0;
    cache->bg_masked_h = 0;
    cache->bg_masked_radius = -1;
}

void render_invalidate(App *app)
{
    if (app && app->render_cache) {
        app->render_cache->valid = false;
        app->render_cache->unavailable = false;
    }
}

void render_invalidate_background_image(App *app)
{
    if (app && app->render_cache)
        cache_release_background_image(app->render_cache);
}

void render_free(App *app)
{
    if (!app || !app->render_cache)
        return;
    cache_release_background_image(app->render_cache);
    cache_release_rows(app->render_cache);
    SDL_free(app->render_cache);
    app->render_cache = NULL;
}

static struct RenderCache *cache_prepare(const FrameContext *frame,
                                          int width, int height)
{
    App *app = frame->app;
    struct RenderCache *cache = app->render_cache;
    bool changed;

    if (!cache) {
        cache = SDL_calloc(1, sizeof *cache);
        if (!cache)
            return NULL;
        app->render_cache = cache;
    }
    changed = cache->width != width || cache->height != height ||
              cache->rows != frame->rows || cache->columns != frame->columns ||
              cache->grid_left != frame->grid_left || cache->grid_top != frame->grid_top ||
              cache->cell_width != app->glyphs.cell_width ||
              cache->cell_height != app->glyphs.cell_height;
    if (changed) {
        cache_release_rows(cache);
        cache->unavailable = false;
        cache->width = width;
        cache->height = height;
        cache->rows = frame->rows;
        cache->columns = frame->columns;
        cache->grid_left = frame->grid_left;
        cache->grid_top = frame->grid_top;
        cache->cell_width = app->glyphs.cell_width;
        cache->cell_height = app->glyphs.cell_height;
    }
    if (cache->unavailable || width <= 0 || height <= 0 || frame->rows <= 0 ||
        frame->columns <= 0 || app->glyphs.cell_height <= 0 ||
        app->glyphs.cell_height > INT_MAX / 2 ||
        (size_t)frame->rows > SIZE_MAX / (size_t)frame->columns)
        return NULL;
    if (!cache->row) {
        cache->row = SDL_calloc((size_t)frame->rows, sizeof *cache->row);
        cache->scratch = SDL_calloc((size_t)frame->rows, sizeof *cache->scratch);
        cache->search_cells = SDL_calloc((size_t)frame->rows * (size_t)frame->columns, 1);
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
    int       cursor_index;
    CellStyle style;
    bool      hyperlink;
} TextRun;

/* Only plain narrow ASCII leaves the per-cell path: fallbacks, wide cells,
 * combining clusters and block cursors (which invert the glyph colour) need
 * their own drawing rules. Non-block cursors (underline, bar, hollow) are
 * drawn over the run without splitting it. */
static bool run_can_hold(const FrameContext *frame, const Glyphs *glyphs,
                         const CellPaint *cell, const CellStyle *style)
{
    bool block_cursor = cell->at_cursor &&
                        frame->cursor_style == GHOSTTY_CURSOR_STYLE_BLOCK;

    return !cell->wide && !block_cursor && !style->hidden &&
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
    float y = cell_y(frame, row_position) - frame->row_offset;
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
    if (run->cursor_index >= 0 && run->cursor_index < run->length) {
        CellPaint cursor_cell;

        memset(&cursor_cell, 0, sizeof cursor_cell);
        cursor_cell.column = run->column + run->cursor_index;
        cursor_cell.row = row_position;
        cursor_cell.at_cursor = true;
        draw_cell_cursor(frame, &cursor_cell, &run->style);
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
    while (column < frame->columns &&
           ghostty_render_state_row_cells_next(term->cell_iterator)) {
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
        if (frame->focused && row_position >= 0)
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
                       run_can_hold(frame, &app->glyphs, &cell, &style);
            if (run_active &&
                (run.length >= TEXT_RUN_BYTES || !can_hold ||
                 !run_matches(&run, &cell, &style))) {
                run_flush(frame, &run, row_position);
                run_active = false;
            }
            if (can_hold) {
                if (!run_active) {
                    run.column = column;
                    run.cursor_index = -1;
                    run.style = style;
                    run.hyperlink = cell.hyperlink;
                    run.length = 0;
                    run_active = true;
                }
                if (cell.at_cursor)
                    run.cursor_index = run.length;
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
                       struct RenderCache *cache, uint32_t pane_id,
                       bool cursor_drawn, int cursor_column, int cursor_row,
                       uint64_t search_offset,
                       bool *out_full)
{
    App *app = frame->app;
    Term *term = &session->term;
    GhosttyRenderStateDirty damage = GHOSTTY_RENDER_STATE_DIRTY_FULL;
    bool full = !cache->valid;
    int i;

    if (ghostty_render_state_get(term->render_state,
            GHOSTTY_RENDER_STATE_DATA_DIRTY, &damage) != GHOSTTY_SUCCESS ||
        cache->session != session || cache->pane_id != pane_id ||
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
    frame->row_offset = 0;
    if (!SDL_SetRenderTarget(app->renderer, NULL))
        return false;
    *out_full = full;
    return true;
}

/* Composite one layer of every cached row. Transparent pixels leave whatever
 * was drawn underneath alone, which is what keeps image layers visible. */
static bool grid_composite(App *app, struct RenderCache *cache, DrawPhase phase,
                           const FoldView *fold)
{
    int d;

    /* d is the display row; with folded output, a cached row can be drawn
     * lower than its viewport row, or not at all. */
    for (d = 0; d < cache->rows; d++) {
        SDL_Texture *texture;
        int i = d;
        float dest_height = (float)(cache->cell_height *
                                    (phase == DRAW_BACKGROUND ? 1 : 2));
        SDL_FRect destination = { 0.0f,
            (float)(cache->grid_top + d * cache->cell_height),
            (float)cache->width, dest_height };

        if (fold) {
            if (d >= fold->rows || fold->slot[d].kind != FOLD_SLOT_VIEWPORT)
                continue;
            i = fold->slot[d].viewport_row;
        }
        if (i < 0 || i >= cache->rows || !cache->row[i].valid)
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
        if (frame->fold) {
            int d = y < frame->fold->rows ? frame->fold->display_of[y] : -1;

            if (d < 0)
                continue;
            frame->row_offset = (y - d) * frame->app->glyphs.cell_height;
        }
        paint_row(frame, session, y, selection_start, selection_end,
                  cursor_drawn, cursor_column, cursor_row, search_offset,
                  phase);
        frame->row_offset = 0;
    }
    return true;
}

/* IP-102: with folded output, history above the viewport slides down into
 * the window. Those rows are not in the render state, so they are painted
 * straight from the screen through grid references. */
static bool fold_color(const GhosttyStyleColor *color,
                       const GhosttyRenderStateColors *colors, GhosttyColorRgb *out)
{
    switch (color->tag) {
    case GHOSTTY_STYLE_COLOR_PALETTE:
        *out = colors->palette[color->value.palette];
        return true;
    case GHOSTTY_STYLE_COLOR_RGB:
        *out = color->value.rgb;
        return true;
    default:
        return false;
    }
}

static void paint_history_row(FrameContext *frame, Session *session, int display_row,
                              uint64_t screen_row, DrawPhase phase)
{
    Term *term = &session->term;

    for (int x = 0; x < frame->columns; x++) {
        GhosttyGridRef ref = { 0 };
        GhosttyCell raw = 0;
        GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
        GhosttyCellContentTag tag = GHOSTTY_CELL_CONTENT_CODEPOINT;
        CellPaint cell;
        uint32_t cps[16];
        size_t count = 0;
        char text[64];
        size_t length = 0;

        if (!term_screen_ref(term, x, screen_row, &ref) ||
            ghostty_grid_ref_cell(&ref, &raw) != GHOSTTY_SUCCESS)
            return;
        (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide);
        if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL)
            continue;
        memset(&cell, 0, sizeof cell);
        cell.column = x;
        cell.row = display_row;
        cell.wide = wide == GHOSTTY_CELL_WIDE_WIDE;
        (void)ghostty_grid_ref_style(&ref, &cell.style);
        cell.has_foreground = fold_color(&cell.style.fg_color, &frame->colors,
                                         &cell.foreground);
        cell.has_background = fold_color(&cell.style.bg_color, &frame->colors,
                                         &cell.background);
        (void)ghostty_cell_get(raw, GHOSTTY_CELL_DATA_CONTENT_TAG, &tag);
        if (tag == GHOSTTY_CELL_CONTENT_BG_COLOR_PALETTE) {
            GhosttyColorPaletteIndex index = 0;

            if (ghostty_cell_get(raw, GHOSTTY_CELL_DATA_COLOR_PALETTE, &index) == GHOSTTY_SUCCESS) {
                cell.background = frame->colors.palette[index];
                cell.has_background = true;
            }
        } else if (tag == GHOSTTY_CELL_CONTENT_BG_COLOR_RGB) {
            cell.has_background = ghostty_cell_get(raw, GHOSTTY_CELL_DATA_COLOR_RGB,
                                                   &cell.background) == GHOSTTY_SUCCESS;
        } else if (ghostty_grid_ref_graphemes(&ref, cps, SDL_arraysize(cps), &count) ==
                   GHOSTTY_SUCCESS) {
            for (size_t i = 0; i < count && length + 4 < sizeof text; i++)
                length += term_utf8_encode(cps[i], text + length);
        }
        cell.text = (const uint8_t *)text;
        cell.text_length = length;
        if (phase == DRAW_BACKGROUND) {
            draw_cell_background(frame, &cell);
        } else {
            CellStyle style;

            resolve_cell_style(frame, &cell, &style);
            draw_cell_glyph(frame, &cell, &style, false);
            draw_cell_decorations(frame, &cell, &style);
        }
    }
}

static void draw_fold_rows(FrameContext *frame, Session *session, DrawPhase phase)
{
    const FoldView *fold = frame->fold;
    int saved = frame->row_offset;

    if (!fold)
        return;
    /* These rows are drawn straight to the window, not to a row texture. */
    frame->row_offset = 0;
    for (int d = 0; d < fold->rows; d++)
        if (fold->slot[d].kind == FOLD_SLOT_SCREEN)
            paint_history_row(frame, session, d, fold->slot[d].screen_row, phase);
    frame->row_offset = saved;
}


static void draw_image_layer(const FrameContext *frame, Session *session,
                             ImageCache **images, GhosttyImageLayer layer)
{
    App *app = frame->app;
    if (images)
        images_draw(images, app->renderer, &session->term, layer,
                    frame->grid_left, frame->grid_top,
                    frame->columns * app->glyphs.cell_width,
                    frame->rows * app->glyphs.cell_height);
}

static bool draw_grid(FrameContext *frame, Session *session,
                      struct RenderCache *cache, ImageCache **images,
                      bool cursor_drawn, int cursor_column, int cursor_row,
                      uint64_t search_offset)
{
    draw_image_layer(frame, session, images, GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND);
    if (cache ? !grid_composite(frame->app, cache, DRAW_BACKGROUND, frame->fold)
              : !grid_direct(frame, session, DRAW_BACKGROUND, cursor_drawn,
                             cursor_column, cursor_row, search_offset))
        return false;
    draw_fold_rows(frame, session, DRAW_BACKGROUND);
    draw_image_layer(frame, session, images, GHOSTTY_IMAGE_LAYER_BELOW_TEXT);
    if (cache ? !grid_composite(frame->app, cache, DRAW_TEXT, frame->fold)
              : !grid_direct(frame, session, DRAW_TEXT, cursor_drawn,
                             cursor_column, cursor_row, search_offset))
        return false;
    draw_fold_rows(frame, session, DRAW_TEXT);
    draw_image_layer(frame, session, images, GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
    return true;
}

static void tick_images(App *app, Term *term, uint64_t now_ms)
{
    uint64_t next_ms = 0;

    /* IP-301: with reduced motion animated images keep their frame. */
    if (app->a11y.reduced_motion)
        return;
    /* Ticking invalidates image handles; do it before capturing this state. */
    if (term_animation_tick(term, now_ms, &next_ms)) {
        if (!next_ms)
            next_ms = now_ms + IMAGE_MIN_FRAME_MS;
        if (!app->image_next_ms || next_ms < app->image_next_ms)
            app->image_next_ms = next_ms;
    }
}

static bool capture_grid(FrameContext *frame, Term *term)
{
    App *app = frame->app;

    if (ghostty_render_state_update(term->render_state, term->handle) != GHOSTTY_SUCCESS)
        return false;
    frame->colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    ghostty_render_state_get(term->render_state, GHOSTTY_RENDER_STATE_DATA_COLORS,
                             &frame->colors);
    frame->default_foreground = style_color(frame->colors.foreground, 1.0f);
    frame->default_background = (SDL_Color){ app->settings.colors.background.r,
        app->settings.colors.background.g, app->settings.colors.background.b, 255 };
    frame->cursor_color = frame->colors.cursor_has_value
        ? style_color(frame->colors.cursor, 1.0f) : frame->default_foreground;
    frame->cursor_style = GHOSTTY_CURSOR_STYLE_BLOCK;
    return true;
}

static void draw_fitted_image(SDL_Renderer *renderer, SDL_Texture *tex,
                              int img_w, int img_h, int width, int height,
                              SettingsBackgroundFit fit,
                              float align_x, float align_y, float opacity)
{
    if (!tex || img_w <= 0 || img_h <= 0 || width <= 0 || height <= 0)
        return;

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaModFloat(tex, opacity);

    switch (fit) {
    case SETTINGS_BG_FIT_COVER: {
        float sx = (float)width / (float)img_w;
        float sy = (float)height / (float)img_h;
        float scale = sx > sy ? sx : sy;
        float src_w = (float)width / scale;
        float src_h = (float)height / scale;
        if (src_w > (float)img_w) src_w = (float)img_w;
        if (src_h > (float)img_h) src_h = (float)img_h;
        SDL_FRect src = {
            (img_w - src_w) * align_x,
            (img_h - src_h) * align_y,
            src_w,
            src_h,
        };
        SDL_FRect dst = { 0.0f, 0.0f, (float)width, (float)height };
        SDL_RenderTexture(renderer, tex, &src, &dst);
        break;
    }
    case SETTINGS_BG_FIT_CONTAIN: {
        float sx = (float)width / (float)img_w;
        float sy = (float)height / (float)img_h;
        float scale = sx < sy ? sx : sy;
        float draw_w = (float)img_w * scale;
        float draw_h = (float)img_h * scale;
        SDL_FRect dst = {
            ((float)width - draw_w) * align_x,
            ((float)height - draw_h) * align_y,
            draw_w,
            draw_h,
        };
        SDL_RenderTexture(renderer, tex, NULL, &dst);
        break;
    }
    case SETTINGS_BG_FIT_STRETCH: {
        SDL_FRect dst = { 0.0f, 0.0f, (float)width, (float)height };
        SDL_RenderTexture(renderer, tex, NULL, &dst);
        break;
    }
    case SETTINGS_BG_FIT_CENTER: {
        float dst_x = ((float)width - (float)img_w) * align_x;
        float dst_y = ((float)height - (float)img_h) * align_y;
        float src_x = 0.0f, src_y = 0.0f;
        float draw_w = (float)img_w, draw_h = (float)img_h;
        if (dst_x < 0.0f) {
            src_x = -dst_x;
            draw_w += dst_x;
            dst_x = 0.0f;
        }
        if (dst_y < 0.0f) {
            src_y = -dst_y;
            draw_h += dst_y;
            dst_y = 0.0f;
        }
        if (dst_x + draw_w > (float)width)
            draw_w = (float)width - dst_x;
        if (dst_y + draw_h > (float)height)
            draw_h = (float)height - dst_y;
        if (draw_w > 0.0f && draw_h > 0.0f) {
            SDL_FRect src = { src_x, src_y, draw_w, draw_h };
            SDL_FRect dst = { dst_x, dst_y, draw_w, draw_h };
            SDL_RenderTexture(renderer, tex, &src, &dst);
        }
        break;
    }
    case SETTINGS_BG_FIT_TILE: {
        for (int y = 0; y < height; y += img_h) {
            int th = height - y < img_h ? height - y : img_h;
            for (int x = 0; x < width; x += img_w) {
                int tw = width - x < img_w ? width - x : img_w;
                SDL_FRect src = { 0.0f, 0.0f, (float)tw, (float)th };
                SDL_FRect dst = { (float)x, (float)y, (float)tw, (float)th };
                SDL_RenderTexture(renderer, tex, &src, &dst);
            }
        }
        break;
    }
    }

    SDL_SetTextureAlphaModFloat(tex, 1.0f);
}

static bool has_svg_suffix(const char *path)
{
    size_t len = path ? strlen(path) : 0;
    return len >= 4 && SDL_strcasecmp(path + len - 4, ".svg") == 0;
}

static void draw_window_background_image(App *app, int width, int height,
                                         int radius)
{
    const char *path = app->settings.background_image;
    float opacity = app->settings.background_image_opacity;
    SettingsBackgroundFit fit = app->settings.background_image_fit;
    float align_x = app->settings.background_image_align_x;
    float align_y = app->settings.background_image_align_y;

    if (!path[0] || opacity <= 0.0f || width <= 0 || height <= 0)
        return;

    struct RenderCache *cache = app->render_cache;
    if (!cache) {
        cache = SDL_calloc(1, sizeof *cache);
        if (!cache)
            return;
        cache->bg_masked_radius = -1;
        app->render_cache = cache;
    }

    bool svg = has_svg_suffix(path);
    int req_w = svg ? width : 0;
    int req_h = svg ? height : 0;
    bool need_load = !cache->bg_attempted ||
                     strcmp(cache->bg_path, path) != 0 ||
                     (svg && (cache->bg_req_w != req_w ||
                              cache->bg_req_h != req_h));
    if (need_load) {
        cache_release_background_image(cache);
        SDL_strlcpy(cache->bg_path, path, sizeof cache->bg_path);
        cache->bg_req_w = req_w;
        cache->bg_req_h = req_h;
        cache->bg_attempted = true;
        cache->bg_src_tex = chrome_load_config_image(
            app, path, req_w, req_h, &cache->bg_src_w, &cache->bg_src_h);
    }

    if (!cache->bg_src_tex || cache->bg_src_w <= 0 || cache->bg_src_h <= 0)
        return;

    int eff_radius = radius;
    if (eff_radius * 2 > width)
        eff_radius = width / 2;
    if (eff_radius * 2 > height)
        eff_radius = height / 2;

    if (eff_radius > 0 && app->panel.fill_corner) {
        bool need_mask = !cache->bg_masked_tex ||
                         cache->bg_masked_w != width ||
                         cache->bg_masked_h != height ||
                         cache->bg_masked_radius != eff_radius ||
                         cache->bg_masked_fit != fit ||
                         cache->bg_masked_align_x != align_x ||
                         cache->bg_masked_align_y != align_y;
        if (need_mask) {
            if (cache->bg_masked_tex) {
                SDL_DestroyTexture(cache->bg_masked_tex);
                cache->bg_masked_tex = NULL;
            }
            SDL_Texture *target = SDL_CreateTexture(
                app->renderer, SDL_PIXELFORMAT_RGBA32,
                SDL_TEXTUREACCESS_TARGET, width, height);
            if (target) {
                SDL_SetTextureBlendMode(target, SDL_BLENDMODE_BLEND);
                SDL_Texture *prev = SDL_GetRenderTarget(app->renderer);
                if (SDL_SetRenderTarget(app->renderer, target)) {
                    SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_NONE);
                    SDL_SetRenderDrawColor(app->renderer, 0, 0, 0, 0);
                    SDL_RenderClear(app->renderer);
                    SDL_SetRenderDrawBlendMode(app->renderer, SDL_BLENDMODE_BLEND);
                    draw_fitted_image(app->renderer, cache->bg_src_tex,
                                      cache->bg_src_w, cache->bg_src_h,
                                      width, height, fit, align_x, align_y, 1.0f);

                    /* Multiply destination alpha by the 4x4 antialiased
                     * squircle corner mask so the image stays strictly inside
                     * rounded custom window frames. */
                    SDL_BlendMode mask_mode = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE,
                        SDL_BLENDOPERATION_ADD,
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
                        SDL_BLENDOPERATION_ADD);
                    SDL_Texture *mask = app->panel.fill_corner;
                    float fr = (float)eff_radius;
                    SDL_FRect c_tl = { 0.0f, 0.0f, fr, fr };
                    SDL_FRect c_tr = { (float)width - fr, 0.0f, fr, fr };
                    SDL_FRect c_bl = { 0.0f, (float)height - fr, fr, fr };
                    SDL_FRect c_br = { (float)width - fr, (float)height - fr, fr, fr };
                    SDL_SetTextureColorMod(mask, 255, 255, 255);
                    SDL_SetTextureAlphaMod(mask, 255);
                    SDL_SetTextureBlendMode(mask, mask_mode);
                    SDL_RenderTextureRotated(app->renderer, mask, NULL, &c_tl,
                                             0.0, NULL, SDL_FLIP_NONE);
                    SDL_RenderTextureRotated(app->renderer, mask, NULL, &c_tr,
                                             0.0, NULL, SDL_FLIP_HORIZONTAL);
                    SDL_RenderTextureRotated(app->renderer, mask, NULL, &c_bl,
                                             0.0, NULL, SDL_FLIP_VERTICAL);
                    SDL_RenderTextureRotated(app->renderer, mask, NULL, &c_br,
                                             0.0, NULL,
                                             SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL);
                    SDL_SetTextureBlendMode(mask, SDL_BLENDMODE_BLEND);
                    SDL_SetRenderTarget(app->renderer, prev);

                    cache->bg_masked_tex = target;
                    cache->bg_masked_w = width;
                    cache->bg_masked_h = height;
                    cache->bg_masked_radius = eff_radius;
                    cache->bg_masked_fit = fit;
                    cache->bg_masked_align_x = align_x;
                    cache->bg_masked_align_y = align_y;
                } else {
                    SDL_DestroyTexture(target);
                }
            }
        }
        if (cache->bg_masked_tex) {
            SDL_FRect full = { 0.0f, 0.0f, (float)width, (float)height };
            SDL_SetTextureAlphaModFloat(cache->bg_masked_tex, opacity);
            SDL_RenderTexture(app->renderer, cache->bg_masked_tex, NULL, &full);
            SDL_SetTextureAlphaModFloat(cache->bg_masked_tex, 1.0f);
            return;
        }
    }

    draw_fitted_image(app->renderer, cache->bg_src_tex,
                      cache->bg_src_w, cache->bg_src_h,
                      width, height, fit, align_x, align_y, opacity);
}

static void draw_window_background(App *app, SDL_Color default_background,
                                   int width, int height)
{
    SDL_Renderer *renderer = app->renderer;
    int radius = chrome_corner_radius(app);
    bool has_bg_image = app->settings.background_image[0] != '\0' &&
                        app->settings.background_image_opacity > 0.0f;

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);

    /* The panel is the default terminal backdrop; images go over it. */
    if (window_backdrop_is_glass(app->backdrop)) {
        glass_draw(&app->glass, renderer, width, height, radius,
                   default_background, app->panel_opacity,
                   app->backdrop == WINDOW_BACKDROP_GLASS_DARK,
                   app->link_pointer_valid,
                   app->link_pointer_x * app->display_scale,
                   app->link_pointer_y * app->display_scale);
        if (has_bg_image)
            draw_window_background_image(app, width, height, radius);
    } else if (app->backdrop != WINDOW_BACKDROP_PANEL && radius > 0) {
        GlassMaterial mat = app->backdrop == WINDOW_BACKDROP_MICA_ALT
            ? GLASS_MATERIAL_MICA_ALT
            : (app->backdrop == WINDOW_BACKDROP_ACRYLIC
                ? GLASS_MATERIAL_ACRYLIC : GLASS_MATERIAL_MICA);
        SDL_Color no_fill = { 0, 0, 0, 0 };
        glass_draw_material(&app->glass, renderer, width, height, radius,
                            default_background, app->panel_opacity,
                            mat, false, 0.0f, 0.0f);
        if (has_bg_image)
            draw_window_background_image(app, width, height, radius);
        panel_draw(&app->panel, renderer, width, height, radius, no_fill,
                   CHROME_PANEL_BORDER);
    } else {
        SDL_Color no_fill = { 0, 0, 0, 0 };
        SDL_Color no_border = { 0, 0, 0, 0 };
        panel_draw(&app->panel, renderer, width, height, radius,
                   chrome_panel_fill_color(app),
                   has_bg_image ? no_border : CHROME_PANEL_BORDER);
        if (has_bg_image) {
            draw_window_background_image(app, width, height, radius);
            panel_draw(&app->panel, renderer, width, height, radius, no_fill,
                       CHROME_PANEL_BORDER);
        }
    }
    lua_render_draw_background(app);
    chrome_draw_title_bar(app, width, height);
}

static void draw_dividers(SDL_Renderer *renderer, const SplitNode *node)
{
    if (!node || node->kind != SPLIT_NODE_BRANCH)
        return;
    if (node->div_w > 0 && node->div_h > 0)
        chrome_fill_rect(renderer, (float)node->div_x, (float)node->div_y,
                         (float)node->div_w, (float)node->div_h,
                         CHROME_PANEL_BORDER);
    draw_dividers(renderer, node->first);
    draw_dividers(renderer, node->second);
}

static SDL_Color pane_outline_color(const App *app, bool focused)
{
    if (focused && app->settings.colors.has_accent) {
        ColorRgb a = app->settings.colors.accent;
        return (SDL_Color){ a.r, a.g, a.b, 88 };
    }
    ColorRgb f = app->settings.colors.foreground;
    return (SDL_Color){ f.r, f.g, f.b, focused ? 88 : 20 };
}

static void draw_pane_card(App *app, const Pane *pane, bool focused)
{
    int radius = pane->card_radius;
    float scale = app->display_scale > 0.0f ? app->display_scale : 1.0f;
    float border = SDL_max(1.0f, scale * 0.75f);

    if (pane->w <= 0 || pane->h <= 0)
        return;

    /* Panes have no surface of their own: default terminal cells stay
     * transparent so the window's backdrop (panel, mica, acrylic, or glass)
     * shows through exactly as it did before cards. The rounded outline is
     * the only pane chrome. */
    ui_render_stroke_rounded_rect(app->renderer, (float)pane->x,
                                  (float)pane->y, (float)pane->w,
                                  (float)pane->h, (float)radius, border,
                                  pane_outline_color(app, focused));
}

static void draw_pane_cards(App *app, const Tab *tab)
{
    Pane *panes[LAYOUT_MAX_PANES];
    int count;

    if (!app || !tab || !app->settings.pane_cards)
        return;
    count = layout_collect_tab_panes(&app->layout, tab, panes,
                                     LAYOUT_MAX_PANES);
    for (int i = 0; i < count; i++) {
        Pane *pane = panes[i];
        if (!pane || !pane->visible)
            continue;
        draw_pane_card(app, pane, pane->id == tab->active_pane_id);
    }
}

static bool clip_pane(SDL_Renderer *renderer, const Pane *pane)
{
    SDL_Rect clip;

    if (pane->content_w > 0 && pane->content_h > 0)
        clip = (SDL_Rect){ pane->grid_left, pane->grid_top,
                           pane->content_w, pane->content_h };
    else
        clip = (SDL_Rect){ pane->x, pane->y, pane->w, pane->h };
    return SDL_SetRenderClipRect(renderer, &clip);
}

static void build_cursor_target(const FrameContext *frame, Session *session,
                                uint32_t pane_id,
                                const GhosttyRenderStateCursor *cursor_state,
                                bool cursor_valid, int cursor_column,
                                int cursor_row, char *glyph_buf,
                                size_t glyph_cap, CursorTarget *out)
{
    App *app = frame->app;
    Term *term = &session->term;

    *out = (CursorTarget){
        .pane_id = pane_id,
        .session = session,
        .style = frame->cursor_style,
        .cursor_color = frame->cursor_color,
        .text_cover_color = frame->default_background,
        .cell_w = (float)app->glyphs.cell_width,
        .cell_h = (float)app->glyphs.cell_height,
        .display_scale = app->display_scale > 0.0f ? app->display_scale : 1.0f,
        .window_focused = app_window_focused(app),
        .blinking = app->cursor_blinks,
        .basic_lit = app->cursor_lit,
        .visible = cursor_state->visible,
    };

    int target_col = cursor_column;
    if (cursor_state->wide_tail && target_col > 0)
        target_col--;

    int display_row = cursor_row;
    if (cursor_valid && frame->fold) {
        display_row = (cursor_row >= 0 && cursor_row < frame->fold->rows)
            ? frame->fold->display_of[cursor_row] : -1;
    }
    out->in_viewport = cursor_valid && display_row >= 0 &&
                       display_row < frame->rows &&
                       target_col >= 0 && target_col < frame->columns;
    if (out->in_viewport) {
        out->x = cell_x(frame, target_col);
        out->y = cell_y(frame, display_row);
    }

    if (ghostty_render_state_get(term->render_state,
            GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,
            &term->row_iterator) != GHOSTTY_SUCCESS)
        return;

    while (ghostty_render_state_row_iterator_next(term->row_iterator)) {
        int32_t y = 0;
        GhosttyRenderStateRowId id = {0};

        if (ghostty_render_state_row_get(term->row_iterator,
                GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y, &y) != GHOSTTY_SUCCESS ||
            y < 0 || y >= frame->rows)
            continue;

        bool id_ok = ghostty_render_state_row_get(term->row_iterator,
            GHOSTTY_RENDER_STATE_ROW_DATA_ID, &id) == GHOSTTY_SUCCESS;

        if (id_ok && app->cursor_fx.prev_row_id_valid &&
            id.bits[0] == app->cursor_fx.prev_row_id.bits[0] &&
            id.bits[1] == app->cursor_fx.prev_row_id.bits[1]) {
            int prev_disp = frame->fold
                ? (y < frame->fold->rows ? frame->fold->display_of[y] : -1)
                : (int)y;
            if (prev_disp >= 0)
                out->scroll_dy = cell_y(frame, prev_disp) - app->cursor_fx.prev_row_y;
        }

        if (out->in_viewport && (int)y == cursor_row) {
            out->row_id = id;
            out->row_id_valid = id_ok;
            if (ghostty_render_state_row_get(term->row_iterator,
                    GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                    &term->cell_iterator) == GHOSTTY_SUCCESS) {
                int col = 0;
                while (col <= target_col &&
                       ghostty_render_state_row_cells_next(term->cell_iterator)) {
                    GhosttyCell raw_cell = 0;
                    GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
                    ghostty_render_state_row_cells_get(term->cell_iterator,
                        GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw_cell);
                    ghostty_cell_get(raw_cell, GHOSTTY_CELL_DATA_WIDE, &wide);
                    if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL) {
                        col++;
                        continue;
                    }
                    if (col == target_col) {
                        GhosttyStyle style = {0};
                        GhosttyBuffer grapheme = {
                            .ptr = (uint8_t *)glyph_buf,
                            .cap = glyph_cap
                        };
                        out->wide = wide == GHOSTTY_CELL_WIDE_WIDE;
                        if (ghostty_render_state_row_cells_get(term->cell_iterator,
                                GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE,
                                &style) == GHOSTTY_SUCCESS) {
                            out->glyph_bold = (style.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0;
                            out->glyph_italic = (style.flags & GHOSTTY_STYLE_FLAG_ITALIC) != 0;
                            out->glyph_hidden = (style.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) != 0;
                        }
                        if (ghostty_render_state_row_cells_get(term->cell_iterator,
                                GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8,
                                &grapheme) == GHOSTTY_SUCCESS &&
                            grapheme.len > 0 && grapheme.len <= glyph_cap) {
                            out->glyph_utf8 = glyph_buf;
                            out->glyph_len = grapheme.len;
                        }
                        break;
                    }
                    col++;
                }
            }
        }
    }
}

static bool draw_unfocused_pane(App *app, const Pane *pane, uint64_t now_ms)
{
    Session *session = pane->session;
    FrameContext frame = { .app = app, .grid_left = pane->grid_left,
        .grid_top = pane->grid_top, .columns = pane->columns, .rows = pane->rows };

    tick_images(app, &session->term, now_ms);
    if (!capture_grid(&frame, &session->term) || !clip_pane(app->renderer, pane))
        return false;
    return draw_grid(&frame, session, NULL,
                     &app->images,
                     false, 0, 0, 0);
}

void render_frame(App *app)
{
    SDL_Renderer *renderer = app->renderer;
    Session *session = app_active_session(app);
    Term *term = session ? &session->term : NULL;
    const Tab *tab = app->layout_ready ? layout_active_tab(&app->layout) : NULL;
    uint32_t pane_id = tab ? tab->active_pane_id : 0;
    bool split = tab && tab->root && tab->root->kind == SPLIT_NODE_BRANCH;
    const Pane *focused = tab ? layout_find_pane(&app->layout, pane_id) : NULL;
    bool show_focused = !split || (focused && focused->visible);
    GhosttyRenderStateCursor cursor_state =
        GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
    GhosttyTerminalScrollbar search_bar = {0};
    Hyperlink hovered_link;
    FrameContext frame = { .app = app, .focused = true,
        .grid_left = focused ? focused->grid_left : app->grid_left,
        .grid_top = focused ? focused->grid_top : app->grid_top,
        .columns = focused ? focused->columns : app->columns,
        .rows = focused ? focused->rows : app->rows };
    struct RenderCache *cache = NULL;
    Pane *panes[LAYOUT_MAX_PANES];
    int painted = 0;
    int pixel_width;
    int pixel_height;
    int cursor_column = 0;
    int cursor_row = 0;
    bool cursor_drawn;
    bool cursor_valid = false;
    bool grid_painted = false;
    bool full = false;
    uint64_t now_ms;

    if (!term)
        return;

    if (session->search.open) {
        search_refresh(&session->search, term);
        term_scrollbar(term, &search_bar);
    }
    if (show_focused && app->link_pointer_valid && app->glyphs.cell_width > 0 &&
        app->glyphs.cell_height > 0 &&
        app->link_pointer_x >= frame.grid_left &&
        app->link_pointer_y >= frame.grid_top &&
        chrome_search_hit(app, app->link_pointer_x, app->link_pointer_y) ==
            CHROME_SEARCH_NONE) {
        int x = (int)((app->link_pointer_x - frame.grid_left) /
                      app->glyphs.cell_width);
        int y = (int)((app->link_pointer_y - frame.grid_top) /
                      app->glyphs.cell_height);
        if (x < frame.columns && y < frame.rows &&
            hyperlink_at(term, x, y, &hovered_link))
            frame.hovered_link = &hovered_link;
    }

    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    lua_render_prepare(app, pixel_width, pixel_height);

    now_ms = SDL_GetTicks();
    app->image_next_ms = 0;
    if (show_focused)
        tick_images(app, term, now_ms);
    if (!capture_grid(&frame, term)) {
        render_invalidate(app);
        return;
    }

    if (ghostty_render_state_get(term->render_state,
                                 GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                 &cursor_state) == GHOSTTY_SUCCESS) {
        frame.cursor_style = cursor_state.visual_style;
        app->cursor_blinks = cursor_state.blinking;
        if (cursor_state.visible && cursor_state.viewport_has_value) {
            cursor_column = cursor_state.viewport_x;
            cursor_row = cursor_state.viewport_y;
            cursor_valid = true;
        }
    }
    /* A configured shape wins over what the program asked for. Auto keeps
     * the DECSCUSR style from the render state. */
    switch (app->settings.cursor_shape) {
    case SETTINGS_CURSOR_BLOCK:
        frame.cursor_style = GHOSTTY_CURSOR_STYLE_BLOCK;
        break;
    case SETTINGS_CURSOR_BAR:
        frame.cursor_style = GHOSTTY_CURSOR_STYLE_BAR;
        break;
    case SETTINGS_CURSOR_UNDERLINE:
        frame.cursor_style = GHOSTTY_CURSOR_STYLE_UNDERLINE;
        break;
    case SETTINGS_CURSOR_BLOCK_HOLLOW:
        frame.cursor_style = GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
        break;
    default:
        break;
    }
    bool use_cursor_fx = app->settings.cursor_fx;
    cursor_drawn = !use_cursor_fx && cursor_valid &&
                   (!app->cursor_blinks || app->cursor_lit);

    /* Only the focused grid uses row textures. Build them before drawing to
     * the window so target failures can fall back without redrawing chrome. */
    if (show_focused) {
        cache = cache_prepare(&frame, pixel_width, pixel_height);
        if (cache && !grid_build(&frame, session, cache, pane_id, cursor_drawn,
                                 cursor_column, cursor_row, search_bar.offset, &full)) {
            if (!SDL_SetRenderTarget(renderer, NULL)) {
                render_invalidate(app);
                return;
            }
            cache_release_rows(cache);
            cache->unavailable = true;
            cache = NULL;
            frame.row_offset = 0;
        }
    }

    /* IP-102: folded command output, applied when the rows are placed (the
     * row textures themselves do not change). */
    frame.fold = blocks_ui_prepare(app, show_focused ? session : NULL, frame.rows);

    draw_window_background(app, frame.default_background, pixel_width, pixel_height);

    if (show_focused && (!focused || clip_pane(renderer, focused))) {
        grid_painted = draw_grid(&frame, session, cache,
                                 &app->images,
                                 cursor_drawn, cursor_column, cursor_row,
                                 search_bar.offset);
        if (cache && !grid_painted) {
            /* Don't present a partially composited grid. The next frame
             * will paint directly, without calling Lua twice in this frame. */
            SDL_Event event = { .type = SDL_EVENT_USER };
            event.user.code = APP_EVENT_IMAGE;
            SDL_SetRenderClipRect(renderer, NULL);
            cache_release_rows(cache);
            cache->unavailable = true;
            SDL_PushEvent(&event);
            return;
        }
        if (cache) {
            cache->valid = true;
            if (full) {
                cache->session = session;
                cache->pane_id = pane_id;
                cache->colors = frame.colors;
                cache->scheme = app->settings.colors;
                cache->opacity = app->panel_opacity;
            }
            cache->search_open = session->search.open;
        }

        if (use_cursor_fx) {
            char glyph_buf[128];
            CursorTarget target;
            bool jumped = false;
            uint64_t wake_ms = 0;
            build_cursor_target(&frame, session, pane_id,
                                &cursor_state, cursor_valid, cursor_column,
                                cursor_row, glyph_buf, sizeof glyph_buf,
                                &target);
            if (cursor_fx_step(&app->cursor_fx, &app->settings, &target,
                               SDL_GetTicksNS(), now_ms, &jumped, &wake_ms))
                app->needs_redraw = true;
            app->cursor_wake_ms = wake_ms;
            if (jumped)
                app->cursor_lit = true;
            cursor_fx_draw(&app->cursor_fx, renderer, &app->glyphs,
                           &app->settings, &target);
        } else {
            app->cursor_wake_ms = 0;
        }

        /* The preedit stays visible during the cursor's blink-off phase. */
        if (cursor_valid && !session->search.open) {
            draw_composition(&frame, session, cursor_column, cursor_row);
            update_text_input_area(&frame, cursor_column, cursor_row);
        }
    }

    /* The focused grid may have left the card content clip active. Chrome,
     * Clay panels, the status bar, and overlays all need the full window. */
    if (!split)
        SDL_SetRenderClipRect(renderer, NULL);
    if (show_focused && grid_painted)
        blocks_ui_draw(app, session, (float)frame.grid_left, (float)frame.grid_top,
                       frame.columns, frame.rows);

    if (split) {
        if (!tab->zoomed_pane_id) {
            int count = layout_collect_tab_panes(&app->layout, tab, panes,
                                                 LAYOUT_MAX_PANES);
            /* Keep successful entries at the front for the post-present clean. */
            for (int i = 0; i < count; i++) {
                Pane *pane = panes[i];
                if (pane != focused && pane->visible && pane->session &&
                    draw_unfocused_pane(app, pane, now_ms))
                    panes[painted++] = pane;
            }
        }
        SDL_SetRenderClipRect(renderer, NULL);
        if (app->settings.pane_cards)
            draw_pane_cards(app, tab);
        else
            draw_dividers(renderer, tab->root);
    }

    if (show_focused)
        chrome_draw_scrollbar(app);
    ui_render_frame(app, app->ui_layout, renderer);
    chrome_draw_statusbar(app, pixel_width, pixel_height, frame.default_foreground);

    /* Visual bell flash overlay, when active. */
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
    /* IP-205: the pane as it is, before overlays, for save_screen's PNG. */
    if (app->snapshot_pane) {
        Pane *shot_pane = layout_find_pane(&app->layout, app->snapshot_pane);
        app->snapshot_pane = 0;
        if (shot_pane && shot_pane->w > 0 && shot_pane->h > 0) {
            SDL_Rect r = { shot_pane->x, shot_pane->y, shot_pane->w, shot_pane->h };
            if (app->snapshot)
                SDL_DestroySurface(app->snapshot);
            app->snapshot = SDL_RenderReadPixels(renderer, &r);
        }
    }
    recording_draw(app);
    policy_ui_draw_badge(app);   /* IP-307 */
    lua_render_draw_overlay(app);
    chrome_draw_search(app);
    copy_mode_draw(app);
    hints_draw(app);
    approvals_ui_draw(app);
    palette_ui_draw(app);
    tab_ui_draw(app);
    toast_render(app);

    /* Automation (TERMICA_AUTOMATION=1): save this frame before it is
     * presented, while the back buffer still holds it. */
    if (app->screenshot_path[0]) {
        SDL_Surface *shot = SDL_RenderReadPixels(renderer, NULL);
        if (shot) {
            SDL_SaveBMP(shot, app->screenshot_path);
            SDL_DestroySurface(shot);
        }
        app->screenshot_path[0] = '\0';
    }

    /* Only consume damage for grids that reached the presented frame. */
    if (SDL_RenderPresent(renderer)) {
        if (grid_painted)
            ghostty_render_state_clean(term->render_state);
        else if (show_focused)
            render_invalidate(app);
        for (int i = 0; i < painted; i++)
            ghostty_render_state_clean(panes[i]->session->term.render_state);
    } else {
        render_invalidate(app);
    }
    if (search_pending(&session->search)) {
        SDL_Event event = { .type = SDL_EVENT_USER };
        event.user.code = APP_EVENT_SEARCH;
        SDL_PushEvent(&event);
    }
}
