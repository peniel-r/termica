/*
 * termica - window chrome: layout geometry, title bar, scrollbar and status bar.
 * See chrome.h.
 */
#include "chrome.h"
#include "i18n.h"
#include "lua_engine.h"
#include "tab_style.h"
#include "i18n.h"
#include "ui_render.h"

#include <ctype.h>
#include <math.h>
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

static int chrome_default_padding(const App *app)
{
    float padding = app->decoration == WINDOW_DECORATION_COMPACT ? 8.0f : 12.0f;
    int px = (int)(padding * app->display_scale);
    int radius = chrome_corner_radius(app);
    int min_clear = radius > 0 ? (int)((float)radius * 0.45f) : 0;

    return px < min_clear ? min_clear : px;
}

int chrome_padding_left(const App *app)
{
    if (app->settings.padding_left >= 0)
        return (int)((float)app->settings.padding_left * app->display_scale + 0.5f);
    return chrome_default_padding(app);
}

int chrome_padding_right(const App *app)
{
    if (app->settings.padding_right >= 0)
        return (int)((float)app->settings.padding_right * app->display_scale + 0.5f);
    return chrome_default_padding(app);
}

int chrome_padding_top(const App *app)
{
    if (app->settings.padding_top >= 0)
        return (int)((float)app->settings.padding_top * app->display_scale + 0.5f);
    return 0;
}

int chrome_padding_bottom(const App *app)
{
    if (app->settings.padding_bottom >= 0)
        return (int)((float)app->settings.padding_bottom * app->display_scale + 0.5f);
    return 0;
}

int chrome_padding(const App *app)
{
    return chrome_padding_left(app);
}

int chrome_title_bar_height(const App *app)
{
    if (!app->title_bar || !chrome_custom_frame(app))
        return 0;
    return (int)(WINDOW_TITLE_BAR_HEIGHT * app->display_scale + 0.5f);
}

bool chrome_tab_strip_visible(const App *app)
{
    return app && !app->zen_mode && app->settings.tab_bar && app_tab_count(app) > 1;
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
    return 0;
}

/* Both bands use their own font metrics and the same logical height rules. */
static int statusbar_height(const App *app, const Statusbar *bar,
                            const Glyphs *glyphs, bool visible)
{
    int cell;

    if (!app || !visible)
        return 0;
    if (bar->height > 0) {
        int h = bar->height;
        if (h > STATUSBAR_HEIGHT_MAX)
            h = STATUSBAR_HEIGHT_MAX;
        return (int)((float)h * app->display_scale + 0.5f);
    }
    cell = glyphs->cell_height;
    if (cell < 1)
        cell = app->glyphs.cell_height;
    return cell + 2 * (int)(STATUSBAR_VPAD * app->display_scale);
}

int chrome_statusbar_height(const App *app)
{
    return app ? statusbar_height(app, &app->statusbar,
                                  &app->statusbar_glyphs,
                                  !app->zen_mode && app->settings.statusbar) : 0;
}

int chrome_top_bar_height(const App *app)
{
    return app ? statusbar_height(app, &app->top_bar, &app->top_bar_glyphs,
                                  !app->zen_mode && app->settings.top_bar) : 0;
}

int chrome_statusbar_bottom_height(const App *app)
{
    return chrome_statusbar_height(app);
}

int chrome_top(const App *app)
{
    int top_bar = chrome_top_bar_height(app);
    int top_pad = chrome_padding_top(app);

    /* A native frame has no drag strip, only padding - unless multiple tabs
     * are open, in which case the tab strip sits at the top of the client. */
    if (!chrome_custom_frame(app)) {
        if (chrome_tab_strip_visible(app))
            return top_pad + (int)(WINDOW_TAB_STRIP_HEIGHT * app->display_scale + 0.5f) +
                   (app->settings.padding_top >= 0 ? 0 : chrome_default_padding(app) / 2) +
                   top_bar;
        return (app->settings.padding_top >= 0 ? top_pad : chrome_default_padding(app)) + top_bar;
    }
    return top_pad + chrome_header_height(app) + top_bar;
}

/* ------------------------------------------------------------------------- */
/* Scrollbar                                                                  */
/* ------------------------------------------------------------------------- */

