/*
 * termica - window chrome: layout geometry, title bar, scrollbar and status bar.
 * See chrome.h.
 */
#include "chrome.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef TERMICA_HAS_PLUTOSVG
#include <plutosvg.h>
#endif

#ifdef _WIN32
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <windows.h>
#include <wincodec.h>
#endif

const SDL_Color CHROME_PANEL_BG     = {  14,  18,  22, 255 };
const SDL_Color CHROME_PANEL_BORDER = {  90, 100, 112, PANEL_BORDER_ALPHA };
const SDL_Color CHROME_STATUS_TEXT  = { 130, 138, 148, 255 };
const SDL_Color CHROME_TITLE_TEXT   = { 205, 212, 220, 255 };

/* The three containers the status bar lays out into. */
enum {
    STATUSBAR_LEFT = 0,
    STATUSBAR_CENTER,
    STATUSBAR_RIGHT
};

void chrome_fill_rect(SDL_Renderer *renderer, float x, float y, float width,
                      float height, SDL_Color color)
{
    SDL_FRect rectangle;

    if (width <= 0.0f || height <= 0.0f)
        return;
    rectangle.x = x;
    rectangle.y = y;
    rectangle.w = width;
    rectangle.h = height;
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
    SDL_RenderFillRect(renderer, &rectangle);
}

/* The fill color of the panel: its own background in panel mode, a tint
 * over a DWM backdrop. */
SDL_Color chrome_panel_fill_color(const App *app)
{
    SDL_Color color;
    float opacity = app->panel_opacity;

    color.r = app->settings.colors.background.r;
    color.g = app->settings.colors.background.g;
    color.b = app->settings.colors.background.b;
    if (app->backdrop == WINDOW_BACKDROP_GLASS)
        opacity *= GLASS_BACKDROP_TINT;
    else if (app->backdrop == WINDOW_BACKDROP_GLASS_DARK)
        opacity *= 0.78f;
    else if (app->backdrop != WINDOW_BACKDROP_PANEL)
        opacity *= BACKDROP_TINT;
    color.a = (Uint8)(opacity * 255.0f + 0.5f);
    return color;
}

/* The frame presets: how much room the chrome takes and whether the panel
 * has corners. Native means Windows already drew a frame around us. */
bool chrome_custom_frame(const App *app)
{
    return app->decoration != WINDOW_DECORATION_NATIVE;
}

int chrome_corner_radius(const App *app)
{
    if (app->decoration == WINDOW_DECORATION_SQUARE ||
        app->decoration == WINDOW_DECORATION_NATIVE)
        return 0;
    return app->panel.radius;
}

int chrome_padding(const App *app)
{
    float padding = app->decoration == WINDOW_DECORATION_COMPACT ? 8.0f : 12.0f;

    return (int)(padding * app->display_scale);
}

int chrome_title_bar_height(const App *app)
{
    if (!app->title_bar || !chrome_custom_frame(app))
        return 0;
    return (int)(WINDOW_TITLE_BAR_HEIGHT * app->display_scale + 0.5f);
}

bool chrome_tab_strip_visible(const App *app)
{
    const Workspace *ws;

    if (!app)
        return false;
    ws = layout_active_workspace(&app->layout);
    return (ws && ws->tab_count > 1) || app->layout.workspace_count > 1;
}

static int chrome_header_height(const App *app)
{
    if (!chrome_custom_frame(app)) {
        if (chrome_tab_strip_visible(app))
            return (int)(WINDOW_TAB_STRIP_HEIGHT * app->display_scale + 0.5f);
        return 0;
    }
    if (app->title_bar)
        return chrome_title_bar_height(app);
    if (chrome_tab_strip_visible(app))
        return (int)(WINDOW_TAB_STRIP_HEIGHT * app->display_scale + 0.5f);
    if (app->decoration == WINDOW_DECORATION_COMPACT)
        return (int)(WINDOW_COMPACT_DRAG_STRIP * app->display_scale);
    return (int)((WINDOW_DRAG_STRIP + 4.0f) * app->display_scale);
}

/* The band the status bar occupies when enabled, from its own font metrics
 * plus a little breathing room above and below the text. */
int chrome_statusbar_height(const App *app)
{
    int cell;

    if (!app || !app->settings.statusbar)
        return 0;
    if (app->statusbar.height > 0) {
        int h = app->statusbar.height;
        if (h > STATUSBAR_HEIGHT_MAX)
            h = STATUSBAR_HEIGHT_MAX;
        return (int)((float)h * app->display_scale + 0.5f);
    }
    cell = app->statusbar_glyphs.cell_height;
    if (cell < 1)
        cell = app->glyphs.cell_height;
    return cell + 2 * (int)(STATUSBAR_VPAD * app->display_scale);
}

int chrome_statusbar_bottom_height(const App *app)
{
    if (!app || !app->settings.statusbar ||
        app->settings.statusbar_position != SETTINGS_STATUSBAR_BOTTOM)
        return 0;
    return chrome_statusbar_height(app);
}

int chrome_top(const App *app)
{
    int top_bar = (app && app->settings.statusbar &&
                   app->settings.statusbar_position == SETTINGS_STATUSBAR_TOP)
                      ? chrome_statusbar_height(app) : 0;

    if (top_bar > 0)
        return chrome_header_height(app) + top_bar;

    /* A native frame has no drag strip, only padding - unless multiple tabs
     * are open, in which case the tab strip sits at the top of the client. */
    if (!chrome_custom_frame(app)) {
        if (chrome_tab_strip_visible(app))
            return (int)(WINDOW_TAB_STRIP_HEIGHT * app->display_scale + 0.5f) +
                   chrome_padding(app) / 2;
        return chrome_padding(app);
    }
    return chrome_header_height(app);
}

/* ------------------------------------------------------------------------- */
/* Scrollbar                                                                  */
/* ------------------------------------------------------------------------- */

void chrome_scrollbar_geometry_for_pane(App *app, const Pane *pane,
                                        ScrollBar *bar)
{
    Session *s = pane ? pane->session : NULL;
    GhosttyTerminalScrollbar data;
    int pixel_width = 0;
    int pixel_height = 0;
    float right_edge;

    memset(bar, 0, sizeof *bar);
    if (!pane || !s || !term_scrollbar(&s->term, &data) || data.total <= data.len)
        return;
    if (term_viewport_at_bottom(&s->term))
        return;

    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    (void)pixel_height;
    bar->track_height = (float)pane->rows * (float)app->glyphs.cell_height;
    if (bar->track_height <= 0.0f)
        return;

    bar->width = 4.0f * app->display_scale;
    if (bar->width < 2.0f)
        bar->width = 2.0f;
    right_edge = (float)(pane->x + pane->w);
    if (right_edge >= (float)pixel_width - 8.0f)
        right_edge = (float)pixel_width - 9.0f;
    else
        right_edge -= 2.0f;
    bar->x = right_edge - bar->width;
    bar->track_top = (float)pane->grid_top;
    bar->first_row = data.offset;
    bar->page_rows = data.len;
    bar->scrollable = data.total - data.len;

    bar->thumb_height = bar->track_height *
                        ((float)data.len / (float)data.total);
    if (bar->thumb_height < 16.0f)
        bar->thumb_height = 16.0f;
    bar->thumb_top = (bar->track_height - bar->thumb_height) *
                     ((float)data.offset / (float)bar->scrollable);
    bar->visible = true;
}

void chrome_scrollbar_geometry(App *app, ScrollBar *bar)
{
    chrome_scrollbar_geometry_for_pane(app, layout_active_pane(&app->layout),
                                       bar);
}

/* The first visible row for a pointer y while the thumb is being dragged.
 * The pointer controls the thumb's middle, so grabbing it anywhere keeps
 * the view where it was. */
uint64_t chrome_scrollbar_row_at(const ScrollBar *bar, float y)
{
    float span = bar->track_height - bar->thumb_height;
    float ratio;
    double row;

    if (span <= 0.0f)
        return 0;
    ratio = (y - bar->track_top - bar->thumb_height * 0.5f) / span;
    if (ratio < 0.0f)
        ratio = 0.0f;
    if (ratio > 1.0f)
        ratio = 1.0f;
    row = (double)ratio * (double)bar->scrollable;
    return (uint64_t)(row + 0.5);
}

bool chrome_scrollbar_hit_pane(const ScrollBar *bar, float x, float y,
                               float right_limit)
{
    float left = bar->x - 3.0f;
    float right = bar->x + bar->width + 3.0f;

    if (!bar->visible)
        return false;
    if (right > right_limit)
        right = right_limit;
    if (x < left || x > right)
        return false;
    return y >= bar->track_top && y <= bar->track_top + bar->track_height;
}

