#ifndef TERMICA_UI_INTERNAL_H
#define TERMICA_UI_INTERNAL_H

/* Internal bridge between ui_layout.c, ui_render.c, and lua_ui.c.
 * Note: clay.h is ONLY included when TERMICA_UI_NEEDS_CLAY is defined before
 * including this header, keeping Lua/app translation units free of Clay macros.
 */

#include "ui_layout.h"

#ifdef TERMICA_UI_NEEDS_CLAY
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
#include "clay.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#endif

typedef enum UiDir : uint8_t {
    UI_DIR_ROW = 0,
    UI_DIR_COLUMN,
} UiDir;

typedef enum UiSizeKind : uint8_t {
    UI_SIZE_FIT = 0,
    UI_SIZE_GROW,
    UI_SIZE_FIXED,
    UI_SIZE_PERCENT,
} UiSizeKind;

typedef struct UiAxisSpec {
    UiSizeKind kind;
    float      value;
    float      min_px;
    float      max_px;
} UiAxisSpec;

typedef enum UiAlignX : uint8_t {
    UI_ALIGN_X_LEFT = 0,
    UI_ALIGN_X_CENTER,
    UI_ALIGN_X_RIGHT,
} UiAlignX;

typedef enum UiAlignY : uint8_t {
    UI_ALIGN_Y_TOP = 0,
    UI_ALIGN_Y_CENTER,
    UI_ALIGN_Y_BOTTOM,
} UiAlignY;

typedef struct UiElementSpec {
    const char *id;
    const char *panel_id;
    UiDir       dir;
    UiAxisSpec  width;
    UiAxisSpec  height;
    uint16_t    pad_left;
    uint16_t    pad_right;
    uint16_t    pad_top;
    uint16_t    pad_bottom;
    uint16_t    gap;
    UiAlignX    align_x;
    UiAlignY    align_y;
    SDL_Color   bg;
    bool        has_bg;
    bool        glass;
    float       corner_radius;
    SDL_Color   border_color;
    uint16_t    border_left;
    uint16_t    border_right;
    uint16_t    border_top;
    uint16_t    border_bottom;
    bool        clip_x;
    bool        clip_y;
    bool        interactive;
    int         z_index;
} UiElementSpec;

typedef struct UiTextSpec {
    SDL_Color color;
    uint16_t  font_id; /* bit0: 0=statusbar, 1=primary; bit1: bold; bit2: italic */
    uint16_t  font_size;
    uint16_t  line_height;
    bool      wrap_words;
    UiAlignX  align;
} UiTextSpec;

/* Coordinate frame/refit scheduling with an active layout solve. */
bool ui_layout_is_solving(const UiLayoutState *state);
void ui_layout_request_pty_refit(UiLayoutState *state);
bool ui_layout_has_pending_pty_refit(const UiLayoutState *state);
bool ui_layout_needs_frame(const UiLayoutState *state);

/* Safe Clay element stack operations used by lua_ui.c during on_build.
 * Strings passed in are copied into UiLayoutState's bump arena so Lua strings
 * are never retained as raw pointers past pcall/layout (ADR-026). */
int  ui_builder_depth(const UiLayoutState *state);
bool ui_builder_open(UiLayoutState *state, const UiElementSpec *spec);
void ui_builder_close(UiLayoutState *state);
void ui_builder_unwind_to(UiLayoutState *state, int target_depth);
bool ui_builder_text(UiLayoutState *state, const char *utf8, size_t len,
                     const UiTextSpec *spec);

/* Read back Clay's current scroll offset/content dimensions for a scroll id. */
bool ui_layout_get_scroll(const UiLayoutState *state, const char *element_id,
                          float *out_x, float *out_y,
                          float *out_content_w, float *out_content_h,
                          float *out_view_w, float *out_view_h);
bool ui_layout_set_scroll(UiLayoutState *state, const char *element_id,
                          float x, float y);

#ifdef TERMICA_UI_NEEDS_CLAY
typedef struct UiSurfaceTag {
    uint32_t magic; /* 0x54554953 ('TUIS') */
    bool     glass;
} UiSurfaceTag;

/* Render commands exposed ONLY to ui_render.c. Returns empty array if zero
 * panels are active. */
Clay_RenderCommandArray ui_layout_render_commands(const UiLayoutState *state);
#endif

#endif /* TERMICA_UI_INTERNAL_H */