void chrome_scrollbar_geometry(App *app, ScrollBar *bar)
{
    Session *s = app_active_session(app);
    GhosttyTerminalScrollbar data;
    int pixel_width;
    int pixel_height;

    memset(bar, 0, sizeof *bar);
    if (!s || !term_scrollbar(&s->term, &data) || data.total <= data.len)
        return;
    if (term_viewport_at_bottom(&s->term))
        return;

    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    (void)pixel_height;
    bar->track_height = (float)app->rows * (float)app->glyphs.cell_height;
    if (bar->track_height <= 0.0f)
        return;

    bar->width = 4.0f * app->display_scale;
    if (bar->width < 2.0f)
        bar->width = 2.0f;
    /* Keep the scrollbar inside the active pane's card content. Falling back
     * to the window edge preserves the flat single-pane layout. */
    Pane *pane = layout_active_pane(&app->layout);
    float right = (float)pixel_width - 9.0f;
    if (pane && pane->visible && pane->content_w > 0) {
        right = (float)(pane->grid_left + pane->content_w) -
                2.0f * app->display_scale;
        if (right > (float)pixel_width - 9.0f)
            right = (float)pixel_width - 9.0f;
    }
    bar->x = right - bar->width;
    if (bar->x < 0.0f)
        bar->x = 0.0f;
    bar->track_top = (float)app->grid_top;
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

bool chrome_scrollbar_hit(const ScrollBar *bar, float x, float y,
                          float window_width)
{
    float left = bar->x - 3.0f;
    float right = bar->x + bar->width + 3.0f;
    float limit = window_width - 9.0f;   /* the resize border starts here */

    if (!bar->visible)
        return false;
    if (right > limit)
        right = limit;
    if (x < left || x > right)
        return false;
    return y >= bar->track_top && y <= bar->track_top + bar->track_height;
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
void chrome_draw_scrollbar(App *app)
{
    Session *s = app_active_session(app);
    ScrollBar bar;
    SDL_Color color = { 150, 158, 168, 190 };

    if (!s)
        return;
    chrome_scrollbar_geometry(app, &bar);
    if (!bar.visible)
        return;

    /* The thumb brightens while it is held, so a drag has feedback even
     * when the view itself is a moment behind. */
    if (s->bar_drag)
        color.a = 255;
    chrome_fill_rect(app->renderer, bar.x, bar.track_top + bar.thumb_top,
                     bar.width, bar.thumb_height, color);
}

/* ------------------------------------------------------------------------- */
/* Tab strip                                                                  */
/* ------------------------------------------------------------------------- */

#define TAB_MIN_WIDTH   80
#define TAB_MAX_WIDTH   180
#define TAB_NEW_WIDTH   28
#define TAB_CLOSE_WIDTH 20

#define TAB_PINNED_WIDTH 40

typedef struct TabLayout {
    int start_x;
    int strip_height;
    int tab_width;      /* unpinned tabs                       */
    int pinned;         /* pinned tabs, which come first        */
    int pinned_width;
    int close_width;
    int new_width;
    int new_x;
    int right_edge;
} TabLayout;

static int tab_left(const TabLayout *layout, int index)
{
    if (index < layout->pinned)
        return layout->start_x + index * layout->pinned_width;
    return layout->start_x + layout->pinned * layout->pinned_width +
           (index - layout->pinned) * layout->tab_width;
}

static int tab_span(const TabLayout *layout, int index)
{
    return index < layout->pinned ? layout->pinned_width : layout->tab_width;
}

static bool compute_tab_layout(const App *app, TabLayout *out)
{
    int win_w = 0;
    int win_h = 0;
    int right_reserved = 0;
    int available;
    int tab_w;
    float scale = app->display_scale;
    int min_width = (int)(TAB_MIN_WIDTH * scale + 0.5f);
    int max_width = (int)(TAB_MAX_WIDTH * scale + 0.5f);

    memset(out, 0, sizeof *out);
    if (!chrome_tab_strip_visible(app))
        return false;

    int tab_count = app_tab_count(app);
    SDL_GetWindowSizeInPixels(app->window, &win_w, &win_h);
    (void)win_h;
    if (chrome_custom_frame(app) && app->title_bar) {
        out->strip_height = chrome_title_bar_height(app);
        right_reserved = WINDOW_TITLE_BAR_BUTTONS *
                         (int)(WINDOW_TITLE_BAR_BUTTON_WIDTH * scale + 0.5f) +
                         chrome_padding_right(app);
        out->start_x = chrome_padding_left(app);
    } else {
        out->strip_height = (int)(WINDOW_TAB_STRIP_HEIGHT * scale + 0.5f);
        right_reserved = chrome_padding_right(app);
        out->start_x = chrome_padding_left(app);
    }

    out->close_width = (int)(TAB_CLOSE_WIDTH * scale + 0.5f);
    out->new_width = (int)(TAB_NEW_WIDTH * scale + 0.5f);
    out->pinned = layout_pinned_count(layout_active_workspace(&app->layout));
    if (out->pinned > tab_count)
        out->pinned = tab_count;
    out->pinned_width = (int)(TAB_PINNED_WIDTH * scale + 0.5f);
    available = win_w - out->start_x - right_reserved - out->new_width -
                out->pinned * out->pinned_width;
    if (available < min_width)
        available = min_width;
    tab_w = tab_count > out->pinned ? available / (tab_count - out->pinned) : max_width;
    if (tab_w > max_width)
        tab_w = max_width;
    if (tab_w < min_width)
        tab_w = min_width;

    out->tab_width = tab_w;
    out->new_x = tab_left(out, tab_count);
    out->right_edge = out->new_x + out->new_width;
    return true;
}

/* Mouse events and SDL hit tests use window coordinates; drawing and the
 * shared tab layout use physical pixels. Display scale is not pixel density. */
static void pointer_pixels(const App *app, float *x, float *y)
{
    int width, height, pixel_width, pixel_height;
    SDL_GetWindowSize(app->window, &width, &height);
    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    if (width > 0 && height > 0) {
        *x *= (float)pixel_width / width;
        *y *= (float)pixel_height / height;
    }
}

void chrome_sync_tab_hit_region(const App *app)
{
    TabLayout layout;

    if (chrome_custom_frame(app) && compute_tab_layout(app, &layout)) {
        int width, height, pixel_width, pixel_height;
        SDL_GetWindowSize(app->window, &width, &height);
        SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
        window_set_tabs_width(pixel_width > 0
            ? (int)ceilf((float)layout.right_edge * width / pixel_width) : 0);
    } else
        window_set_tabs_width(0);
}

/* A name given to one of the tab's panes (a project's tab `title`, a
 * reopened tab's name), the focused pane's first. */
static const char *tab_name(const App *app, int index)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    Pane *members[LAYOUT_MAX_PANES];
    const char *found = NULL;
    const Tab *tab;
    int n;

    if (!ws || index < 0 || index >= ws->tab_count)
        return NULL;
    tab = ws->tabs[index];
    n = layout_collect_tab_panes(&app->layout, tab, members, LAYOUT_MAX_PANES);
    for (int i = 0; i < n; i++) {
        if (!members[i]->title_override[0])
            continue;
        if (members[i]->id == tab->active_pane_id)
            return members[i]->title_override;
        if (!found)
            found = members[i]->title_override;
    }
    return found;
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
    snprintf(out, capacity, TR("Tab %d"), index + 1);
}

bool chrome_tab_hit(const App *app, float x, float y, int *out_tab,
                    bool *out_close, bool *out_new)
{
    TabLayout layout;
    int ix;

    if (out_tab) *out_tab = -1;
    if (out_close) *out_close = false;
    if (out_new) *out_new = false;
    if (!compute_tab_layout(app, &layout))
        return false;
    pointer_pixels(app, &x, &y);
    float top_y = (float)chrome_padding_top(app);
    if (y < top_y || y >= top_y + (float)layout.strip_height || x < 0.0f)
        return false;
    ix = (int)x;

    if (ix >= layout.new_x && ix < layout.new_x + layout.new_width) {
        if (out_new)
            *out_new = true;
        return true;
    }
    for (int index = 0; index < app_tab_count(app); index++) {
        int x0 = tab_left(&layout, index);
        int w = tab_span(&layout, index);

        if (ix < x0 || ix >= x0 + w)
            continue;
        if (out_tab)
            *out_tab = index;
        /* Pinned tabs have no close button. */
        if (out_close && index >= layout.pinned && ix - x0 >= w - layout.close_width)
            *out_close = true;
        return true;
    }
    return false;
}

void chrome_pointer_to_pixels(const App *app, float *x, float *y)
{
    pointer_pixels(app, x, y);
}

bool chrome_tab_rect(const App *app, int index, SDL_FRect *out)
{
    TabLayout layout;

    if (!compute_tab_layout(app, &layout) || index < 0 || index >= app_tab_count(app))
        return false;
    out->x = (float)tab_left(&layout, index);
    out->y = (float)chrome_padding_top(app);
    out->w = (float)tab_span(&layout, index);
    out->h = (float)layout.strip_height;
    return true;
}

int chrome_tab_drop_index(const App *app, float px)
{
    TabLayout layout;
    int count = app_tab_count(app);

    if (!compute_tab_layout(app, &layout) || count == 0)
        return -1;
    for (int i = 0; i < count; i++)
        if (px < (float)(tab_left(&layout, i) + tab_span(&layout, i)))
            return i;
    return count - 1;
}

/* What the tab strip shows: the tab's name, then format-tab-title, then a
 * pane's given name, then the shell's title or folder. */
void chrome_tab_title(App *app, int index, char *out, size_t cap)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    const Tab *tab = ws && index >= 0 && index < ws->tab_count ? ws->tabs[index] : NULL;
    Session *s = app_tab_session(app, index);
    const char *name;

    if (!out || !cap)
        return;
    if (tab && tab->title[0]) {
        SDL_strlcpy(out, tab->title, cap);
        return;
    }
    if (s && app->lua && lua_engine_has_hook(app->lua, LUA_HOOK_FORMAT_TAB_TITLE)) {
        if (!s->lua_tab_title_valid) {
            int active = index == app_tab_index(app);
            if (!lua_engine_format_tab_title(app->lua, s, index, active,
                                             app_tab_attention(app, index),
                                             s->lua_tab_title, sizeof s->lua_tab_title)) {
                name = tab_name(app, index);
                if (name)
                    SDL_strlcpy(s->lua_tab_title, name, sizeof s->lua_tab_title);
                else
                    chrome_tab_label(s, index, s->lua_tab_title, sizeof s->lua_tab_title);
            }
            s->lua_tab_title_valid = true;
        }
        SDL_strlcpy(out, s->lua_tab_title, cap);
        return;
    }
    name = tab_name(app, index);
    if (name)
        SDL_strlcpy(out, name, cap);
    else
        chrome_tab_label(s, index, out, cap);
}

void chrome_update_tab_hover(App *app, float x, float y)
{
    int tab = -1;
    bool is_new = false;

    chrome_tab_hit(app, x, y, &tab, NULL, &is_new);
    if (tab != app->tab_hover || is_new != app->tab_new_hover) {
        app->tab_hover = tab;
        app->tab_new_hover = is_new;
        app->needs_redraw = true;
    }
}

/* A circle outline, for the "running" tab activity. */
static void chrome_draw_ring(SDL_Renderer *renderer, float cx, float cy, float r, SDL_Color c)
{
    SDL_FPoint points[17];

    for (int k = 0; k <= 16; k++) {
        float a = (float)k * (2.0f * SDL_PI_F / 16.0f);
        points[k] = (SDL_FPoint){ cx + r * SDL_cosf(a), cy + r * SDL_sinf(a) };
    }
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
    SDL_RenderLines(renderer, points, 17);
}