bool chrome_scrollbar_hit(const ScrollBar *bar, float x, float y,
                          float window_width)
{
    return chrome_scrollbar_hit_pane(bar, x, y, window_width - 9.0f);
}

/* A press on the bar: the thumb starts a drag, the track pages toward the
 * click. Returns true when the event belonged to the bar. */
bool chrome_scrollbar_press(App *app, const ScrollBar *bar, float y)
{
    Session *s = app_active_session(app);
    bool on_thumb = y >= bar->track_top + bar->thumb_top &&
                    y <= bar->track_top + bar->thumb_top + bar->thumb_height;
    uint64_t row;

    if (!s)
        return false;
    if (on_thumb) {
        s->bar_drag = true;
        return true;
    }
    if (y < bar->track_top + bar->thumb_top) {
        /* above the thumb: one page older */
        row = bar->first_row > bar->page_rows
                  ? bar->first_row - bar->page_rows
                  : 0;
    } else {
        row = bar->first_row + bar->page_rows;
        if (row > bar->scrollable)
            row = bar->scrollable;
    }
    term_scroll_row(&s->term, (uint32_t)row);
    app->needs_redraw = true;
    return true;
}

/* A thin bar on the right edge while the viewport is not at the bottom:
 * the thumb's size and position come straight from the terminal's own
 * scrollbar, so it says exactly which rows are on screen. Nothing is
 * drawn when the whole history fits. */
void chrome_draw_scrollbar_for_pane(App *app, const Pane *pane)
{
    Session *s = pane ? pane->session : NULL;
    ScrollBar bar;
    SDL_Color color = { 150, 158, 168, 190 };

    if (!s)
        return;
    chrome_scrollbar_geometry_for_pane(app, pane, &bar);
    if (!bar.visible)
        return;

    /* The thumb brightens while it is held, so a drag has feedback even
     * when the view itself is a moment behind. */
    if (s->bar_drag)
        color.a = 255;
    chrome_fill_rect(app->renderer, bar.x, bar.track_top + bar.thumb_top,
                     bar.width, bar.thumb_height, color);
}

void chrome_draw_scrollbar(App *app)
{
    chrome_draw_scrollbar_for_pane(app, layout_active_pane(&app->layout));
}

/* ------------------------------------------------------------------------- */
/* Tab strip                                                                  */
/* ------------------------------------------------------------------------- */

#define TAB_MIN_WIDTH   80
#define TAB_MAX_WIDTH   180
#define TAB_NEW_WIDTH   28
#define TAB_CLOSE_WIDTH 20
#define WS_PILL_WIDTH   88

typedef struct TabLayout {
    int ws_x;
    int ws_width;
    int start_x;
    int strip_height;
    int tab_width;
    int new_x;
    int right_edge;
    int tab_count;
    int active_tab;
} TabLayout;

static bool compute_tab_layout(const App *app, TabLayout *out)
{
    const Workspace *ws;
    int win_w = 0;
    int win_h = 0;
    int right_reserved = 0;
    int available;
    int tab_w;
    int count;

    memset(out, 0, sizeof *out);
    if (!chrome_tab_strip_visible(app))
        return false;
    ws = layout_active_workspace(&app->layout);
    count = ws ? ws->tab_count : 0;
    if (count < 1)
        count = 1;

    SDL_GetWindowSize(app->window, &win_w, &win_h);
    (void)win_h;
    if (chrome_custom_frame(app) && app->title_bar) {
        out->strip_height = WINDOW_TITLE_BAR_HEIGHT;
        right_reserved = WINDOW_TITLE_BAR_BUTTONS *
                         WINDOW_TITLE_BAR_BUTTON_WIDTH + 16;
        out->ws_x = 8;
    } else {
        out->strip_height = WINDOW_TAB_STRIP_HEIGHT;
        right_reserved = 8;
        out->ws_x = chrome_custom_frame(app) ? 8 : 4;
    }

    if (app->layout.workspace_count > 1) {
        out->ws_width = WS_PILL_WIDTH;
        out->start_x = out->ws_x + out->ws_width + 6;
    } else {
        out->ws_width = 0;
        out->start_x = out->ws_x;
    }

    available = win_w - out->start_x - right_reserved - TAB_NEW_WIDTH;
    if (available < TAB_MIN_WIDTH)
        available = TAB_MIN_WIDTH;
    tab_w = available / count;
    if (tab_w > TAB_MAX_WIDTH)
        tab_w = TAB_MAX_WIDTH;
    if (tab_w < TAB_MIN_WIDTH)
        tab_w = TAB_MIN_WIDTH;

    out->tab_count = ws ? ws->tab_count : 0;
    out->active_tab = ws ? ws->active_tab : 0;
    out->tab_width = tab_w;
    out->new_x = out->start_x + out->tab_count * tab_w;
    out->right_edge = out->new_x + TAB_NEW_WIDTH;
    return true;
}

void chrome_sync_tab_hit_region(const App *app)
{
    TabLayout layout;

    if (chrome_custom_frame(app) && compute_tab_layout(app, &layout))
        window_set_tabs_width(layout.right_edge);
    else
        window_set_tabs_width(0);
}

void chrome_tab_label(const Session *s, int index, char *out, size_t capacity)
{
    const char *pwd;

    if (!out || capacity == 0)
        return;
    if (s && s->term.title[0]) {
        snprintf(out, capacity, "%s", s->term.title);
        return;
    }
    pwd = s ? term_pwd(&s->term) : NULL;
    if (pwd && pwd[0]) {
        size_t len = strlen(pwd);
        const char *slash;

        while (len > 1 && (pwd[len - 1] == '\\' || pwd[len - 1] == '/'))
            len--;
        slash = pwd + len;
        while (slash > pwd && slash[-1] != '\\' && slash[-1] != '/')
            slash--;
        if ((size_t)(pwd + len - slash) > 0) {
            size_t part = (size_t)(pwd + len - slash);

            if (part >= capacity)
                part = capacity - 1;
            memcpy(out, slash, part);
            out[part] = '\0';
            return;
        }
    }
    snprintf(out, capacity, "Tab %d", index + 1);
}

bool chrome_workspace_pill_hit(const App *app, float x, float y)
{
    TabLayout layout;
    int ix = (int)x;
    int iy = (int)y;

    if (!compute_tab_layout(app, &layout) || layout.ws_width <= 0)
        return false;
    return iy >= 0 && iy < layout.strip_height &&
           ix >= layout.ws_x && ix < layout.ws_x + layout.ws_width;
}

bool chrome_tab_hit(const App *app, float x, float y, int *out_tab,
                    bool *out_close, bool *out_new)
{
    TabLayout layout;
    int ix = (int)x;
    int iy = (int)y;

    if (out_tab) *out_tab = -1;
    if (out_close) *out_close = false;
    if (out_new) *out_new = false;
    if (!compute_tab_layout(app, &layout))
        return false;
    if (iy < 0 || iy >= layout.strip_height)
        return false;

    if (ix >= layout.new_x && ix < layout.new_x + TAB_NEW_WIDTH) {
        if (out_new)
            *out_new = true;
        return true;
    }
    if (ix >= layout.start_x && ix < layout.new_x) {
        int index = (ix - layout.start_x) / layout.tab_width;
        int local_x = (ix - layout.start_x) % layout.tab_width;

        if (index >= 0 && index < layout.tab_count) {
            if (out_tab)
                *out_tab = index;
            if (out_close && local_x >= layout.tab_width - TAB_CLOSE_WIDTH)
                *out_close = true;
            return true;
        }
    }
    return false;
}

void chrome_update_tab_hover(App *app, float x, float y)
{
    int tab = -1;
    bool is_new = false;
    bool ws_hover = chrome_workspace_pill_hit(app, x, y);

    chrome_tab_hit(app, x, y, &tab, NULL, &is_new);
    if (tab != app->tab_hover || is_new != app->tab_new_hover ||
        ws_hover != app->ws_pill_hover) {
        app->tab_hover = tab;
        app->tab_new_hover = is_new;
        app->ws_pill_hover = ws_hover;
        app->needs_redraw = true;
    }
}

