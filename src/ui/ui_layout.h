#ifndef TERMICA_UI_LAYOUT_H
#define TERMICA_UI_LAYOUT_H

/* Clay-backed panel layout orchestration for Termica.
 *
 * Keeps Clay types isolated inside ui_layout.c and ui_render.c so public
 * Termica headers remain strict C23 and dependency-free. When zero panels are
 * registered or visible, no Clay arena is allocated and layout collapses to
 * a single branch returning the full terminal viewport.
 */

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct App App;

enum {
    UI_MAX_PANELS = 16,
    UI_MAX_ID_LEN = 64,
    UI_MAX_INTERACTIVE = 512,
};

typedef enum UiDock : uint8_t {
    UI_DOCK_LEFT = 0,
    UI_DOCK_RIGHT,
    UI_DOCK_TOP,
    UI_DOCK_BOTTOM,
    UI_DOCK_FLOATING,
} UiDock;

typedef struct UiViewport {
    int  x;
    int  y;
    int  width;
    int  height;
    bool valid;
} UiViewport;

typedef struct UiPanelConfig {
    char   id[UI_MAX_ID_LEN];
    char   title[128];
    UiDock dock;
    float  width;
    float  height;
    float  min_width;
    float  max_width;
    float  min_height;
    float  max_height;
    float  x;
    float  y;
    int    z_index;
    bool   visible;
    bool   focusable;
    bool   resizable;
    bool   glass;
    bool   scrollable;
} UiPanelConfig;

typedef struct UiMetrics {
    uint32_t panel_count;
    uint32_t visible_count;
    size_t   clay_arena_bytes;
    size_t   string_arena_used;
    size_t   string_arena_capacity;
    uint64_t layout_solves;
    uint64_t layout_skips;
} UiMetrics;

/* Forward-declared per-app layout state; allocated/freed via ui_layout_*. */
typedef struct UiLayoutState UiLayoutState;

/* Allocate/free per-App layout state. Does NOT allocate the Clay arena until
 * at least one visible panel is registered (zero-panel fast path). */
UiLayoutState *ui_layout_create(void);
void           ui_layout_destroy(UiLayoutState *state);

/* Register or update a panel descriptor by id. */
bool ui_layout_upsert_panel(UiLayoutState *state, const UiPanelConfig *cfg);
bool ui_layout_remove_panel(UiLayoutState *state, const char *id);
bool ui_layout_set_visible(UiLayoutState *state, const char *id, bool visible);
bool ui_layout_is_visible(const UiLayoutState *state, const char *id);
bool ui_layout_set_size(UiLayoutState *state, const char *id, float width, float height);
bool ui_layout_get_rect(const UiLayoutState *state, const char *id, SDL_FRect *out_rect);
void ui_layout_clear_panels(UiLayoutState *state);

/* Mark layout dirty so the next solve re-runs Lua on_build and Clay. */
void ui_layout_mark_dirty(UiLayoutState *state, const char *panel_id_or_null);

/* Focus management for keyboard routing between panes and panels. */
bool        ui_layout_focus_panel(UiLayoutState *state, const char *id);
const char *ui_layout_focused_panel(const UiLayoutState *state);
bool        ui_layout_has_visible_panels(const UiLayoutState *state);

/* Callback invoked during ui_layout_solve for each visible panel so Lua (or C
 * tests) can emit UI nodes into the active Clay tree. Returns true if the
 * panel emitted custom nodes; false emits a default title shell. */
typedef bool (*UiPanelBuildFn)(App *app, UiLayoutState *state,
                               const UiPanelConfig *panel, void *user_data);
void ui_layout_set_build_callback(UiLayoutState *state, UiPanelBuildFn fn, void *user_data);

/* Event callback for pointer click/scroll/key events captured by a panel. */
typedef struct UiEvent {
    const char *panel_id;
    const char *element_id;
    const char *type; /* "click", "scroll", "key", "focus", "blur" */
    int         button;
    int         clicks;
    float       x;
    float       y;
    float       wheel_x;
    float       wheel_y;
    uint32_t    key;
    uint16_t    mods;
} UiEvent;
typedef bool (*UiEventFn)(App *app, const UiEvent *ev, void *user_data);
void ui_layout_set_event_callback(UiLayoutState *state, UiEventFn fn, void *user_data);

/* Solve Stage-1 layout inside [padding..pixel_width-padding] x
 * [top..pixel_height-bottom_h] when a status bar is visible, or
 * [top..pixel_height-padding] otherwise. Outputs the remaining terminal
 * viewport. When zero panels are visible, returns the full area without
 * allocating Clay. */
UiViewport ui_layout_solve(App *app, UiLayoutState *state,
                           int pixel_width, int pixel_height,
                           int padding, int top, int bottom_h,
                           int cell_w, int cell_h, float display_scale,
                           float status_cell_w, float status_cell_h);

/* Same as ui_layout_solve with independent left/right horizontal insets and
 * an explicit bottom inset (used when window.padding is configured). */
UiViewport ui_layout_solve_insets(App *app, UiLayoutState *state,
                                  int pixel_width, int pixel_height,
                                  int pad_left, int pad_right,
                                  int top, int bottom,
                                  int cell_w, int cell_h, float display_scale,
                                  float status_cell_w, float status_cell_h);

/* Consume pending PTY refit request generated by sash resizing (throttled to
 * ~16 ms during active drags, always true on drag end). */
bool ui_layout_consume_pending_pty_refit(UiLayoutState *state);

/* Mouse/wheel/keyboard hit-testing & routing. Returns true if the event was
 * consumed by a Clay panel/sash and must not fall through to the terminal. */
bool ui_layout_handle_mouse_button(App *app, UiLayoutState *state,
                                   float x, float y, bool down,
                                   int button, int clicks, uint16_t mods);
bool ui_layout_handle_mouse_motion(App *app, UiLayoutState *state,
                                   float x, float y, bool left_down,
                                   bool *out_need_refit);
bool ui_layout_handle_mouse_wheel(App *app, UiLayoutState *state,
                                  float x, float y, float dx, float dy);
bool ui_layout_handle_key_down(App *app, UiLayoutState *state,
                               uint32_t sdl_key, uint16_t sdl_mods);

/* Query active cursor override (e.g. EW/NS resize cursor while hovering sash). */
SDL_SystemCursor ui_layout_cursor(const UiLayoutState *state, bool *out_override);

/* Introspection for Lua diagnostics and tests. */
UiMetrics ui_layout_metrics(const UiLayoutState *state);

#endif /* TERMICA_UI_LAYOUT_H */