static void draw_tab_strip_items(App *app, const TabLayout *layout)
{
    SDL_Renderer *renderer = app->renderer;
    float s = app->display_scale;
    int strip_h = layout->strip_height;
    int top_yi = chrome_padding_top(app);
    float top_y = (float)top_yi;
    int new_w = layout->new_width;
    int close_w = layout->close_width;
    int pad_x = (int)(8.0f * s + 0.5f);
    bool glass_mode = window_backdrop_is_glass(app->backdrop);
    bool squircle_tabs = app->settings.tab_shape == SETTINGS_TAB_SHAPE_SQUIRCLE;
    bool use_squircle = glass_mode || squircle_tabs;
    bool light_bg = ((int)app->settings.colors.background.r +
                     (int)app->settings.colors.background.g +
                     (int)app->settings.colors.background.b) > 384;
    int tab_count = app_tab_count(app);
    int active_tab = app_tab_index(app);
    int i;

    const Workspace *strip_ws = layout_active_workspace(&app->layout);

    for (i = 0; i < tab_count; i++) {
        Session *s_item = app_tab_session(app, i);
        const Tab *tab = strip_ws && i < strip_ws->tab_count ? strip_ws->tabs[i] : NULL;
        int tx = tab_left(layout, i);
        int tab_w = tab_span(layout, i);
        bool pinned = i < layout->pinned;
        bool active = (i == active_tab);
        bool hovered = (i == app->tab_hover);
        bool renaming = tab && app->tab_ui.renaming && app->tab_ui.rename_tab == tab->id;
        bool dragged = tab && app->tab_ui.dragging && app->tab_ui.drag_tab == tab->id;
        SDL_Color bg = { 255, 255, 255, active ? 32 : (hovered || dragged ? 18 : 6) };
        SDL_Color accent = app->settings.colors.has_accent
            ? (SDL_Color){ app->settings.colors.accent.r,
                           app->settings.colors.accent.g,
                           app->settings.colors.accent.b, 220 }
            : (SDL_Color){ 136, 192, 208, 220 };
        SDL_Color fg = active ? CHROME_TITLE_TEXT : CHROME_STATUS_TEXT;
        TabRgb tint;
        bool tinted = tab && tab_color_rgb(tab->color, &tint);
        char label[128];
        const char *p;
        SDL_Rect clip;
        int text_y = top_yi + (strip_h - app->glyphs.cell_height) / 2;
        int col = 0;

        if (light_bg) {
            fg = active ? (SDL_Color){ 24, 30, 38, 255 }
                        : (SDL_Color){ 88, 98, 112, 255 };
        }
        if (glass_mode) {
            if (active || hovered || dragged) {
                SDL_Color pill_bg = light_bg
                    ? (SDL_Color){ 255, 255, 255, active ? 138 : 76 }
                    : (SDL_Color){ 235, 244, 255, active ? 44 : 22 };
                glass_draw_capsule(&app->glass, renderer,
                                   (float)tx + 2.0f * s, top_y + 3.0f * s,
                                   (float)tab_w - 4.0f * s,
                                   (float)strip_h - 6.0f * s,
                                   7.0f * s, pill_bg, light_bg,
                                   active ? 0.78f : 0.36f);
            }
        } else if (squircle_tabs) {
            SDL_Color pill_bg = light_bg
                ? (SDL_Color){ 255, 255, 255, active ? 132 : (hovered || dragged ? 76 : 30) }
                : (SDL_Color){ 255, 255, 255, active ? 34 : (hovered || dragged ? 20 : 8) };
            float rim_scale = active ? 0.42f : (hovered || dragged ? 0.22f : 0.0f);
            glass_draw_capsule(&app->glass, renderer,
                               (float)tx + 2.0f * s, top_y + 3.0f * s,
                               (float)tab_w - 4.0f * s,
                               (float)strip_h - 6.0f * s,
                               7.0f * s, pill_bg, light_bg, rim_scale);
            if (active && !tinted && (float)tab_w > 18.0f * s)
                ui_render_fill_rounded_rect(renderer, (float)tx + 8.0f * s,
                                            top_y + (float)strip_h - 5.0f * s,
                                            (float)tab_w - 16.0f * s, 2.0f * s,
                                            1.0f * s, accent);
        } else {
            chrome_fill_rect(renderer, (float)tx + 1.0f, top_y + 2.0f, (float)tab_w - 2.0f,
                             (float)strip_h - 3.0f, bg);
            if (active && !tinted)
                chrome_fill_rect(renderer, (float)tx + 1.0f, top_y + (float)strip_h - 3.0f,
                                 (float)tab_w - 2.0f, 2.0f, accent);
        }
        /* IP-202: a coloured tab is tinted and underlined in its colour. */
        if (tinted) {
            if (use_squircle) {
                glass_draw_capsule(&app->glass, renderer,
                                   (float)tx + 2.0f * s, top_y + 3.0f * s,
                                   (float)tab_w - 4.0f * s,
                                   (float)strip_h - 6.0f * s,
                                   7.0f * s,
                                   (SDL_Color){ tint.r, tint.g, tint.b, active ? 46 : 26 },
                                   light_bg, 0.0f);
                if ((float)tab_w > 18.0f * s)
                    ui_render_fill_rounded_rect(renderer, (float)tx + 8.0f * s,
                                                top_y + (float)strip_h - 5.0f * s,
                                                (float)tab_w - 16.0f * s,
                                                (active ? 2.5f : 2.0f) * s,
                                                1.0f * s,
                                                (SDL_Color){ tint.r, tint.g, tint.b, 235 });
            } else {
                chrome_fill_rect(renderer, (float)tx + 3.0f * s, top_y + 4.0f * s,
                                 (float)tab_w - 6.0f * s, (float)strip_h - 8.0f * s,
                                 (SDL_Color){ tint.r, tint.g, tint.b, active ? 46 : 26 });
                chrome_fill_rect(renderer, (float)tx + 4.0f * s, top_y + (float)strip_h - 4.0f * s,
                                 (float)tab_w - 8.0f * s, (active ? 3.0f : 2.0f) * s,
                                 (SDL_Color){ tint.r, tint.g, tint.b, 235 });
            }
        }

        if (text_y < top_yi)
            text_y = top_yi;
        /* IP-006: a dot for the tab's highest attention reason; IP-202: a
         * ring while a command runs and there is nothing else to say. */
        uint8_t badge = attention_top(app_tab_attention(app, i));
        bool running = !badge && app_tab_running(app, i);
        SDL_Color dot = badge == ATTENTION_BLOCKED ? (SDL_Color){ 224, 175, 104, 255 }
                      : badge == ATTENTION_FAILED ? (SDL_Color){ 247, 118, 142, 255 }
                      : badge == ATTENTION_DONE   ? (SDL_Color){ 158, 206, 106, 255 }
                      : (SDL_Color){ accent.r, accent.g, accent.b, 255 };
        float d = 7.0f * s;

        if (pinned) {
            /* Compact: the icon, or the name's first letter, centred. */
            char glyph[LAYOUT_TAB_ICON_MAX];
            float gx;

            if (tab && tab->icon[0]) {
                SDL_strlcpy(glyph, tab->icon, sizeof glyph);
            } else {
                const char *q = label;
                char *end;
                Uint32 cp;

                chrome_tab_title(app, i, label, sizeof label);
                cp = SDL_StepUTF8(&q, NULL);
                end = SDL_UCS4ToUTF8(cp ? (Uint32)SDL_toupper((int)cp) : '?', glyph);
                *end = '\0';
            }
            gx = (float)tx + ((float)tab_w - (float)app->glyphs.cell_width) * 0.5f;
            glyphs_draw_text(&app->glyphs, glyph, strlen(glyph), gx, (float)text_y, false,
                             false, tinted ? (SDL_Color){ tint.r, tint.g, tint.b, 255 } : fg);
            if (badge || running) {
                float bx = (float)(tx + tab_w) - d - 3.0f * s;
                float by = top_y + 4.0f * s;
                if (badge)
                    ui_render_fill_rounded_rect(renderer, bx, by, d, d, d * 0.5f, dot);
                else
                    chrome_draw_ring(renderer, bx + d * 0.5f, by + d * 0.5f, d * 0.5f,
                                     (SDL_Color){ fg.r, fg.g, fg.b, 200 });
            }
            continue;
        }

        int badge_w = 0;
        if (badge) {
            ui_render_fill_rounded_rect(renderer, (float)(tx + pad_x),
                                        top_y + (float)strip_h * 0.5f - d * 0.5f, d, d,
                                        d * 0.5f, dot);
            badge_w = (int)(d + 5.0f * s + 0.5f);
        } else if (running) {
            chrome_draw_ring(renderer, (float)(tx + pad_x) + d * 0.5f,
                             top_y + (float)strip_h * 0.5f,
                             d * 0.5f, (SDL_Color){ fg.r, fg.g, fg.b, 200 });
            badge_w = (int)(d + 5.0f * s + 0.5f);
        }
        if (tab && tab->icon[0] && !renaming) {
            glyphs_draw_text(&app->glyphs, tab->icon, strlen(tab->icon),
                             (float)(tx + pad_x + badge_w), (float)text_y, false, false,
                             tinted ? (SDL_Color){ tint.r, tint.g, tint.b, 255 } : fg);
            badge_w += 2 * app->glyphs.cell_width;
        }
        clip.x = tx + pad_x + badge_w;
        clip.y = top_yi;
        clip.w = tab_w - pad_x - badge_w - close_w;
        clip.h = strip_h;
        if (renaming) {
            /* IP-202: the name being edited, with its caret. */
            const TabUiState *r = &app->tab_ui;
            SDL_Color field = light_bg ? (SDL_Color){ 255, 255, 255, 230 }
                                       : (SDL_Color){ 20, 24, 31, 235 };
            SDL_Color text = light_bg ? (SDL_Color){ 24, 30, 38, 255 }
                                      : (SDL_Color){ 230, 235, 242, 255 };
            float caret_x = (float)clip.x;
            size_t offset;

            chrome_fill_rect(renderer, (float)clip.x - 3.0f * s, top_y + 5.0f * s,
                             (float)clip.w + 3.0f * s, (float)strip_h - 10.0f * s, field);
            SDL_SetRenderClipRect(renderer, &clip);
            p = r->rename_text;
            offset = 0;
            while (*p) {
                char utf8[8];
                char *end;
                Uint32 cp = SDL_StepUTF8(&p, NULL);
                float cx = (float)(clip.x + col * app->glyphs.cell_width);

                if (!cp)
                    break;
                if (r->rename_all)
                    chrome_fill_rect(renderer, cx, (float)text_y, (float)app->glyphs.cell_width,
                                     (float)app->glyphs.cell_height,
                                     (SDL_Color){ accent.r, accent.g, accent.b, 110 });
                if (offset == r->rename_cursor)
                    caret_x = cx;
                end = SDL_UCS4ToUTF8(cp, utf8);
                *end = '\0';
                glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8), cx, (float)text_y,
                                 false, false, text);
                col++;
                offset = (size_t)(p - r->rename_text);
            }
            if (r->rename_cursor >= r->rename_len)
                caret_x = (float)(clip.x + col * app->glyphs.cell_width);
            chrome_fill_rect(renderer, caret_x, (float)text_y, 1.0f * s,
                             (float)app->glyphs.cell_height, accent);
            SDL_SetRenderClipRect(renderer, NULL);
            {
                SDL_Rect area = { (int)(caret_x / s), (int)((float)text_y / s),
                                  (int)((float)app->glyphs.cell_width / s),
                                  (int)((float)app->glyphs.cell_height / s) };
                SDL_SetTextInputArea(app->window, &area, 0);
            }
        } else if (clip.w > 0) {
            chrome_tab_title(app, i, label, sizeof label);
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
        /* IP-006: OSC 9;4 progress as a thin bar along the tab's bottom. */
        {
            GhosttyTerminalProgressState state;
            int8_t value;

            if (app_tab_progress(app, i, &state, &value)) {
                float bx = (float)tx + 6.0f * s;
                float bw = (float)tab_w - 12.0f * s;
                float bh = 2.0f * s;
                float by = top_y + (float)strip_h - 6.0f * s;
                SDL_Color color = state == GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR
                    ? (SDL_Color){ 247, 118, 142, 230 }
                    : (SDL_Color){ accent.r, accent.g, accent.b, 230 };
                bool partial = (state == GHOSTTY_TERMINAL_PROGRESS_STATE_SET ||
                                state == GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR ||
                                state == GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE) &&
                               value >= 0;

                if (state == GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE ||
                    state == GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE)
                    color.a = 110;
                chrome_fill_rect(renderer, bx, by, bw, bh,
                                 (SDL_Color){ fg.r, fg.g, fg.b, 40 });
                chrome_fill_rect(renderer, bx, by,
                                 partial ? bw * (float)SDL_min(value, 100) / 100.0f : bw,
                                 bh, color);
            }
        }
        /* Small 'x' close icon on the right side of each tab. */
        {
            float cx = (float)(tx + tab_w - close_w / 2);
            float cy = top_y + (float)strip_h * 0.5f;
            float r = 3.0f * s;

            SDL_SetRenderDrawColor(renderer, fg.r, fg.g, fg.b,
                                   active || hovered ? 200 : 110);
            SDL_RenderLine(renderer, cx - r, cy - r, cx + r, cy + r);
            SDL_RenderLine(renderer, cx - r, cy + r, cx + r, cy - r);
        }
    }

    /* '+' button to open a new tab. */
    {
        int nx = layout->new_x;
        float cx = (float)nx + (float)new_w * 0.5f;
        float cy = top_y + (float)strip_h * 0.5f;
        float r = 4.0f * s;

        if (app->tab_new_hover) {
            if (use_squircle) {
                SDL_Color pill_hover = glass_mode
                    ? (light_bg ? (SDL_Color){ 255, 255, 255, 110 }
                                : (SDL_Color){ 235, 244, 255, 34 })
                    : (light_bg ? (SDL_Color){ 255, 255, 255, 96 }
                                : (SDL_Color){ 255, 255, 255, 26 });
                glass_draw_capsule(&app->glass, renderer,
                                   (float)nx + 2.0f * s, top_y + 3.0f * s,
                                   (float)new_w - 4.0f * s,
                                   (float)strip_h - 6.0f * s,
                                   7.0f * s, pill_hover, light_bg,
                                   glass_mode ? 0.55f : 0.30f);
            } else {
                SDL_Color hover = { 255, 255, 255, 24 };
                chrome_fill_rect(renderer, (float)nx + 1.0f, top_y + 2.0f,
                                 (float)new_w - 2.0f, (float)strip_h - 3.0f, hover);
            }
        }
        if (light_bg)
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

/* Title buttons share the same pixel geometry as their drawing. */
bool chrome_title_button_at(const App *app, float x, float y, int *index)
{
    int width;
    int height;
    float left;
    int button_width = (int)(WINDOW_TITLE_BAR_BUTTON_WIDTH * app->display_scale + 0.5f);

    if (!app->title_bar || !chrome_custom_frame(app))
        return false;
    pointer_pixels(app, &x, &y);
    SDL_GetWindowSizeInPixels(app->window, &width, &height);
    (void)height;
    float top_y = (float)chrome_padding_top(app);
    if (y < top_y || y >= top_y + (float)chrome_title_bar_height(app))
        return false;
    left = (float)(width - WINDOW_TITLE_BAR_BUTTONS * button_width);
    if (x < left || x >= (float)width)
        return false;
    *index = (int)((x - left) / (float)button_width);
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
        app_request_quit(app);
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

static void draw_header_band(App *app, int pixel_width, int pixel_height,
                             int top_y, int band_height, SDL_Color tint)
{
    SDL_Renderer *renderer = app->renderer;
    SDL_Color no_border = { 0, 0, 0, 0 };
    SDL_Rect band = { 0, top_y, pixel_width, band_height };

    /* The tint follows the panel's rounded top corners instead of painting
     * a square band over them. When tint is fully transparent the header blends
     * seamlessly with the window's backdrop material underneath. */
    if (tint.a > 0) {
        SDL_SetRenderClipRect(renderer, &band);
        panel_draw(&app->panel, renderer, pixel_width, pixel_height,
                   chrome_corner_radius(app), tint, no_border);
        SDL_SetRenderClipRect(renderer, NULL);
    }
}

void chrome_draw_title_bar(App *app, int pixel_width, int pixel_height)
{
    SDL_Renderer *renderer = app->renderer;
    int top_yi = chrome_padding_top(app);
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
        : (SDL_Color){ 0, 0, 0, 0 };
    SDL_Color title_fg = light_bg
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
            draw_header_band(app, pixel_width, pixel_height,
                             top_yi, tab_layout.strip_height, tint);
            draw_tab_strip_items(app, &tab_layout);
        }
        return;
    }

    draw_header_band(app, pixel_width, pixel_height, top_yi, height, tint);

    for (index = 0; index < WINDOW_TITLE_BAR_BUTTONS; index++) {
        SDL_FRect area;
        SDL_Color hover;

        area.x = (float)(buttons_left + index * button_width);
        area.y = (float)top_yi;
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
            if (index == WINDOW_TITLE_BAR_BUTTONS - 1 && radius > 0) {
                /* Paint the close button through the panel's own shape, so
                 * its hover follows the top-right squircle instead of
                 * leaving a square notch or overhanging capsule beside the curve. */
                SDL_Color no_border = { 0, 0, 0, 0 };
                SDL_Color close_col = glass_mode
                    ? (SDL_Color){ 214, 58, 66, 210 }
                    : hover;
                SDL_Rect button_clip;

                button_clip.x = (int)area.x;
                button_clip.y = top_yi;
                button_clip.w = pixel_width - (int)area.x;
                button_clip.h = height;
                SDL_SetRenderClipRect(renderer, &button_clip);
                panel_draw(&app->panel, renderer, pixel_width, pixel_height,
                           radius, close_col, no_border);
                SDL_SetRenderClipRect(renderer, NULL);
            } else if (glass_mode) {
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
    text_x = chrome_padding_left(app);
    text_y = top_yi + (height - app->glyphs.cell_height) / 2;
    if (text_y < top_yi)
        text_y = top_yi;
    clip.x = text_x;
    clip.y = top_yi;
    clip.w = buttons_left - text_x - chrome_padding_right(app);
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

/* References only: rendering never replaces App state or copies a bar. */
typedef struct StatusbarView {
    const Statusbar *config;
    Glyphs *glyphs;
    StatusbarRuntime *runtime;
} StatusbarView;

/* Draw one styled run with the status bar font, advancing past it. */
static float statusbar_draw_text(Glyphs *glyphs, const char *text, size_t length,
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
        glyphs_draw_text_scaled(glyphs, utf8, (size_t)(term - utf8),
                                x, y, bold, italic, color, scale);
        x += (float)glyphs->cell_width;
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

typedef struct StatusbarImageCache {
    SDL_Renderer *renderer;
    SDL_Color foreground;
    char config_path[512];
    SbImageSlot slots[STATUSBAR_MAX_IMAGES];
} StatusbarImageCache;

static void statusbar_image_slots_clear(StatusbarImageCache *cache)
{
    int i;
    for (i = 0; i < STATUSBAR_MAX_IMAGES; i++) {
        if (cache->slots[i].texture)
            SDL_DestroyTexture(cache->slots[i].texture);
        memset(&cache->slots[i], 0, sizeof cache->slots[i]);
    }
}

void chrome_bar_images_invalidate(StatusbarRuntime *runtime)
{
    if (runtime->images) {
        statusbar_image_slots_clear(runtime->images);
        free(runtime->images);
        runtime->images = NULL;
    }
}

void chrome_statusbar_images_invalidate(App *app)
{
    chrome_bar_images_invalidate(&app->statusbar_runtime);
    chrome_bar_images_invalidate(&app->top_bar_runtime);
}

static void statusbar_prepare_images(App *app, StatusbarRuntime *runtime,
                                      const char *config_path,
                                      SDL_Color foreground)
{
    StatusbarImageCache *cache = runtime->images;

    if (!cache) {
        cache = (StatusbarImageCache *)calloc(1, sizeof *cache);
        if (!cache)
            return;
        runtime->images = cache;
    } else if (cache->renderer != app->renderer ||
               memcmp(&cache->foreground, &foreground, sizeof foreground) != 0 ||
               strcmp(cache->config_path, config_path) != 0) {
        statusbar_image_slots_clear(cache);
    }
    cache->renderer = app->renderer;
    cache->foreground = foreground;
    SDL_strlcpy(cache->config_path, config_path, sizeof cache->config_path);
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

static bool resolve_image_path(const char *raw, const char *config_path,
                               char *out, size_t cap)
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
    /* Relative paths belong to this bar's configuration directory. */
    if (config_path[0]) {
        char cfg[512];
        char *slash;
        char *fslash;
        SDL_strlcpy(cfg, config_path, sizeof cfg);
        slash = strrchr(cfg, '\\');
        fslash = strrchr(cfg, '/');
        if (fslash && (!slash || fslash > slash))
            slash = fslash;
        if (slash) {
            slash[1] = '\0';
            snprintf(out, cap, "%s%s", cfg, raw);
            if (SDL_GetPathInfo(out, &info) && info.type == SDL_PATHTYPE_FILE)
                return true;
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

SDL_Texture *chrome_load_image_texture(SDL_Renderer *renderer,
                                       const char *raw_path,
                                       const char *base_config_file,
                                       int target_w, int target_h,
                                       SDL_Color default_fg,
                                       int *out_w, int *out_h)
{
    char resolved[1024];

    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!renderer || !raw_path || !raw_path[0])
        return NULL;
    if (!resolve_image_path(raw_path, base_config_file ? base_config_file : "",
                            resolved, sizeof resolved))
        return NULL;
    if (has_svg_extension(resolved))
        return load_svg_texture(renderer, resolved, target_w, target_h,
                                default_fg, out_w, out_h);
    return load_pixmap_texture(renderer, resolved, out_w, out_h);
}

SDL_Texture *chrome_load_config_image(const App *app,
                                      const char *raw_path,
                                      int target_w, int target_h,
                                      int *out_w, int *out_h)
{
    char cfg_file[512] = "";
    SDL_Color fg;

    if (!app)
        return NULL;
    if (!settings_path(cfg_file, sizeof cfg_file))
        cfg_file[0] = '\0';
    fg = (SDL_Color){
        app->settings.colors.foreground.r,
        app->settings.colors.foreground.g,
        app->settings.colors.foreground.b,
        255
    };
    return chrome_load_image_texture(app->renderer, raw_path, cfg_file,
                                     target_w, target_h, fg, out_w, out_h);
}

static SbImageSlot *statusbar_get_image(App *app, const StatusbarView *view,
                                        int index, int bar_height,
                                        SDL_Color default_fg,
                                        int *out_draw_w, int *out_draw_h)
{
    const StatusbarImage *cfg;
    SbImageSlot *slot;
    int max_h = bar_height - 2 * (int)(STATUSBAR_VPAD * app->display_scale);
    int target_h;
    int target_w;

    if (index < 0 || index >= view->config->image_count ||
        index >= STATUSBAR_MAX_IMAGES || !view->runtime->images)
        return NULL;
    cfg = &view->config->images[index];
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

    slot = &view->runtime->images->slots[index];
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

        if (resolve_image_path(cfg->path, view->runtime->images->config_path,
                               resolved, sizeof resolved)) {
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

static void statusbar_cava_metrics(const App *app, const StatusbarModule *cava,
                                   int *out_bar_w, int *out_gap)
{
    float s = app->display_scale > 0.0f ? app->display_scale : 1.0f;
    int bw = (int)((float)cava->bar_width * s + 0.5f);
    int gap = (int)((float)cava->bar_gap * s + 0.5f);

    if (bw < 1)
        bw = 1;
    if (gap < 0)
        gap = 0;
    *out_bar_w = bw;
    *out_gap = gap;
}

static int statusbar_cava_pixel_width(const App *app, const Statusbar *sb,
                                      const StatusbarState *state)
{
    const StatusbarModule *cava = &sb->modules[STATUSBAR_CAVA];
    int bw, gap;
    int n = state->cava_level_count;

    if (n <= 0)
        return 0;
    statusbar_cava_metrics(app, cava, &bw, &gap);
    return n * bw + (n - 1) * gap;
}

/* Draw every styled run of a rendered line, left to right from `x`. */
static void statusbar_draw_runs(App *app, const StatusbarView *view,
                                const StatusbarState *state,
                                const char *line, const StatusbarRun *runs,
                                int run_count, float x, float text_y,
                                int bar_top, int bar_height,
                                SDL_Color default_fg)
{
    int index;

    for (index = 0; index < run_count; index++) {
        const StatusbarRun *run = &runs[index];
        if (run->image_index >= 0) {
            int dw = 0, dh = 0;
            SbImageSlot *slot = statusbar_get_image(app, view, run->image_index,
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
        if (run->cava_bars) {
            const StatusbarModule *cava = &view->config->modules[STATUSBAR_CAVA];
            int n = state->cava_level_count;
            int max_level = state->cava_max_level > 0 ? state->cava_max_level : 100;
            int bw, gap, total_w;
            float s = app->display_scale > 0.0f ? app->display_scale : 1.0f;
            float min_h, max_h, mid_y, bottom_y;
            SDL_Color color = run->style.has_fg ? run->style.fg : default_fg;
            int i;

            if (n <= 0 || !state->cava_levels)
                continue;
            if (run->style.dim) {
                color.r = (Uint8)(color.r * 0.5f);
                color.g = (Uint8)(color.g * 0.5f);
                color.b = (Uint8)(color.b * 0.5f);
            }
            statusbar_cava_metrics(app, cava, &bw, &gap);
            total_w = n * bw + (n - 1) * gap;
            if (run->style.has_bg)
                chrome_fill_rect(app->renderer, x, text_y, (float)total_w,
                                 (float)view->glyphs->cell_height, run->style.bg);

            min_h = (float)(int)(3.0f * s + 0.5f);
            if ((float)bw > min_h)
                min_h = (float)bw;
            if (cava->bar_height > 0) {
                max_h = (float)(int)((float)cava->bar_height * s + 0.5f);
            } else {
                float auto_h = (float)bar_height * 0.78f;
                float min_auto = (float)view->glyphs->cell_height + 4.0f * s;
                max_h = auto_h > min_auto ? auto_h : min_auto;
            }
            if (max_h > (float)bar_height - 2.0f * s)
                max_h = (float)bar_height - 2.0f * s;
            if (max_h < min_h)
                max_h = min_h;
            mid_y = (float)bar_top + (float)bar_height * 0.5f;
            bottom_y = (float)(int)(mid_y + max_h * 0.5f + 0.5f);

            for (i = 0; i < n; i++) {
                float t = (float)state->cava_levels[i] / (float)max_level;
                float h, by;

                if (t < 0.0f)
                    t = 0.0f;
                if (t > 1.0f)
                    t = 1.0f;
                if (t > 0.0f)
                    t = powf(t, 0.6f);
                h = (float)(int)(min_h + t * (max_h - min_h) + 0.5f);
                if (h < min_h)
                    h = min_h;
                if (cava->bar_style == STATUSBAR_CAVA_CENTERED)
                    by = (float)(int)(mid_y - h * 0.5f + 0.5f);
                else
                    by = bottom_y - h;
                chrome_fill_rect(app->renderer, x + (float)(i * (bw + gap)),
                                 by, (float)bw, h, color);
            }
            x += (float)total_w;
            continue;
        }
        {
            SDL_Color color = run->style.has_fg ? run->style.fg : default_fg;
            bool bold = run->style.bold;
            bool italic = run->style.italic;
            float scale = run->scale > 0.0f ? run->scale : 1.0f;
            int width = utf8_codepoint_count(line + run->start,
                                             (size_t)run->length) *
                        view->glyphs->cell_width;

            if (run->style.dim) {
                color.r = (Uint8)(color.r * 0.5f);
                color.g = (Uint8)(color.g * 0.5f);
                color.b = (Uint8)(color.b * 0.5f);
            }
            if (run->style.has_bg)
                chrome_fill_rect(app->renderer, x, text_y, (float)width,
                                 (float)view->glyphs->cell_height,
                                 run->style.bg);

            x = statusbar_draw_text(view->glyphs, line + run->start,
                                    (size_t)run->length, x, text_y,
                                    bold, italic, color, scale);
        }
    }
}

/* Turn the app's current state into the module values the renderer needs.
 * The strings point into the caller's buffers, which must outlive the
 * render calls that follow. */
/* What $program_status says for a record: its message, else its title,
 * else the state word. */
static const char *chrome_program_status_text(const ProgramStatusRecord *r)
{
    return r->message[0] ? r->message
         : r->title[0] ? r->title
         : program_status_state_name(r->state);
}

/* The marquee position of the active pane's $program_status text, or -1
 * when it is not scrolling. The bar redraws only when this changes. */
static int program_status_scroll_offset(const App *app, const Session *s)
{
    const ProgramStatus *ps;
    int top, columns;

    if (!s || !app->settings.program_status_marquee ||
        app->settings.program_status_width <= 0)
        return -1;
    ps = &s->term.program_status;
    top = program_status_top(ps);
    if (top < 0)
        return -1;
    columns = program_status_columns(chrome_program_status_text(&ps->records[top]));
    if (columns <= app->settings.program_status_width)
        return -1;
    return program_status_marquee_offset(SDL_GetTicks() - ps->records[top].message_since_ms,
                                         columns);
}

static void statusbar_fill_state(App *app, const StatusbarView *view,
                                 StatusbarState *state,
                                 char *dir_buf, size_t dir_cap,
                                 char *git_buf, size_t git_cap,
                                 char *dur_buf, size_t dur_cap,
                                 char *time_buf, size_t time_cap,
                                 char *cava_buf, size_t cava_cap,
                                 uint8_t *cava_levels_buf,
                                 char *status_buf, size_t status_cap)
{
    const Statusbar *sb = view->config;
    StatusbarRuntime *runtime = view->runtime;
    const Session *s = app_active_session_const(app);
    const Term *term = s ? &s->term : NULL;
    const char *pwd = term ? term_pwd(term) : NULL;

    memset(state, 0, sizeof *state);
    if (app->statusbar_user[0])
        state->user.value = app->statusbar_user;
    if (app->statusbar_hostname[0])
        state->hostname.value = app->statusbar_hostname;
    if (runtime->resource_ram.value[0]) {
        state->ram.value = runtime->resource_ram.value;
        state->ram.usage = &runtime->resource_ram;
    }
    if (runtime->resource_cpu.value[0]) {
        state->cpu.value = runtime->resource_cpu.value;
        state->cpu.usage = &runtime->resource_cpu;
    }
    if (runtime->resource_disk.value[0]) {
        state->disk.value = runtime->resource_disk.value;
        state->disk.usage = &runtime->resource_disk;
    }
    if (runtime->copilot_usage.value[0]) {
        const StatusbarModule *cm = &sb->modules[STATUSBAR_COPILOT];
        state->copilot.value = runtime->copilot_usage.value;
        state->copilot.usage = &runtime->copilot_usage;
        if (runtime->copilot_severity == 2)
            state->copilot.style = &cm->parsed_critical;
        else if (runtime->copilot_severity == 1)
            state->copilot.style = &cm->parsed_warning;
    } else if (term) {
        const char *uv = term_get_user_var(term, "COPILOT_BUDGET");
        if (uv && uv[0])
            state->copilot.value = uv;
    }
    state->custom_count =
        lua_engine_custom_statusbar_values(app->lua, &state->custom);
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

    /* IP-101: the most urgent OSC 7501 record: the app's icon (or name) and
     * its message, fitted to program_status.width. The text was sanitised
     * when stored and is drawn as plain text. */
    {
        const ProgramStatus *ps = &term->program_status;
        int top = program_status_top(ps);

        if (top >= 0) {
            const ProgramStatusRecord *r = &ps->records[top];
            const StatusbarModule *m = &sb->modules[STATUSBAR_PROGRAM_STATUS];
            const char *app_name = program_status_app(ps, top);
            const char *icon = settings_program_status_icon(&app->settings, app_name);
            char fitted[1024];

            program_status_fit(fitted, sizeof fitted, chrome_program_status_text(r),
                               app->settings.program_status_width,
                               app->settings.program_status_marquee,
                               SDL_GetTicks() - r->message_since_ms);
            if (icon) {
                /* "icon " for $symbol, then the message for $value. */
                int n = snprintf(status_buf, status_cap, "%s ", icon);

                state->program_status.symbol = status_buf;
                snprintf(status_buf + n + 1, status_cap - (size_t)n - 1, "%s", fitted);
                state->program_status.value = status_buf + n + 1;
            } else {
                snprintf(status_buf, status_cap, "%s%s%s", app_name,
                         app_name[0] ? ": " : "", fitted);
                state->program_status.value = status_buf;
            }
            if (r->state == PROGRAM_STATUS_BLOCKED)
                state->program_status.style = &m->parsed_warning;
            else if (r->state == PROGRAM_STATUS_ERROR)
                state->program_status.style = &m->parsed_critical;
        }
    }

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

    if (runtime->cava) {
        const StatusbarModule *cava = &sb->modules[STATUSBAR_CAVA];
        int count = 0;
        bool silent = true;

        if (cava_snapshot(runtime->cava, cava_levels_buf, CAVA_MAX_BARS,
                          &count, &silent) &&
            count > 0 && !(cava->hide_when_silent && silent)) {
            if (cava->bar_style == STATUSBAR_CAVA_GLYPHS) {
                statusbar_cava_format_bars(sb, cava_levels_buf, count,
                                           cava_buf, cava_cap);
                if (cava_buf[0])
                    state->cava.value = cava_buf;
            } else {
                int raw_max = runtime->cava_max_level > 0 ? runtime->cava_max_level : 100;
                int frame_max = 0;
                uint64_t now = SDL_GetTicks();
                float floor_level = (float)raw_max * 0.22f;
                int i;

                for (i = 0; i < count; i++) {
                    if ((int)cava_levels_buf[i] > frame_max)
                        frame_max = (int)cava_levels_buf[i];
                }
                if (runtime->cava_peak_ms > 0 && now > runtime->cava_peak_ms) {
                    float dt = (float)(now - runtime->cava_peak_ms) * 0.001f;
                    runtime->cava_peak *= expf(-0.35f * dt);
                }
                runtime->cava_peak_ms = now;
                if ((float)frame_max > runtime->cava_peak)
                    runtime->cava_peak = (float)frame_max;
                if (runtime->cava_peak < floor_level)
                    runtime->cava_peak = floor_level;

                state->cava_levels = cava_levels_buf;
                state->cava_level_count = count;
                state->cava_max_level = (int)(runtime->cava_peak + 0.5f);
                if (state->cava_max_level < 1)
                    state->cava_max_level = 1;
            }
        }
    }
}

/* Render and draw one container line. mode is left, centered, or
 * right-aligned within the bar. */
static void statusbar_draw_line(App *app, const StatusbarView *view,
                                const StatusbarState *state,
                                const char *format, float text_y,
                                int bar_top, int bar_height, int mode,
                                int pixel_width, SDL_Color default_fg)
{
    char line[STATUSBAR_LINE_BYTES];
    StatusbarRun runs[STATUSBAR_MAX_RUNS];
    int count = statusbar_render(view->config, state, format, line,
                                 sizeof line, runs, STATUSBAR_MAX_RUNS);
    int width = 0;
    int index;
    float x;

    if (count == 0)
        return;

    for (index = 0; index < count; index++) {
        if (runs[index].image_index >= 0) {
            int dw = 0, dh = 0;
            if (statusbar_get_image(app, view, runs[index].image_index,
                                    bar_height, default_fg, &dw, &dh))
                width += dw;
        } else if (runs[index].cava_bars) {
            width += statusbar_cava_pixel_width(app, view->config, state);
        } else {
            width += utf8_codepoint_count(line + runs[index].start,
                                           (size_t)runs[index].length) *
                     view->glyphs->cell_width;
        }
    }

    switch (mode) {
    case STATUSBAR_CENTER:
        x = (float)pixel_width / 2.0f - (float)width / 2.0f;
        break;
    case STATUSBAR_RIGHT:
        x = (float)(pixel_width - chrome_padding_right(app)) - (float)width;
        break;
    default:
        /* Keep left-aligned bar items anchored to the window padding rather
         * than shifting with the focused split pane's grid_left. */
        x = (float)chrome_padding_left(app);
        break;
    }
    if (x < (float)chrome_padding_left(app))
        x = (float)chrome_padding_left(app);

    statusbar_draw_runs(app, view, state, line, runs, count, x, text_y,
                        bar_top, bar_height, default_fg);
}

static void statusbar_draw_bar(App *app, const StatusbarView *view,
                               int top, int height, int pixel_width,
                               bool top_bar, SDL_Color default_fg)
{
    const Statusbar *sb = view->config;
    StatusbarState state;
    char dir_buf[512];
    char git_buf[256];
    char dur_buf[64];
    char time_buf[64];
    char cava_buf[512];
    uint8_t cava_levels[CAVA_MAX_BARS];
    char status_buf[1280];
    SDL_Rect old_clip;
    SDL_Rect clip = { 0, top, pixel_width, height };
    bool had_clip;
    float y;

    if (height <= 0)
        return;
    if (sb->image_count > 0) {
        char config_path[512] = "";
        if (top_bar)
            top_bar_path(config_path, sizeof config_path);
        else
            statusbar_path(config_path, sizeof config_path);
        statusbar_prepare_images(app, view->runtime, config_path, default_fg);
    }

    /* The panel supplies the shared backdrop; clip oversized fonts and runs
     * to their own band rather than painting over the header or cell grid. */
    had_clip = SDL_RenderClipEnabled(app->renderer);
    SDL_GetRenderClipRect(app->renderer, &old_clip);
    if (had_clip)
        SDL_GetRectIntersection(&clip, &old_clip, &clip);
    SDL_SetRenderClipRect(app->renderer, &clip);
    y = (float)top + ((float)height - (float)view->glyphs->cell_height) / 2.0f;
    if (y < (float)top)
        y = (float)top;

    statusbar_fill_state(app, view, &state, dir_buf, sizeof dir_buf, git_buf,
                         sizeof git_buf, dur_buf, sizeof dur_buf, time_buf,
                         sizeof time_buf, cava_buf, sizeof cava_buf,
                         cava_levels, status_buf, sizeof status_buf);
    statusbar_draw_line(app, view, &state, sb->format, y,
                        top, height, STATUSBAR_LEFT, pixel_width, default_fg);
    if (sb->center_format[0])
        statusbar_draw_line(app, view, &state, sb->center_format, y,
                            top, height, STATUSBAR_CENTER, pixel_width, default_fg);
    if (sb->right_format[0])
        statusbar_draw_line(app, view, &state, sb->right_format, y,
                            top, height, STATUSBAR_RIGHT, pixel_width, default_fg);
    SDL_SetRenderClipRect(app->renderer, had_clip ? &old_clip : NULL);
}

void chrome_draw_statusbar(App *app, int pixel_width, int pixel_height,
                           SDL_Color default_fg)
{
    StatusbarView bottom = { &app->statusbar, &app->statusbar_glyphs,
                             &app->statusbar_runtime };
    StatusbarView top = { &app->top_bar, &app->top_bar_glyphs,
                          &app->top_bar_runtime };
    int bottom_height = chrome_statusbar_height(app);
    int top_pad = chrome_padding_top(app);
    int bottom_pad = chrome_padding_bottom(app);

    statusbar_draw_bar(app, &top, top_pad + chrome_header_height(app),
                       chrome_top_bar_height(app), pixel_width, true, default_fg);
    statusbar_draw_bar(app, &bottom, pixel_height - bottom_height - bottom_pad,
                       bottom_height, pixel_width, false, default_fg);
}

static bool resource_usage_update(StatusbarUsage *cached, const ResourceUsage *raw)
{
    StatusbarUsage next = {0};
    if (raw->valid)
        statusbar_usage(&next, raw->used, raw->total, raw->free);
    if (memcmp(cached, &next, sizeof next) == 0)
        return false;
    *cached = next;
    return true;
}

/* Only the worker touches native statistics; this tick requests and consumes
 * snapshots. Directory changes invalidate the old disk value immediately. */
static bool statusbar_resources_tick(App *app, const Statusbar *sb,
                                     StatusbarRuntime *runtime, bool visible)
{
    unsigned flags = 0;
    const char *directory = "";
    const Session *session = app_active_session_const(app);
    ResourceStats result;
    uint64_t now = SDL_GetTicks();
    bool changed;
    bool redraw = false;

    if (visible) {
        if (statusbar_uses_module(sb, STATUSBAR_RAM))
            flags |= RESOURCES_RAM;
        if (statusbar_uses_module(sb, STATUSBAR_CPU))
            flags |= RESOURCES_CPU;
        if (statusbar_uses_module(sb, STATUSBAR_DISK))
            flags |= RESOURCES_DISK;
    }
    if (flags & RESOURCES_DISK) {
        directory = sb->modules[STATUSBAR_DISK].path;
        if (!directory[0]) {
            directory = session ? term_pwd(&session->term) : NULL;
            if (!directory)
                directory = app->resource_startup_directory;
            if (!directory)
                directory = "";
        }
    }
    changed = !runtime->resources_requested || flags != runtime->resource_flags ||
              strcmp(directory, runtime->resource_directory) != 0;
    if (changed) {
        if (!(flags & RESOURCES_RAM))
            memset(&runtime->resource_ram, 0, sizeof runtime->resource_ram);
        if (!(flags & RESOURCES_CPU))
            memset(&runtime->resource_cpu, 0, sizeof runtime->resource_cpu);
        if (!(flags & RESOURCES_DISK) ||
            strcmp(directory, runtime->resource_directory) != 0)
            memset(&runtime->resource_disk, 0, sizeof runtime->resource_disk);
        runtime->resource_flags = flags;
        SDL_strlcpy(runtime->resource_directory, directory,
                     sizeof runtime->resource_directory);
        redraw = true;
    }
    if (flags && !runtime->resources_attempted) {
        runtime->resources_attempted = true;
        if (!resources_init(&runtime->resources))
            fprintf(stderr, "statusbar: resource worker: %s\n", SDL_GetError());
    }
    if (changed || (flags && now - runtime->last_resource_request_ms >= 1000)) {
        resources_request(runtime->resources, flags, directory);
        runtime->last_resource_request_ms = now;
        runtime->resources_requested = true;
    }
    if (resources_poll(runtime->resources, &result)) {
        if (flags & RESOURCES_RAM)
            redraw |= resource_usage_update(&runtime->resource_ram, &result.ram);
        if (flags & RESOURCES_CPU) {
            StatusbarUsage next = {0};
            if (result.cpu_valid)
                statusbar_cpu_usage(&next, result.cpu_percent);
            if (memcmp(&runtime->resource_cpu, &next, sizeof next) != 0) {
                runtime->resource_cpu = next;
                redraw = true;
            }
        }
        if ((flags & RESOURCES_DISK) && strcmp(result.directory, directory) == 0)
            redraw |= resource_usage_update(&runtime->resource_disk, &result.disk);
    }
    return redraw;
}

static bool statusbar_copilot_tick(const Statusbar *sb,
                                   StatusbarRuntime *runtime, bool visible)
{
    uint64_t now;
    StatusbarUsage next = { 0 };
    int severity = 0;
    const StatusbarModule *m;

    if (!visible || !statusbar_uses_module(sb, STATUSBAR_COPILOT)) {
        if (runtime->copilot_usage.value[0]) {
            memset(&runtime->copilot_usage, 0, sizeof runtime->copilot_usage);
            runtime->copilot_severity = 0;
            return true;
        }
        return false;
    }
    now = SDL_GetTicks();
    if (runtime->last_copilot_check_ms != 0 &&
        now - runtime->last_copilot_check_ms < 2000)
        return false;
    runtime->last_copilot_check_ms = now;

    m = &sb->modules[STATUSBAR_COPILOT];
    (void)statusbar_copilot_read_file(m->path, m->warn_percent,
                                      m->critical_percent, &next, &severity);
    if (memcmp(&runtime->copilot_usage, &next, sizeof next) != 0 ||
        runtime->copilot_severity != severity) {
        runtime->copilot_usage = next;
        runtime->copilot_severity = severity;
        return true;
    }
    return false;
}

/* Advance live modules and refresh the clock when their values changed. */
void chrome_statusbar_tick(App *app)
{
    const Session *s = app_active_session_const(app);
    bool bottom = !app->zen_mode && app->settings.statusbar;
    bool top = !app->zen_mode && app->settings.top_bar;
    bool redraw = statusbar_resources_tick(app, &app->statusbar,
                                           &app->statusbar_runtime,
                                           bottom);
    redraw |= statusbar_resources_tick(app, &app->top_bar,
                                       &app->top_bar_runtime,
                                       top);
    redraw |= statusbar_copilot_tick(&app->statusbar, &app->statusbar_runtime,
                                     bottom);
    redraw |= statusbar_copilot_tick(&app->top_bar, &app->top_bar_runtime,
                                     top);
    redraw |= lua_engine_tick_statusbar(app->lua, app,
                                        &app->statusbar, bottom, &app->top_bar, top);
    time_t now;
    struct tm local;
    int second;

    if (s && search_pending(&s->search))
        redraw = true;

    if (bottom || top) {
        if (s && s->term.command_running && app->busy_frame_count > 0) {
            app->busy_frame_index =
                (app->busy_frame_index + 1) % app->busy_frame_count;
            redraw = true;
        }
        /* IP-101: a long $program_status message scrolls; redraw only when
         * it moves (every PROGRAM_STATUS_STEP_MS, never while it holds). */
        if ((bottom && statusbar_uses_module(&app->statusbar, STATUSBAR_PROGRAM_STATUS)) ||
            (top && statusbar_uses_module(&app->top_bar, STATUSBAR_PROGRAM_STATUS))) {
            int offset = program_status_scroll_offset(app, s);

            if (offset != app->program_status_offset) {
                app->program_status_offset = offset;
                redraw = true;
            }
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
                 search_pending(search) ? TR("Searching...") : "0/0");
    search_draw_text(app, status, strlen(status), r.x + pad + 5.0f * button_width,
                     (float)clip.y, fg);
    SDL_SetRenderClipRect(app->renderer, NULL);
}