static void draw_tab_strip_items(App *app, const TabLayout *layout)
{
    SDL_Renderer *renderer = app->renderer;
    const Workspace *ws = layout_active_workspace(&app->layout);
    float s = app->display_scale;
    int strip_h = (int)(layout->strip_height * s + 0.5f);
    int tab_w = (int)(layout->tab_width * s + 0.5f);
    int start_x = (int)(layout->start_x * s + 0.5f);
    int new_w = (int)(TAB_NEW_WIDTH * s + 0.5f);
    int close_w = (int)(TAB_CLOSE_WIDTH * s + 0.5f);
    int pad_x = (int)(8.0f * s + 0.5f);
    bool glass_mode = window_backdrop_is_glass(app->backdrop);
    bool light_bg = ((int)app->settings.colors.background.r +
                     (int)app->settings.colors.background.g +
                     (int)app->settings.colors.background.b) > 384;
    int i;

    if (!ws)
        return;

    /* Workspace pill when multiple workspaces exist. */
    if (layout->ws_width > 0) {
        int wx = (int)(layout->ws_x * s + 0.5f);
        int ww = (int)(layout->ws_width * s + 0.5f);
        int text_y = (strip_h - app->glyphs.cell_height) / 2;
        SDL_Color pill_bg = app->ws_pill_hover
            ? (SDL_Color){ 136, 192, 208, 64 }
            : (SDL_Color){ 136, 192, 208, 36 };
        SDL_Color pill_fg = { 136, 192, 208, 255 };
        SDL_Rect clip;
        const char *p = ws->name;
        int col = 0;

        if (text_y < 0) text_y = 0;
        chrome_fill_rect(renderer, (float)wx + 1.0f, 3.0f * s,
                         (float)ww - 2.0f, (float)strip_h - 6.0f * s, pill_bg);
        clip.x = wx + pad_x / 2;
        clip.y = 0;
        clip.w = ww - pad_x;
        clip.h = strip_h;
        if (clip.w > 0) {
            SDL_SetRenderClipRect(renderer, &clip);
            while (*p) {
                char utf8[8];
                char *end;
                Uint32 cp = SDL_StepUTF8(&p, NULL);
                if (!cp) break;
                end = SDL_UCS4ToUTF8(cp, utf8);
                *end = '\0';
                glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8),
                                 (float)(clip.x + col * app->glyphs.cell_width),
                                 (float)text_y, true, false, pill_fg);
                col++;
            }
            SDL_SetRenderClipRect(renderer, NULL);
        }
    }

    for (i = 0; i < ws->tab_count; i++) {
        const Tab *tab = ws->tabs[i];
        const Pane *tab_pane = tab ? layout_find_pane(&app->layout, tab->active_pane_id) : NULL;
        const Session *tab_sess = tab_pane ? tab_pane->session : NULL;
        int panes_in_tab = tab ? layout_tab_pane_count(tab) : 1;
        int tx = start_x + i * tab_w;
        bool active = (i == ws->active_tab);
        bool hovered = (i == app->tab_hover);
        SDL_Color bg = { 255, 255, 255, active ? 32 : (hovered ? 18 : 6) };
        SDL_Color accent = { 136, 192, 208, 220 };
        SDL_Color fg = active ? CHROME_TITLE_TEXT : CHROME_STATUS_TEXT;
        char base_label[128];
        char label[160];
        const char *p;
        SDL_Rect clip;
        int text_y = (strip_h - app->glyphs.cell_height) / 2;
        int col = 0;

        if (glass_mode && light_bg) {
            fg = active ? (SDL_Color){ 24, 30, 38, 255 }
                        : (SDL_Color){ 88, 98, 112, 255 };
        }
        if (glass_mode) {
            if (active || hovered) {
                SDL_Color pill_bg = light_bg
                    ? (SDL_Color){ 255, 255, 255, active ? 138 : 76 }
                    : (SDL_Color){ 235, 244, 255, active ? 44 : 22 };
                glass_draw_capsule(&app->glass, renderer,
                                   (float)tx + 2.0f * s, 3.0f * s,
                                   (float)tab_w - 4.0f * s,
                                   (float)strip_h - 6.0f * s,
                                   7.0f * s, pill_bg, light_bg,
                                   active ? 0.78f : 0.36f);
            }
        } else {
            chrome_fill_rect(renderer, (float)tx + 1.0f, 2.0f, (float)tab_w - 2.0f,
                             (float)strip_h - 3.0f, bg);
            if (active)
                chrome_fill_rect(renderer, (float)tx + 1.0f, (float)strip_h - 3.0f,
                                 (float)tab_w - 2.0f, 2.0f, accent);
        }

        if (tab && tab->title[0])
            snprintf(base_label, sizeof base_label, "%s", tab->title);
        else
            chrome_tab_label(tab_sess, i, base_label, sizeof base_label);

        if (tab && tab->zoomed_pane_id != 0)
            snprintf(label, sizeof label, "%s [Z]", base_label);
        else if (panes_in_tab > 1)
            snprintf(label, sizeof label, "%s (%d)", base_label, panes_in_tab);
        else
            snprintf(label, sizeof label, "%s", base_label);

        if (text_y < 0)
            text_y = 0;
        clip.x = tx + pad_x;
        clip.y = 0;
        clip.w = tab_w - pad_x - close_w;
        clip.h = strip_h;
        if (clip.w > 0) {
            SDL_SetRenderClipRect(renderer, &clip);
            p = label;
            while (*p) {
                char utf8[8];
                char *end;
                Uint32 cp = SDL_StepUTF8(&p, NULL);

                if (!cp)
                    break;
                end = SDL_UCS4ToUTF8(cp, utf8);
                *end = '\0';
                glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8),
                                 (float)(clip.x + col * app->glyphs.cell_width),
                                 (float)text_y, false, false, fg);
                col++;
            }
            SDL_SetRenderClipRect(renderer, NULL);
        }

        /* Small 'x' close icon on the right side of each tab. */
        {
            float cx = (float)(tx + tab_w - close_w / 2);
            float cy = (float)strip_h * 0.5f;
            float r = 3.0f * s;

            SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b,
                                   active || hovered ? 200 : 110);
            SDL_RenderLine(renderer, cx - r, cy - r, cx + r, cy + r);
            SDL_RenderLine(renderer, cx - r, cy + r, cx + r, cy - r);
        }
    }

    /* '+' button to open a new tab. */
    {
        int nx = start_x + ws->tab_count * tab_w;
        float cx = (float)nx + (float)new_w * 0.5f;
        float cy = (float)strip_h * 0.5f;
        float r = 4.0f * s;

        if (app->tab_new_hover) {
            if (glass_mode) {
                SDL_Color pill_hover = light_bg
                    ? (SDL_Color){ 255, 255, 255, 110 }
                    : (SDL_Color){ 235, 244, 255, 34 };
                glass_draw_capsule(&app->glass, renderer,
                                   (float)nx + 2.0f * s, 3.0f * s,
                                   (float)new_w - 4.0f * s,
                                   (float)strip_h - 6.0f * s,
                                   7.0f * s, pill_hover, light_bg, 0.55f);
            } else {
                SDL_Color hover = { 255, 255, 255, 24 };
                chrome_fill_rect(renderer, (float)nx + 1.0f, 2.0f,
                                 (float)new_w - 2.0f, (float)strip_h - 3.0f, hover);
            }
        }
        if (glass_mode && light_bg)
            SDL_SetRenderDrawColor(renderer, 36, 44, 54, 210);
        else
            SDL_SetRenderDrawColor(renderer, CHROME_TITLE_TEXT.r,
                                   CHROME_TITLE_TEXT.g, CHROME_TITLE_TEXT.b, 200);
        SDL_RenderLine(renderer, cx - r, cy, cx + r, cy);
        SDL_RenderLine(renderer, cx, cy - r, cx, cy + r);
    }
}

/* ------------------------------------------------------------------------- */
/* Custom title bar                                                           */
/* ------------------------------------------------------------------------- */

/* Title bar buttons live in window coordinates, which is what SDL puts in
 * mouse events; the drawing uses pixels. */
bool chrome_title_button_at(const App *app, float x, float y, int *index)
{
    int width;
    int height;
    float left;

    if (!app->title_bar || !chrome_custom_frame(app))
        return false;
    SDL_GetWindowSize(app->window, &width, &height);
    (void)height;
    if (y < 0.0f || y >= (float)WINDOW_TITLE_BAR_HEIGHT)
        return false;
    left = (float)(width - WINDOW_TITLE_BAR_BUTTONS *
                               WINDOW_TITLE_BAR_BUTTON_WIDTH);
    if (x < left || x >= (float)width)
        return false;
    *index = (int)((x - left) / (float)WINDOW_TITLE_BAR_BUTTON_WIDTH);
    return *index >= 0 && *index < WINDOW_TITLE_BAR_BUTTONS;
}

