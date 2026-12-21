/*
 * termica - window chrome: layout geometry, title bar, scrollbar and status bar.
 */
#ifndef TERMICA_CHROME_H
#define TERMICA_CHROME_H

#include "app.h"

/* Shared chrome colours. The panel background also serves as the terminal's
 * default background, so inverse video and the cursor stay consistent. */
extern const SDL_Color CHROME_PANEL_BG;
extern const SDL_Color CHROME_PANEL_BORDER;
extern const SDL_Color CHROME_STATUS_TEXT;
extern const SDL_Color CHROME_TITLE_TEXT;

/* Small drawing helper shared by chrome and grid rendering. */
void chrome_fill_rect(SDL_Renderer *renderer, float x, float y, float width,
                      float height, SDL_Color color);

/* Frame preset geometry helpers. */
bool chrome_custom_frame(const App *app);
int chrome_corner_radius(const App *app);
int chrome_padding(const App *app);
int chrome_padding_left(const App *app);
int chrome_padding_right(const App *app);
int chrome_padding_top(const App *app);
int chrome_padding_bottom(const App *app);
int chrome_title_bar_height(const App *app);
int chrome_top(const App *app);
int chrome_statusbar_height(const App *app);
int chrome_top_bar_height(const App *app);
int chrome_statusbar_bottom_height(const App *app);
SDL_Color chrome_panel_fill_color(const App *app);

/* The scrollback bar. It lives in the right margin, outside the cell grid,
 * so it is app chrome even when a program has asked for the pointer. */
typedef struct ScrollBar {
    bool     visible;
    float    x;
    float    width;
    float    track_top;
    float    track_height;
    float    thumb_top;
    float    thumb_height;
    uint64_t first_row;    /* the row currently at the top of the viewport */
    uint64_t page_rows;    /* rows in the viewport                         */
    uint64_t scrollable;   /* total - page                                 */
} ScrollBar;

void chrome_scrollbar_geometry(App *app, ScrollBar *bar);
uint64_t chrome_scrollbar_row_at(const ScrollBar *bar, float y);
bool chrome_scrollbar_hit(const ScrollBar *bar, float x, float y,
                          float window_width);
bool chrome_scrollbar_press(App *app, const ScrollBar *bar, float y);
void chrome_draw_scrollbar(App *app);

/* Custom title/tab hit tests take SDL window coordinates; rendering uses pixels. */
bool chrome_tab_strip_visible(const App *app);
void chrome_sync_tab_hit_region(const App *app);
void chrome_tab_label(const Session *s, int index, char *out, size_t capacity);
bool chrome_tab_hit(const App *app, float x, float y, int *out_tab,
                    bool *out_close, bool *out_new);
void chrome_update_tab_hover(App *app, float x, float y);
/* IP-202: window coordinates to the pixels the strip is laid out in. */
void chrome_pointer_to_pixels(const App *app, float *x, float *y);
/* A tab's rectangle in pixels; false without a tab strip. */
bool chrome_tab_rect(const App *app, int index, SDL_FRect *out);
/* The tab position a drag at `px` (pixels) lands on. */
int chrome_tab_drop_index(const App *app, float px);
/* The text the strip shows for a tab: its name, format-tab-title, a pane's
 * name, or the shell's title or folder. */
void chrome_tab_title(App *app, int index, char *out, size_t cap);
bool chrome_title_button_at(const App *app, float x, float y, int *index);
void chrome_title_button_action(App *app, int index);
void chrome_update_title_hover(App *app, float x, float y);
void chrome_draw_title_bar(App *app, int pixel_width, int pixel_height);

/* Search bar hit codes are also used by keyboard routing. */
enum {
    CHROME_SEARCH_NONE = 0, CHROME_SEARCH_TEXT, CHROME_SEARCH_CASE,
    CHROME_SEARCH_REGEX, CHROME_SEARCH_PREV, CHROME_SEARCH_NEXT,
    CHROME_SEARCH_CLOSE
};
int chrome_search_hit(const App *app, float x, float y);
void chrome_draw_search(App *app);

/* Shared timer and rendering for the fixed top and bottom bars. */
void chrome_statusbar_tick(App *app);
void chrome_bar_images_invalidate(StatusbarRuntime *runtime);
void chrome_statusbar_images_invalidate(App *app);
void chrome_draw_statusbar(App *app, int pixel_width, int pixel_height,
                           SDL_Color default_fg);

/* Shared pixmap (WIC/BMP) and SVG image loader for bars and Lua render hooks. */
SDL_Texture *chrome_load_image_texture(SDL_Renderer *renderer,
                                       const char *raw_path,
                                       const char *base_config_file,
                                       int target_w, int target_h,
                                       SDL_Color default_fg,
                                       int *out_w, int *out_h);

/* Convenience wrapper resolving relative paths next to termica.lua and using
 * the active theme foreground colour for SVG currentColor. */
SDL_Texture *chrome_load_config_image(const App *app,
                                      const char *raw_path,
                                      int target_w, int target_h,
                                      int *out_w, int *out_h);

#endif /* TERMICA_CHROME_H */
