/*
 * termica - retained 2D background and overlay rendering for Lua hooks.
 *
 * Strict C23.
 */
#ifndef TERMICA_LUA_RENDER_H
#define TERMICA_LUA_RENDER_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct App App;
typedef struct lua_State lua_State;

enum LuaDrawOp : uint8_t {
    LUA_DRAW_FILL_RECT = 0,
    LUA_DRAW_STROKE_RECT,
    LUA_DRAW_ROUNDED_RECT,
    LUA_DRAW_LINE,
    LUA_DRAW_TEXT,
    LUA_DRAW_IMAGE
};

constexpr int    LUA_RENDER_MAX_CMDS   = 512;
constexpr size_t LUA_RENDER_TEXT_ARENA = 16384;
constexpr int    LUA_RENDER_MAX_IMAGES = 32;

typedef struct LuaDrawCmd {
    enum LuaDrawOp op;
    float          x, y, w, h;
    float          param; /* thickness, corner radius, or image alpha */
    SDL_Color      color;
    SDL_Color      border_color;
    bool           has_border;
    bool           bold;
    bool           italic;
    bool           bar_font;
    uint32_t       text_offset;
    uint32_t       text_length;
} LuaDrawCmd;

typedef struct LuaDrawList {
    LuaDrawCmd cmds[LUA_RENDER_MAX_CMDS];
    int        count;
    char       arena[LUA_RENDER_TEXT_ARENA];
    size_t     arena_used;
    uint32_t   redraw_delay_ms; /* 0 = no animation wakeup requested */
} LuaDrawList;

typedef struct LuaRenderState LuaRenderState;

/* Create/destroy retained render state owned by App. */
[[nodiscard]] LuaRenderState *lua_render_create(void);
void lua_render_free(LuaRenderState *state);

/* Mark cached draw lists dirty so the next frame re-evaluates Lua hooks. */
void lua_render_invalidate(LuaRenderState *state);

/* Release cached GPU textures (call on device reset / reload / shutdown). */
void lua_render_invalidate_textures(LuaRenderState *state);

/* Refresh cached draw lists if state changed or an animation timer fired.
 * Updates app->lua_next_redraw_ms when hooks request future redraws. */
void lua_render_prepare(App *app, int pixel_width, int pixel_height);

/* Replay recorded background / overlay commands to app->renderer. */
void lua_render_draw_background(App *app);
void lua_render_draw_overlay(App *app);

/* Exposed for headless selftest validation of DrawContext recording. */
bool lua_render_push_context(lua_State *L, LuaDrawList *list,
                             int pixel_width, int pixel_height,
                             float display_scale, int grid_left, int grid_top,
                             int grid_width, int grid_height,
                             int cell_width, int cell_height,
                             uint64_t time_ms, bool focused,
                             int active_tab, int tab_count,
                             const char *backdrop, float opacity,
                             void **out_guard);
void lua_render_release_context(void *guard);

#endif /* TERMICA_LUA_RENDER_H */