void chrome_title_button_action(App *app, int index)
{
    switch (index) {
    case 0:
        SDL_MinimizeWindow(app->window);
        break;
    case 1:
        if ((SDL_GetWindowFlags(app->window) & SDL_WINDOW_MAXIMIZED) != 0)
            SDL_RestoreWindow(app->window);
        else
            SDL_MaximizeWindow(app->window);
        break;
    default:
        app->running = false;
        break;
    }
    app->needs_redraw = true;
}

void chrome_update_title_hover(App *app, float x, float y)
{
    int hover = -1;
    int index;

    if (chrome_title_button_at(app, x, y, &index))
        hover = index;
    if (hover != app->title_hover) {
        app->title_hover = hover;
        app->needs_redraw = true;
    }
}

static void draw_title_symbol(App *app, int index, const SDL_FRect *area,
                              bool maximized, SDL_Color symbol_fg)
{
    float centre_x = area->x + area->w * 0.5f;
    float centre_y = area->y + area->h * 0.5f;
    float size = 5.0f * app->display_scale;
    float offset = 2.0f * app->display_scale;
    SDL_Renderer *renderer = app->renderer;

    SDL_SetRenderDrawColor(renderer, symbol_fg.r, symbol_fg.g,
                           symbol_fg.b, symbol_fg.a);
    if (index == 0) {
        SDL_RenderLine(renderer, centre_x - size, centre_y, centre_x + size,
                       centre_y);
    } else if (index == 1) {
        SDL_FRect box = { centre_x - size, centre_y - size, size * 2.0f,
                          size * 2.0f };

        if (maximized) {
            SDL_FRect back = { box.x + offset, box.y - offset, box.w, box.h };
            SDL_FRect front = { box.x, box.y + offset, box.w, box.h };

            SDL_RenderRect(renderer, &back);
            SDL_RenderRect(renderer, &front);
        } else {
            SDL_RenderRect(renderer, &box);
        }
    } else {
        SDL_RenderLine(renderer, centre_x - size, centre_y - size,
                       centre_x + size, centre_y + size);
        SDL_RenderLine(renderer, centre_x - size, centre_y + size,
                       centre_x + size, centre_y - size);
    }
}

void chrome_draw_title_bar(App *app, int pixel_width, int pixel_height)
{
    SDL_Renderer *renderer = app->renderer;
    int height = chrome_title_bar_height(app);
    int button_width = (int)(WINDOW_TITLE_BAR_BUTTON_WIDTH *
                             app->display_scale + 0.5f);
    int buttons_left = pixel_width - WINDOW_TITLE_BAR_BUTTONS * button_width;
    bool glass_mode = window_backdrop_is_glass(app->backdrop);
    bool light_bg = ((int)app->settings.colors.background.r +
                     (int)app->settings.colors.background.g +
                     (int)app->settings.colors.background.b) > 384;
    SDL_Color tint = glass_mode
        ? (light_bg ? (SDL_Color){ 255, 255, 255, 36 }
                    : (SDL_Color){ 230, 242, 255, 12 })
        : (SDL_Color){ 255, 255, 255, 16 };
    SDL_Color separator = glass_mode
        ? (light_bg ? (SDL_Color){ 255, 255, 255, 120 }
                    : (SDL_Color){ 220, 236, 255, 34 })
        : (SDL_Color){ 90, 100, 112, 90 };
    SDL_Color title_fg = (glass_mode && light_bg)
        ? (SDL_Color){ 28, 34, 42, 255 }
        : CHROME_TITLE_TEXT;
    const char *title = APP_TITLE;
    bool maximized = (SDL_GetWindowFlags(app->window) &
                      SDL_WINDOW_MAXIMIZED) != 0;
    SDL_Rect clip;
    int text_x;
    int text_y;
    int column = 0;
    int index;
    TabLayout tab_layout;
    bool has_tabs = compute_tab_layout(app, &tab_layout);

    if (height <= 0) {
        /* No custom title bar (e.g. native frame or title_bar = false): draw
         * a standalone top tab strip only when more than one tab is open. */
        if (has_tabs) {
            int strip_h = (int)(tab_layout.strip_height * app->display_scale +
                                0.5f);
            chrome_fill_rect(renderer, 0.0f, 0.0f, (float)pixel_width,
                             (float)strip_h, tint);
            chrome_fill_rect(renderer, 0.0f, (float)strip_h - 1.0f,
                             (float)pixel_width, 1.0f, separator);
            draw_tab_strip_items(app, &tab_layout);
        }
        return;
    }

    /* The tint follows the panel's rounded top corners instead of painting
     * a square band over them. In Liquid Glass mode, inset the hairline so it
     * floats cleanly inside the specular outer rim. */
    {
        SDL_Color no_border = { 0, 0, 0, 0 };
        SDL_Rect band = { 0, 0, pixel_width, height };

        SDL_SetRenderClipRect(renderer, &band);
        panel_draw(&app->panel, renderer, pixel_width, pixel_height,
                   chrome_corner_radius(app), tint, no_border);
        SDL_SetRenderClipRect(renderer, NULL);
    }
    if (glass_mode) {
        float inset_x = (float)chrome_padding(app);
        if ((float)pixel_width > 2.0f * inset_x)
            chrome_fill_rect(renderer, inset_x, (float)height - 1.0f,
                             (float)pixel_width - 2.0f * inset_x, 1.0f,
                             separator);
    } else {
        chrome_fill_rect(renderer, 0.0f, (float)height - 1.0f,
                         (float)pixel_width, 1.0f, separator);
    }

    for (index = 0; index < WINDOW_TITLE_BAR_BUTTONS; index++) {
        SDL_FRect area;
        SDL_Color hover;

        area.x = (float)(buttons_left + index * button_width);
        area.y = 0.0f;
        area.w = (float)button_width;
        area.h = (float)height;
        if (app->title_hover == index) {
            int radius = chrome_corner_radius(app);

            if (index == WINDOW_TITLE_BAR_BUTTONS - 1) {
                hover.r = 196;
                hover.g = 48;
                hover.b = 48;
                hover.a = 220;
            } else {
                hover.r = 255;
                hover.g = 255;
                hover.b = 255;
                hover.a = 26;
            }
            if (glass_mode) {
                float pad = 3.0f * app->display_scale;
                SDL_Color pill_col = (index == WINDOW_TITLE_BAR_BUTTONS - 1)
                    ? (SDL_Color){ 214, 58, 66, 210 }
                    : (light_bg ? (SDL_Color){ 255, 255, 255, 130 }
                                : (SDL_Color){ 235, 244, 255, 38 });
                glass_draw_capsule(&app->glass, renderer,
                                   area.x + pad, area.y + pad,
                                   area.w - 2.0f * pad, area.h - 2.0f * pad,
                                   6.0f * app->display_scale, pill_col,
                                   light_bg, 0.65f);
            } else if (index == WINDOW_TITLE_BAR_BUTTONS - 1 && radius > 0) {
                /* Paint the close button through the panel's own shape, so
                 * its hover follows the top-right squircle instead of
                 * leaving a square notch beside the curve. */
                SDL_Color no_border = { 0, 0, 0, 0 };
                SDL_Rect button_clip;

                button_clip.x = (int)area.x;
                button_clip.y = 0;
                button_clip.w = (int)area.w;
                button_clip.h = height;
                SDL_SetRenderClipRect(renderer, &button_clip);
                panel_draw(&app->panel, renderer, pixel_width, pixel_height,
                           radius, hover, no_border);
                SDL_SetRenderClipRect(renderer, NULL);
            } else {
                chrome_fill_rect(renderer, area.x, area.y, area.w, area.h,
                                 hover);
            }
        }
        draw_title_symbol(
            app, index, &area, maximized,
            (app->title_hover == WINDOW_TITLE_BAR_BUTTONS - 1 &&
             index == WINDOW_TITLE_BAR_BUTTONS - 1)
                ? (SDL_Color){ 255, 255, 255, 255 }
                : title_fg);
    }

    if (has_tabs) {
        draw_tab_strip_items(app, &tab_layout);
        return;
    }

    /* The title is clipped to the space left of the buttons. */
    text_x = chrome_padding(app);
    text_y = (height - app->glyphs.cell_height) / 2;
    if (text_y < 0)
        text_y = 0;
    clip.x = text_x;
    clip.y = 0;
    clip.w = buttons_left - text_x - chrome_padding(app);
    clip.h = height;
    if (clip.w <= 0)
        return;

    SDL_SetRenderClipRect(renderer, &clip);
    while (*title) {
        char utf8[8];
        char *end;
        Uint32 codepoint = SDL_StepUTF8(&title, NULL);

        if (!codepoint)
            break;
        end = SDL_UCS4ToUTF8(codepoint, utf8);
        *end = '\0';
        glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8),
                         (float)(text_x + column * app->glyphs.cell_width),
                         (float)text_y, false, false, title_fg);
        column++;
    }
    SDL_SetRenderClipRect(renderer, NULL);
}

