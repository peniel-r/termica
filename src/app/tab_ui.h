/*
 * termica - tab and pane UX (IP-202): inline rename, the tab menu, drag
 * reorder, pins, colours and icons, pane moves, rotate, equalize and layout
 * presets. The layout model does the work (layout.h); this is the app side.
 *
 * Strict C23.
 */
#ifndef TERMICA_TAB_UI_H
#define TERMICA_TAB_UI_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#include "keys.h"
#include "layout_presets.h"

typedef struct App App;

typedef enum TabMenuKind : uint8_t {
    TAB_MENU_RENAME = 0,
    TAB_MENU_RESET_NAME,
    TAB_MENU_COLORS,        /* a row of swatches; column 0 = none     */
    TAB_MENU_ICONS,         /* a row of icons; column 0 = none        */
    TAB_MENU_PIN,
    TAB_MENU_DUPLICATE,
    TAB_MENU_MOVE_WORKSPACE,/* arg = workspace index                  */
    TAB_MENU_CLOSE_OTHERS,
    TAB_MENU_CLOSE,
} TabMenuKind;

typedef struct TabMenuRow {
    TabMenuKind kind;
    int         arg;
    char        label[96];
} TabMenuRow;

#define TAB_MENU_ROWS_MAX 32

typedef struct TabUiState {
    /* Inline rename. */
    bool       renaming;
    uint32_t   rename_tab;
    char       rename_text[128];
    size_t     rename_len;
    size_t     rename_cursor;      /* byte offset                          */
    bool       rename_all;         /* all selected: typing replaces it     */
    /* The tab menu, in pixels. */
    bool       menu_open;
    uint32_t   menu_tab;
    float      menu_x, menu_y;
    TabMenuRow rows[TAB_MENU_ROWS_MAX];
    int        row_count;
    int        selected;
    int        column;             /* in the colour or icon row            */
    /* Dragging a tab. */
    bool       pressed;
    bool       dragging;
    uint32_t   drag_tab;
    float      press_x;            /* pixels                               */
    /* A preset waiting for the panes it asked the mux daemon for. */
    uint32_t   pending_tab;
    int        pending_need;
    char       pending_shape[LAYOUT_PRESET_SHAPE_MAX];
    /* Saved presets (layout_presets.toml), loaded on first use. */
    LayoutPresets *presets;
    bool       presets_loaded;
    bool       prompt_save;        /* the palette is asking for a name     */
} TabUiState;

/* Keyboard and text while a rename or the menu is open; true = consumed. */
bool tab_ui_key(App *app, const SDL_KeyboardEvent *event);
bool tab_ui_text(App *app, const char *text);

/* Mouse: true when the event was the tab UI's (the open menu, a press on
 * the tab strip). Coordinates are window coordinates. */
bool tab_ui_mouse_down(App *app, const SDL_MouseButtonEvent *event);
void tab_ui_mouse_motion(App *app, float x, float y);
bool tab_ui_mouse_up(App *app, const SDL_MouseButtonEvent *event);

void tab_ui_draw(App *app);
/* A menu row (column < 0) or one of its swatches, in pixels. */
bool tab_ui_menu_rect(App *app, int row, int column, SDL_FRect *out);

/* The new key actions (rename_tab, tab_menu, pin_tab, ...). */
bool tab_ui_action(App *app, KeyAction action);

/* Tab state, by tab id in any workspace. */
bool tab_ui_rename_begin(App *app, uint32_t tab_id);
bool tab_ui_set_name(App *app, uint32_t tab_id, const char *name);
bool tab_ui_set_color(App *app, uint32_t tab_id, int color);
bool tab_ui_set_icon(App *app, uint32_t tab_id, const char *glyph);
bool tab_ui_menu_open(App *app, uint32_t tab_id, float px, float py);
void tab_ui_menu_close(App *app);

/* Saved presets, for the palette. */
const LayoutPresets *tab_ui_presets(App *app);
bool tab_ui_apply_preset_name(App *app, const char *name);
bool tab_ui_delete_preset(App *app, const char *name);
/* The palette's name prompt for save_layout_preset finished. */
void tab_ui_prompt_done(App *app, const char *text);

/* After the layout changed under us (a mux snapshot). */
void tab_ui_layout_changed(App *app);
void tab_ui_free(App *app);

#endif /* TERMICA_TAB_UI_H */