static void draw_divider_tree(App *app, const SplitNode *node)
{
    SDL_Color line_col = { 96, 108, 122, 160 };
    SDL_Color hi_col = { 136, 192, 208, 240 };

    if (!node || node->kind == SPLIT_NODE_LEAF)
        return;
    if (node->div_w > 0 && node->div_h > 0) {
        bool hot = (node == app->drag_divider || node == app->hover_divider);
        chrome_fill_rect(app->renderer, (float)node->div_x, (float)node->div_y,
                         (float)node->div_w, (float)node->div_h,
                         hot ? hi_col : line_col);
    }
    draw_divider_tree(app, node->first);
    draw_divider_tree(app, node->second);
}

void chrome_draw_splits(App *app)
{
    const Tab *tab;
    const Pane *active;

    if (!app)
        return;
    tab = layout_active_tab(&app->layout);
    if (!tab || !tab->root || tab->zoomed_pane_id != 0 ||
        tab->root->kind != SPLIT_NODE_BRANCH)
        return;

    draw_divider_tree(app, tab->root);

    active = layout_find_pane(&app->layout, tab->active_pane_id);
    if (active && active->visible) {
        SDL_Color accent = { 136, 192, 208, 185 };
        float t = 2.0f * app->display_scale;
        if (t < 1.0f)
            t = 1.0f;
        chrome_fill_rect(app->renderer, (float)active->x, (float)active->y,
                         (float)active->w, t, accent);
    }
}

void chrome_draw_leader_badge(App *app, int pixel_width, int pixel_height)
{
    static const char label[] = "LEADER";
    int len = (int)sizeof label - 1;
    int cw;
    int ch;
    float pad_x;
    float pad_y;
    float bw;
    float bh;
    float bx;
    float by;
    SDL_Color fill = { 235, 203, 139, 235 };
    SDL_Color text = { 24, 28, 36, 255 };
    const char *p = label;
    int col = 0;

    if (!app || !app->leader_active)
        return;
    cw = app->statusbar_glyphs.cell_width > 0
             ? app->statusbar_glyphs.cell_width : app->glyphs.cell_width;
    ch = app->statusbar_glyphs.cell_height > 0
             ? app->statusbar_glyphs.cell_height : app->glyphs.cell_height;
    if (cw <= 0 || ch <= 0)
        return;

    pad_x = 8.0f * app->display_scale;
    pad_y = 3.0f * app->display_scale;
    bw = (float)(len * cw) + 2.0f * pad_x;
    bh = (float)ch + 2.0f * pad_y;
    bx = (float)pixel_width - (float)chrome_padding(app) - bw;
    by = (float)pixel_height - (float)chrome_statusbar_bottom_height(app) -
         bh - 6.0f * app->display_scale;
    if (bx < 4.0f) bx = 4.0f;
    if (by < 4.0f) by = 4.0f;

    chrome_fill_rect(app->renderer, bx, by, bw, bh, fill);
    while (*p) {
        Glyphs *g = app->statusbar_glyphs.cell_width > 0
                        ? &app->statusbar_glyphs : &app->glyphs;
        glyphs_draw_text(g, p, 1, bx + pad_x + (float)(col * cw),
                         by + pad_y, true, false, text);
        p++;
        col++;
    }
}

/* ------------------------------------------------------------------------- */
/* Status bar                                                                 */
/* ------------------------------------------------------------------------- */

/* How many UTF-8 codepoints a run holds. The status bar font is monospace,
 * so this is also how many cells wide it is. */
static int utf8_codepoint_count(const char *text, size_t length)
{
    const char *p = text;
    const char *end = text + length;
    int count = 0;

    while (p < end) {
        if (!SDL_StepUTF8(&p, NULL))
            break;
        count++;
    }
    return count;
}

/* Draw one styled run with the status bar font, advancing past it. */
static float statusbar_draw_text(App *app, const char *text, size_t length,
                                 float x, float y, bool bold, bool italic,
                                 SDL_Color color, float scale)
{
    const char *p = text;
    const char *end = text + length;

    while (p < end) {
        char utf8[8];
        char *term;
        Uint32 codepoint = SDL_StepUTF8(&p, NULL);

        if (!codepoint)
            break;
        term = SDL_UCS4ToUTF8(codepoint, utf8);
        *term = '\0';
        glyphs_draw_text_scaled(&app->statusbar_glyphs, utf8,
                                (size_t)(term - utf8), x, y, bold, italic,
                                color, scale);
        x += (float)app->statusbar_glyphs.cell_width;
    }
    return x;
}

/* ------------------------------------------------------------------------- */
/* Status bar inline image cache (SVG via PlutoSVG, pixmaps via WIC / BMP)   */
/* ------------------------------------------------------------------------- */

typedef struct SbImageSlot {
    SDL_Texture *texture;
    int tex_w;
    int tex_h;
    char path[512];
    int target_w;
    int target_h;
    StatusbarScaleMode scale_mode;
    bool attempted;
} SbImageSlot;

static SbImageSlot sb_image_cache[STATUSBAR_MAX_IMAGES];

void chrome_statusbar_images_invalidate(void)
{
    int i;
    for (i = 0; i < STATUSBAR_MAX_IMAGES; i++) {
        if (sb_image_cache[i].texture)
            SDL_DestroyTexture(sb_image_cache[i].texture);
        memset(&sb_image_cache[i], 0, sizeof sb_image_cache[i]);
    }
}

static bool has_svg_extension(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    return n >= 4 &&
           path[n - 4] == '.' &&
           tolower((unsigned char)path[n - 3]) == 's' &&
           tolower((unsigned char)path[n - 2]) == 'v' &&
           tolower((unsigned char)path[n - 1]) == 'g';
}

static bool resolve_image_path(const char *raw, char *out, size_t cap)
{
    SDL_PathInfo info;

    if (!raw || !raw[0] || !out || cap == 0)
        return false;
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\\')) {
        const char *home = getenv("USERPROFILE");
        if (!home || !home[0])
            home = getenv("HOME");
        if (home && home[0]) {
            snprintf(out, cap, "%s%s", home, raw + 1);
            return SDL_GetPathInfo(out, &info) && info.type == SDL_PATHTYPE_FILE;
        }
    }
    if (raw[0] == '/' || raw[0] == '\\' ||
        (isalpha((unsigned char)raw[0]) && raw[1] == ':')) {
        SDL_strlcpy(out, raw, cap);
        return SDL_GetPathInfo(out, &info) && info.type == SDL_PATHTYPE_FILE;
    }
    /* Relative path: check beside statusbar.toml first, then CWD. */
    {
        char cfg[512];
        if (statusbar_path(cfg, sizeof cfg)) {
            char *slash = strrchr(cfg, '\\');
            char *fslash = strrchr(cfg, '/');
            if (fslash && (!slash || fslash > slash))
                slash = fslash;
            if (slash) {
                slash[1] = '\0';
                snprintf(out, cap, "%s%s", cfg, raw);
                if (SDL_GetPathInfo(out, &info) && info.type == SDL_PATHTYPE_FILE)
                    return true;
            }
        }
    }
    SDL_strlcpy(out, raw, cap);
    return SDL_GetPathInfo(out, &info) && info.type == SDL_PATHTYPE_FILE;
}

#ifdef _WIN32
static const GUID sb_clsid_wic_factory = {
    0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}
};
static const GUID sb_iid_wic_factory = {
    0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}
};
static const GUID sb_wic_rgba32 = {
    0xf5c7ad2d, 0x6a8d, 0x43dd, {0xa7, 0xa8, 0xa2, 0x99, 0x35, 0x26, 0x1a, 0xe9}
};

static SDL_Texture *load_pixmap_texture(SDL_Renderer *renderer,
                                        const char *path,
                                        int *out_w, int *out_h)
{
    wchar_t wpath[512];
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    UINT w = 0, h = 0;
    uint8_t *rgba = NULL;
    SDL_Texture *tex = NULL;
    HRESULT hr;
    bool com_init = false;

    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath,
                             (int)(sizeof wpath / sizeof wpath[0])))
        return NULL;
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    com_init = SUCCEEDED(hr);
    hr = CoCreateInstance(&sb_clsid_wic_factory, NULL, CLSCTX_INPROC_SERVER,
                          &sb_iid_wic_factory, (void **)&factory);
    if (SUCCEEDED(hr) && factory) {
        hr = IWICImagingFactory_CreateDecoderFromFilename(
            factory, wpath, NULL, GENERIC_READ,
            WICDecodeMetadataCacheOnDemand, &decoder);
    }
    if (SUCCEEDED(hr) && decoder)
        hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (SUCCEEDED(hr) && frame)
        hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (SUCCEEDED(hr) && w > 0 && h > 0 && w <= 4096 && h <= 4096)
        hr = IWICImagingFactory_CreateFormatConverter(factory, &converter);
    if (SUCCEEDED(hr) && converter) {
        hr = IWICFormatConverter_Initialize(
            converter, (IWICBitmapSource *)frame, &sb_wic_rgba32,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr) && converter) {
        size_t bytes = (size_t)w * (size_t)h * 4u;
        rgba = (uint8_t *)malloc(bytes);
        if (rgba) {
            hr = IWICFormatConverter_CopyPixels(converter, NULL, w * 4u,
                                                (UINT)bytes, rgba);
            if (SUCCEEDED(hr)) {
                tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                        SDL_TEXTUREACCESS_STATIC,
                                        (int)w, (int)h);
                if (tex) {
                    SDL_UpdateTexture(tex, NULL, rgba, (int)(w * 4u));
                    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
                    *out_w = (int)w;
                    *out_h = (int)h;
                }
            }
            free(rgba);
        }
    }
    if (converter) IWICFormatConverter_Release(converter);
    if (frame)     IWICBitmapFrameDecode_Release(frame);
    if (decoder)   IWICBitmapDecoder_Release(decoder);
    if (factory)   IWICImagingFactory_Release(factory);
    if (com_init)  CoUninitialize();
    return tex;
}
#else
static SDL_Texture *load_pixmap_texture(SDL_Renderer *renderer,
                                        const char *path,
                                        int *out_w, int *out_h)
{
    SDL_Surface *surf = SDL_LoadBMP(path);
    SDL_Texture *tex;

    if (!surf)
        return NULL;
    tex = SDL_CreateTextureFromSurface(renderer, surf);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        *out_w = surf->w;
        *out_h = surf->h;
    }
    SDL_DestroySurface(surf);
    return tex;
}
#endif

static SDL_Texture *load_svg_texture(SDL_Renderer *renderer, const char *path,
                                     int target_w, int target_h,
                                     SDL_Color default_fg,
                                     int *out_w, int *out_h)
{
#ifdef TERMICA_HAS_PLUTOSVG
    size_t len = 0;
    char *data = (char *)SDL_LoadFile(path, &len);
    plutosvg_document_t *doc;
    plutovg_surface_t *surf;
    plutovg_color_t cur;
    SDL_Texture *tex = NULL;
    int sw, sh;

    if (!data || len == 0 || len > 4u * 1024u * 1024u) {
        SDL_free(data);
        return NULL;
    }
    doc = plutosvg_document_load_from_data(data, (int)len, -1.0f, -1.0f,
                                           NULL, NULL);
    if (!doc) {
        SDL_free(data);
        return NULL;
    }
    plutovg_color_init_rgba8(&cur, default_fg.r, default_fg.g,
                             default_fg.b, default_fg.a);
    surf = plutosvg_document_render_to_surface(
        doc, NULL, target_w > 0 ? target_w : -1,
        target_h > 0 ? target_h : -1, &cur, NULL, NULL);
    if (surf) {
        sw = plutovg_surface_get_width(surf);
        sh = plutovg_surface_get_height(surf);
        if (sw > 0 && sh > 0) {
            tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                    SDL_TEXTUREACCESS_STATIC, sw, sh);
            if (tex) {
                SDL_UpdateTexture(tex, NULL, plutovg_surface_get_data(surf),
                                  plutovg_surface_get_stride(surf));
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
                *out_w = sw;
                *out_h = sh;
            }
        }
        plutovg_surface_destroy(surf);
    }
    plutosvg_document_destroy(doc);
    SDL_free(data);
    return tex;
#else
    (void)renderer; (void)path; (void)target_w; (void)target_h;
    (void)default_fg; (void)out_w; (void)out_h;
    return NULL;
#endif
}

static SbImageSlot *statusbar_get_image(App *app, int index, int bar_height,
                                        SDL_Color default_fg,
                                        int *out_draw_w, int *out_draw_h)
{
    const StatusbarImage *cfg;
    SbImageSlot *slot;
    int max_h = bar_height - 2 * (int)(STATUSBAR_VPAD * app->display_scale);
    int target_h;
    int target_w;

    if (!app || index < 0 || index >= app->statusbar.image_count ||
        index >= STATUSBAR_MAX_IMAGES)
        return NULL;
    cfg = &app->statusbar.images[index];
    if (!cfg->path[0])
        return NULL;
    if (max_h < 1)
        max_h = bar_height > 0 ? bar_height : 1;

    target_h = cfg->height > 0
                   ? (int)((float)cfg->height * app->display_scale + 0.5f)
                   : max_h;
    if (target_h > bar_height && bar_height > 0)
        target_h = bar_height;
    if (target_h < 1)
        target_h = 1;
    target_w = cfg->width > 0
                   ? (int)((float)cfg->width * app->display_scale + 0.5f)
                   : 0;

    slot = &sb_image_cache[index];
    if (!slot->attempted ||
        strcmp(slot->path, cfg->path) != 0 ||
        slot->target_h != target_h ||
        slot->target_w != target_w ||
        slot->scale_mode != cfg->scale_mode) {
        char resolved[1024];

        if (slot->texture) {
            SDL_DestroyTexture(slot->texture);
            slot->texture = NULL;
        }
        slot->tex_w = 0;
        slot->tex_h = 0;
        SDL_strlcpy(slot->path, cfg->path, sizeof slot->path);
        slot->target_h = target_h;
        slot->target_w = target_w;
        slot->scale_mode = cfg->scale_mode;
        slot->attempted = true;

        if (resolve_image_path(cfg->path, resolved, sizeof resolved)) {
            if (has_svg_extension(resolved))
                slot->texture = load_svg_texture(app->renderer, resolved,
                                                 target_w, target_h, default_fg,
                                                 &slot->tex_w, &slot->tex_h);
            else
                slot->texture = load_pixmap_texture(app->renderer, resolved,
                                                    &slot->tex_w, &slot->tex_h);
            if (slot->texture) {
                SDL_SetTextureScaleMode(
                    slot->texture,
                    cfg->scale_mode == STATUSBAR_SCALE_NEAREST
                        ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
            }
        }
    }
    if (!slot->texture || slot->tex_w <= 0 || slot->tex_h <= 0)
        return NULL;
    *out_draw_h = target_h;
    *out_draw_w = target_w > 0
                      ? target_w
                      : (int)((float)target_h * ((float)slot->tex_w /
                                                 (float)slot->tex_h) + 0.5f);
    if (*out_draw_w < 1)
        *out_draw_w = 1;
    return slot;
}

/* Draw every styled run of a rendered line, left to right from `x`. */
static void statusbar_draw_runs(App *app, const char *line,
                                const StatusbarRun *runs, int run_count,
                                float x, float text_y,
                                int bar_top, int bar_height,
                                SDL_Color default_fg)
{
    int index;

    for (index = 0; index < run_count; index++) {
        const StatusbarRun *run = &runs[index];
        if (run->image_index >= 0) {
            int dw = 0, dh = 0;
            SbImageSlot *slot = statusbar_get_image(app, run->image_index,
                                                    bar_height, default_fg,
                                                    &dw, &dh);
            if (slot && slot->texture) {
                float iy = (float)bar_top + ((float)bar_height - (float)dh) / 2.0f;
                SDL_FRect dst = { x, iy, (float)dw, (float)dh };
                SDL_RenderTexture(app->renderer, slot->texture, NULL, &dst);
                x += (float)dw;
            }
            continue;
        }
        {
            SDL_Color color = run->style.has_fg ? run->style.fg : default_fg;
            bool bold = run->style.bold;
            bool italic = run->style.italic;
            float scale = run->scale > 0.0f ? run->scale : 1.0f;
            int width = utf8_codepoint_count(line + run->start,
                                             (size_t)run->length) *
                        app->statusbar_glyphs.cell_width;

            if (run->style.dim) {
                color.r = (Uint8)(color.r * 0.5f);
                color.g = (Uint8)(color.g * 0.5f);
                color.b = (Uint8)(color.b * 0.5f);
            }
            if (run->style.has_bg)
                chrome_fill_rect(app->renderer, x, text_y, (float)width,
                                 (float)app->statusbar_glyphs.cell_height,
                                 run->style.bg);

            x = statusbar_draw_text(app, line + run->start, (size_t)run->length,
                                    x, text_y, bold, italic, color, scale);
        }
    }
}

/* Turn the app's current state into the module values the renderer needs.
 * The strings point into the caller's buffers, which must outlive the
 * render calls that follow. */
static void statusbar_fill_state(App *app, StatusbarState *state,
                                 char *dir_buf, size_t dir_cap,
                                 char *git_buf, size_t git_cap,
                                 char *dur_buf, size_t dur_cap,
                                 char *time_buf, size_t time_cap,
                                 char *cava_buf, size_t cava_cap,
                                 char *mux_buf, size_t mux_cap)
{
    const Statusbar *sb = &app->statusbar;
    const Session *s = app_active_session_const(app);
    const Term *term = s ? &s->term : NULL;
    const char *pwd = term ? term_pwd(term) : NULL;

    memset(state, 0, sizeof *state);
    if (!term)
        return;

    if (pwd) {
        statusbar_shorten_path(sb, pwd, dir_buf, dir_cap);
        state->directory.value = dir_buf;
    }

    if (app->git_have && app->git_status.in_repo && pwd) {
        state->git_branch.value = app->git_status.branch;
        statusbar_git_status_text(sb, app->git_status.ahead,
                                  app->git_status.behind,
                                  app->git_status.dirty,
                                  app->git_status.conflicted,
                                  app->git_status.clean,
                                  git_buf, git_cap);
        state->git_status.value = git_buf;
    }

    if (!term->command_running && term->last_command_known) {
        const StatusbarModule *m = &sb->modules[STATUSBAR_CMD_STATUS];
        bool ok = term->last_exit_code == 0;

        state->cmd_status.symbol = ok ? m->symbol_success : m->symbol_failure;
        state->cmd_status.style = ok ? &m->parsed_success : &m->parsed_failure;
    }

    if (!term->command_running && term->last_command_known &&
        term->last_duration_known && term->last_command_ms >=
            (uint64_t)sb->modules[STATUSBAR_CMD_DURATION].min_time_ms) {
        statusbar_format_duration(term->last_command_ms, dur_buf, dur_cap);
        state->cmd_duration.value = dur_buf;
    }

    if (statusbar_format_time(sb->modules[STATUSBAR_TIME].time_format,
                              time_buf, time_cap))
        state->time.value = time_buf;

    /* busy: a fixed braille frame while a command runs; at rest the `[busy]
     * idle` override if set, otherwise the fixed resting icon. Either way the
     * slot keeps its width, so the bar does not reflow. */
    {
        const StatusbarModule *busy = &sb->modules[STATUSBAR_BUSY];

        if (term->command_running && app->busy_frame_count > 0)
            state->busy.symbol = app->busy_frames[app->busy_frame_index];
        else if (busy->idle[0])
            state->busy.symbol = busy->idle;
        else {
            state->busy.symbol = statusbar_busy_idle_default();
            state->busy.scale = statusbar_busy_idle_scale();
        }
    }

    if (app->cava) {
        const StatusbarModule *cava = &sb->modules[STATUSBAR_CAVA];
        uint8_t levels[CAVA_MAX_BARS];
        int count = 0;
        bool silent = true;

        if (cava_snapshot(app->cava, levels, CAVA_MAX_BARS, &count, &silent) &&
            count > 0 && !(cava->hide_when_silent && silent)) {
            statusbar_cava_format_bars(sb, levels, count, cava_buf, cava_cap);
            if (cava_buf[0])
                state->cava.value = cava_buf;
        }
    }

    if (mux_buf && mux_cap > 0) {
        const Workspace *ws = layout_active_workspace(&app->layout);
        const Tab *tab = layout_active_tab(&app->layout);
        size_t mlen = 0;

        mux_buf[0] = '\0';
        if (app->leader_active)
            mlen += (size_t)snprintf(mux_buf + mlen, mux_cap - mlen, "LEADER ");
        if (tab && tab->zoomed_pane_id != 0 && mlen + 4 < mux_cap)
            mlen += (size_t)snprintf(mux_buf + mlen, mux_cap - mlen, "[Z] ");
        if (app->layout.workspace_count > 1 && ws && mlen + 64 < mux_cap)
            mlen += (size_t)snprintf(mux_buf + mlen, mux_cap - mlen, "%s ",
                                     ws->name);
        if (app->mux_client && mlen + 64 < mux_cap)
            mlen += (size_t)snprintf(mux_buf + mlen, mux_cap - mlen, "mux:%s",
                                     app->mux_session_name[0]
                                         ? app->mux_session_name : "default");
        while (mlen > 0 && mux_buf[mlen - 1] == ' ')
            mux_buf[--mlen] = '\0';
        if (mux_buf[0])
            state->mux.value = mux_buf;
    }
}

/* Render and draw one container line. mode is left, centered, or
 * right-aligned within the bar. */
static void statusbar_draw_line(App *app, const StatusbarState *state,
                                const char *format, float text_y,
                                int bar_top, int bar_height, int mode,
                                int pixel_width, SDL_Color default_fg)
{
    char line[STATUSBAR_LINE_BYTES];
    StatusbarRun runs[STATUSBAR_MAX_RUNS];
    int count = statusbar_render(&app->statusbar, state, format, line,
                                 sizeof line, runs, STATUSBAR_MAX_RUNS);
    int width = 0;
    int index;
    float x;

    if (count == 0)
        return;

    for (index = 0; index < count; index++) {
        if (runs[index].image_index >= 0) {
            int dw = 0, dh = 0;
            if (statusbar_get_image(app, runs[index].image_index,
                                    bar_height, default_fg, &dw, &dh))
                width += dw;
        } else {
            width += utf8_codepoint_count(line + runs[index].start,
                                           (size_t)runs[index].length) *
                     app->statusbar_glyphs.cell_width;
        }
    }

    switch (mode) {
    case STATUSBAR_CENTER:
        x = (float)pixel_width / 2.0f - (float)width / 2.0f;
        break;
    case STATUSBAR_RIGHT:
        x = (float)(pixel_width - chrome_padding(app)) - (float)width;
        break;
    default:
        x = (float)app->grid_left;
        break;
    }
    if (x < (float)chrome_padding(app))
        x = (float)chrome_padding(app);

    statusbar_draw_runs(app, line, runs, count, x, text_y,
                        bar_top, bar_height, default_fg);
}

void chrome_draw_statusbar(App *app, int pixel_width, int pixel_height,
                           SDL_Color default_fg)
{
    int height = chrome_statusbar_height(app);
    int top;
    StatusbarState state;
    char dir_buf[512];
    char git_buf[256];
    char dur_buf[64];
    char time_buf[64];
    char cava_buf[512];
    char mux_buf[160];
    float y;

    if (height <= 0)
        return;
    top = app->settings.statusbar_position == SETTINGS_STATUSBAR_TOP
              ? chrome_header_height(app)
              : pixel_height - height;

    /* The full-window panel draw already filled this band with the grid's
     * backdrop (chrome_panel_fill_color() and CHROME_PANEL_BORDER, including
     * the rounded bottom corners). Don't paint a separate opaque bar or
     * separator over it, so the status bar shares the exact same backdrop as
     * the grid. */

    y = (float)top +
        ((float)height - (float)app->statusbar_glyphs.cell_height) / 2.0f;
    if (y < (float)top)
        y = (float)top;

    statusbar_fill_state(app, &state, dir_buf, sizeof dir_buf, git_buf,
                         sizeof git_buf, dur_buf, sizeof dur_buf, time_buf,
                         sizeof time_buf, cava_buf, sizeof cava_buf,
                         mux_buf, sizeof mux_buf);

    statusbar_draw_line(app, &state, app->statusbar.format, y,
                        top, height, STATUSBAR_LEFT, pixel_width, default_fg);
    if (app->statusbar.center_format[0])
        statusbar_draw_line(app, &state, app->statusbar.center_format, y,
                            top, height, STATUSBAR_CENTER, pixel_width, default_fg);
    if (app->statusbar.right_format[0])
        statusbar_draw_line(app, &state, app->statusbar.right_format, y,
                            top, height, STATUSBAR_RIGHT, pixel_width, default_fg);
}

/* Advance the spinner and refresh the clock when either actually changed. */
void chrome_statusbar_tick(App *app)
{
    const Session *s = app_active_session_const(app);
    bool redraw = false;
    time_t now;
    struct tm local;
    int second;

    if (s && search_pending(&s->search))
        redraw = true;

    if (app->settings.statusbar) {
        if (s && s->term.command_running && app->busy_frame_count > 0) {
            app->busy_frame_index =
                (app->busy_frame_index + 1) % app->busy_frame_count;
            redraw = true;
        }

        now = time(NULL);
#ifdef _WIN32
        if (localtime_s(&local, &now) != 0) {
#else
        if (!localtime_r(&now, &local)) {
#endif
            second = -1;
        } else {
            second = local.tm_sec;
        }
        if (second != app->last_time_second) {
            app->last_time_second = second;
            redraw = true;
        }
    }

    if (app->bell_flash_until_ms > 0 &&
        SDL_GetTicks() >= app->bell_flash_until_ms) {
        app->bell_flash_until_ms = 0;
        redraw = true;
    }

    if (app->leader_active && app->settings.mux_leader_timeout_ms > 0 &&
        SDL_GetTicks() - app->leader_armed_ms >=
            (uint64_t)app->settings.mux_leader_timeout_ms) {
        app->leader_active = false;
        redraw = true;
    }

    if (redraw)
        app->needs_redraw = true;
}

/* The find bar overlays the grid instead of changing its dimensions. */
static SDL_FRect search_rect(const App *app)
{
    SDL_FRect r;
    float width = (float)(app->columns * app->glyphs.cell_width);
    float max_width = (float)(74 * app->glyphs.cell_width);
    r.w = width < max_width ? width : max_width;
    r.x = (float)app->grid_left + width - r.w;
    r.y = (float)app->grid_top;
    r.h = (float)(2 * app->glyphs.cell_height) + 8.0f * app->display_scale;
    return r;
}

int chrome_search_hit(const App *app, float x, float y)
{
    const Session *s = app_active_session_const(app);
    SDL_FRect r;
    float pad, button_width, button_y;
    int button;
    if (!s || !s->search.open)
        return CHROME_SEARCH_NONE;
    r = search_rect(app);
    if (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h)
        return CHROME_SEARCH_NONE;
    pad = 4.0f * app->display_scale;
    button_y = r.y + pad + app->glyphs.cell_height;
    if (y < button_y)
        return CHROME_SEARCH_TEXT;
    button_width = (float)(4 * app->glyphs.cell_width);
    button = (int)((x - r.x - pad) / button_width);
    if (x < r.x + pad || button < 0 || button > 4)
        return CHROME_SEARCH_TEXT;
    return CHROME_SEARCH_CASE + button;
}

static float search_draw_text(App *app, const char *text, size_t length,
                              float x, float y, SDL_Color color)
{
    const char *p = text;
    const char *end = text + length;
    while (p < end && *p) {
        char utf8[8];
        char *finish;
        Uint32 cp = SDL_StepUTF8(&p, NULL);
        if (!cp)
            break;
        finish = SDL_UCS4ToUTF8(cp, utf8);
        glyphs_draw_text(&app->glyphs, utf8, (size_t)(finish - utf8),
                         x, y, false, false, color);
        x += (float)app->glyphs.cell_width;
    }
    return x;
}

void chrome_draw_search(App *app)
{
    Session *s = app_active_session(app);
    Search *search;
    SDL_FRect r;
    SDL_Rect clip, area;
    float pad, x, y, caret_x, shift = 0.0f, button_width;
    bool glass_mode = window_backdrop_is_glass(app->backdrop);
    bool light_bg = ((int)app->settings.colors.background.r +
                     (int)app->settings.colors.background.g +
                     (int)app->settings.colors.background.b) > 384;
    SDL_Color bg = { 32, 36, 44, 255 };
    SDL_Color button_bg = { 66, 75, 90, 255 };
    SDL_Color active_bg = { 66, 115, 145, 255 };
    SDL_Color fg = { 235, 239, 244, 255 };
    SDL_Color accent = { 136, 192, 208, 255 };
    static const char *labels[] = { "Aa", ".*", "<", ">", "x" };
    char status[160];
    int before, i;
    if (!s || !s->search.open)
        return;
    search = &s->search;
    r = search_rect(app);
    pad = 4.0f * app->display_scale;
    button_width = (float)(4 * app->glyphs.cell_width);
    if (glass_mode) {
        SDL_Color cap_fill = light_bg
            ? (SDL_Color){ 246, 249, 254, 198 }
            : (SDL_Color){  18,  24,  33, 188 };
        if (light_bg) {
            fg = (SDL_Color){ 24, 30, 38, 255 };
            accent = (SDL_Color){ 24, 116, 178, 255 };
        }
        glass_draw_capsule(&app->glass, app->renderer, r.x, r.y, r.w, r.h,
                           10.0f * app->display_scale, cap_fill, light_bg, 0.9f);
    } else {
        chrome_fill_rect(app->renderer, r.x, r.y, r.w, r.h, bg);
        chrome_fill_rect(app->renderer, r.x, r.y + r.h - 1.0f, r.w, 1.0f, accent);
    }
    clip.x = (int)(r.x + pad);
    clip.y = (int)(r.y + pad);
    clip.w = (int)(r.w - 2.0f * pad);
    clip.h = app->glyphs.cell_height;
    if (clip.w <= 0)
        return;
    SDL_SetRenderClipRect(app->renderer, &clip);
    x = (float)clip.x;
    y = (float)clip.y;
    before = utf8_codepoint_count(search->query, search->cursor);
    caret_x = x + (float)((before + 1) * app->glyphs.cell_width);
    if (caret_x > x + clip.w - app->glyphs.cell_width)
        shift = caret_x - (x + clip.w - app->glyphs.cell_width);
    x -= shift;
    x = search_draw_text(app, "/", 1, x, y, accent);
    x = search_draw_text(app, search->query, search->cursor, x, y, fg);
    caret_x = x;
    if (s->composing_length)
        x = search_draw_text(app, s->composing, (size_t)s->composing_length,
                             x, y, accent);
    search_draw_text(app, search->query + search->cursor,
                     search->length - search->cursor, x, y, fg);
    chrome_fill_rect(app->renderer, caret_x, y, 1.0f,
                     (float)app->glyphs.cell_height, accent);
    SDL_SetRenderClipRect(app->renderer, NULL);

    area.x = (int)(caret_x / app->display_scale);
    area.y = (int)(y / app->display_scale);
    area.w = (int)(app->glyphs.cell_width / app->display_scale);
    area.h = (int)(app->glyphs.cell_height / app->display_scale);
    SDL_SetTextInputArea(app->window, &area, 0);

    clip.y = (int)(r.y + pad + app->glyphs.cell_height);
    clip.h = app->glyphs.cell_height;
    SDL_SetRenderClipRect(app->renderer, &clip);
    for (i = 0; i < 5; i++) {
        bool active = (i == 0 && search->case_sensitive) ||
                      (i == 1 && search->regex);
        x = r.x + pad + (float)i * button_width;
        if (glass_mode) {
            SDL_Color pill_col = light_bg
                ? (active ? (SDL_Color){ 64, 145, 215, 160 }
                          : (SDL_Color){ 255, 255, 255, 145 })
                : (active ? (SDL_Color){ 88, 172, 224, 112 }
                          : (SDL_Color){ 235, 244, 255, 34 });
            glass_draw_capsule(&app->glass, app->renderer, x, (float)clip.y,
                               button_width - 2.0f, (float)clip.h,
                               5.0f * app->display_scale, pill_col, light_bg,
                               active ? 0.75f : 0.40f);
        } else {
            chrome_fill_rect(app->renderer, x, (float)clip.y,
                             button_width - 2.0f, (float)clip.h,
                             active ? active_bg : button_bg);
        }
        search_draw_text(app, labels[i], strlen(labels[i]),
                         x + (float)app->glyphs.cell_width, (float)clip.y, fg);
    }
    if (search->error[0])
        snprintf(status, sizeof status, "%s", search->error);
    else if (search->count && search->selected < search->count)
        snprintf(status, sizeof status, "%zu/%zu%s  Alt+C Alt+R F3 Shift+F3",
                 search->selected + 1, search->count,
                 search_pending(search) ? "..." : "");
    else
        snprintf(status, sizeof status, "%s  Alt+C Alt+R F3 Shift+F3",
                 search_pending(search) ? "Searching..." : "0/0");
    search_draw_text(app, status, strlen(status), r.x + pad + 5.0f * button_width,
                     (float)clip.y, fg);
    SDL_SetRenderClipRect(app->renderer, NULL);
}
