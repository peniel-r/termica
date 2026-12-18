/*
 * termica - retained 2D background and overlay rendering for Lua hooks.
 *
 * Strict C23.
 */

#include "lua_render.h"

#include "app.h"
#include "chrome.h"
#include "colors.h"
#include "glyph.h"
#include "lua_engine.h"
#include "settings.h"
#include "toast.h"
#include "i18n.h"

#include <lauxlib.h>
#include <lua.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LUA_DRAW_CTX_MT "termica.DrawContext"

typedef struct LuaImageSlot {
    char         path[512];
    SDL_Texture *texture;
    int          w;
    int          h;
    int          target_w;
    int          target_h;
    bool         attempted;
} LuaImageSlot;

typedef struct LuaRenderKey {
    int        width;
    int        height;
    float      scale;
    int        active_session;
    int        session_count;
    bool       focused;
    float      opacity;
    int        backdrop;
    LuaEngine *lua;
} LuaRenderKey;

struct LuaRenderState {
    LuaDrawList   bg_list;
    LuaDrawList   overlay_list;
    LuaRenderKey  last_key;
    bool          has_key;
    bool          dirty;
    uint64_t      next_redraw_ms;
    LuaImageSlot  images[LUA_RENDER_MAX_IMAGES];
    SDL_Renderer *renderer;
};

typedef struct LuaDrawContext {
    LuaDrawList *list;
    bool         alive;
    int          width;
    int          height;
    float        scale;
    int          grid_left;
    int          grid_top;
    int          grid_width;
    int          grid_height;
    int          cell_width;
    int          cell_height;
    uint64_t     time_ms;
    uint64_t     idle_ms;
    uint64_t     grid_idle_ms;
    uint64_t     input_idle_ms;
    bool         focused;
    bool         zen_mode;
    int          active_tab;
    int          tab_count;
    const char  *backdrop;
    float        opacity;
} LuaDrawContext;

/* ------------------------------------------------------------------------- */
/* Color and DrawContext helpers                                             */
/* ------------------------------------------------------------------------- */

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_lua_color(lua_State *L, int idx, SDL_Color *out)
{
    int type = lua_type(L, idx);

    if (type == LUA_TSTRING) {
        size_t len = 0;
        const char *s = lua_tolstring(L, idx, &len);
        if (!s) return false;
        if (s[0] == '#') {
            s++;
            len--;
        }
        if (len == 6) {
            ColorRgb rgb = {};
            if (!colors_parse_hex(s, &rgb))
                return false;
            *out = (SDL_Color){ rgb.r, rgb.g, rgb.b, 255 };
            return true;
        }
        if (len == 8) {
            int v[8];
            for (int i = 0; i < 8; i++) {
                v[i] = hex_nibble(s[i]);
                if (v[i] < 0)
                    return false;
            }
            out->r = (Uint8)((v[0] << 4) | v[1]);
            out->g = (Uint8)((v[2] << 4) | v[3]);
            out->b = (Uint8)((v[4] << 4) | v[5]);
            out->a = (Uint8)((v[6] << 4) | v[7]);
            return true;
        }
        return false;
    }

    if (type == LUA_TTABLE) {
        double vals[4] = { 0.0, 0.0, 0.0, 255.0 };
        for (int i = 1; i <= 4; i++) {
            lua_rawgeti(L, idx, i);
            if (lua_isnil(L, -1)) {
                lua_pop(L, 1);
                if (i <= 3)
                    return false;
                break;
            }
            if (lua_type(L, -1) != LUA_TNUMBER) {
                lua_pop(L, 1);
                return false;
            }
            vals[i - 1] = lua_tonumber(L, -1);
            lua_pop(L, 1);
            if (!isfinite(vals[i - 1]) || vals[i - 1] < 0.0 ||
                vals[i - 1] > 255.0)
                return false;
        }
        out->r = (Uint8)(vals[0] + 0.5);
        out->g = (Uint8)(vals[1] + 0.5);
        out->b = (Uint8)(vals[2] + 0.5);
        out->a = (Uint8)(vals[3] + 0.5);
        return true;
    }

    return false;
}

static SDL_Color check_lua_color(lua_State *L, int idx)
{
    SDL_Color c = {};
    if (!parse_lua_color(L, idx, &c))
        luaL_error(L, "expected '#RRGGBB', '#RRGGBBAA', or {r, g, b [, a]}");
    return c;
}

static float check_finite_float(lua_State *L, int idx)
{
    double v = luaL_checknumber(L, idx);
    if (!isfinite(v))
        luaL_error(L, "expected finite number");
    return (float)v;
}

static LuaDrawContext *check_ctx(lua_State *L, int idx)
{
    LuaDrawContext *ctx = (LuaDrawContext *)luaL_checkudata(L, idx, LUA_DRAW_CTX_MT);
    if (!ctx->alive || !ctx->list)
        luaL_error(L, "draw context is no longer valid");
    return ctx;
}

static void draw_list_reset(LuaDrawList *list)
{
    /* Commands are initialized when appended; strings are written before
     * publication. No command or arena bytes are live after this reset. */
    list->count = 0;
    list->arena_used = 0;
    list->redraw_delay_ms = 0;
}

static bool arena_append(LuaDrawList *list, const char *str, size_t len,
                         uint32_t *out_offset, uint32_t *out_length)
{
    if (len >= sizeof list->arena - list->arena_used)
        return false;
    *out_offset = (uint32_t)list->arena_used;
    *out_length = (uint32_t)len;
    memcpy(list->arena + list->arena_used, str, len);
    list->arena[list->arena_used + len] = '\0';
    list->arena_used += len + 1;
    return true;
}

static int l_ctx_fill_rect(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    float x = check_finite_float(L, 2);
    float y = check_finite_float(L, 3);
    float w = check_finite_float(L, 4);
    float h = check_finite_float(L, 5);
    SDL_Color color = check_lua_color(L, 6);

    if (w <= 0.0f || h <= 0.0f || ctx->list->count >= LUA_RENDER_MAX_CMDS)
        return 0;
    ctx->list->cmds[ctx->list->count++] = (LuaDrawCmd){
        .op    = LUA_DRAW_FILL_RECT,
        .x     = x,
        .y     = y,
        .w     = w,
        .h     = h,
        .color = color,
    };
    return 0;
}

static int l_ctx_stroke_rect(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    float x = check_finite_float(L, 2);
    float y = check_finite_float(L, 3);
    float w = check_finite_float(L, 4);
    float h = check_finite_float(L, 5);
    SDL_Color color = check_lua_color(L, 6);
    float thickness = lua_isnoneornil(L, 7) ? 1.0f : check_finite_float(L, 7);

    if (thickness < 0.5f) thickness = 0.5f;
    if (w <= 0.0f || h <= 0.0f || ctx->list->count >= LUA_RENDER_MAX_CMDS)
        return 0;
    ctx->list->cmds[ctx->list->count++] = (LuaDrawCmd){
        .op    = LUA_DRAW_STROKE_RECT,
        .x     = x,
        .y     = y,
        .w     = w,
        .h     = h,
        .param = thickness,
        .color = color,
    };
    return 0;
}

static int l_ctx_rounded_rect(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    float x = check_finite_float(L, 2);
    float y = check_finite_float(L, 3);
    float w = check_finite_float(L, 4);
    float h = check_finite_float(L, 5);
    float radius = check_finite_float(L, 6);
    SDL_Color fill = check_lua_color(L, 7);
    SDL_Color border = {};
    bool has_border = false;

    if (!lua_isnoneornil(L, 8)) {
        border = check_lua_color(L, 8);
        has_border = true;
    }
    if (radius < 0.0f) radius = 0.0f;
    if (w <= 0.0f || h <= 0.0f || ctx->list->count >= LUA_RENDER_MAX_CMDS)
        return 0;
    ctx->list->cmds[ctx->list->count++] = (LuaDrawCmd){
        .op           = LUA_DRAW_ROUNDED_RECT,
        .x            = x,
        .y            = y,
        .w            = w,
        .h            = h,
        .param        = radius,
        .color        = fill,
        .border_color = border,
        .has_border   = has_border,
    };
    return 0;
}

static int l_ctx_line(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    float x1 = check_finite_float(L, 2);
    float y1 = check_finite_float(L, 3);
    float x2 = check_finite_float(L, 4);
    float y2 = check_finite_float(L, 5);
    SDL_Color color = check_lua_color(L, 6);

    if (ctx->list->count >= LUA_RENDER_MAX_CMDS)
        return 0;
    ctx->list->cmds[ctx->list->count++] = (LuaDrawCmd){
        .op    = LUA_DRAW_LINE,
        .x     = x1,
        .y     = y1,
        .w     = x2,
        .h     = y2,
        .color = color,
    };
    return 0;
}

static int l_ctx_text(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    size_t len = 0;
    const char *str = luaL_checklstring(L, 2, &len);
    float x = check_finite_float(L, 3);
    float y = check_finite_float(L, 4);
    SDL_Color color = check_lua_color(L, 5);
    bool bold = false, italic = false, bar_font = false;

    if (!lua_isnoneornil(L, 6)) {
        luaL_checktype(L, 6, LUA_TTABLE);
        lua_getfield(L, 6, "bold");
        bold = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 6, "italic");
        italic = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 6, "bar_font");
        bar_font = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }

    if (len == 0 || ctx->list->count >= LUA_RENDER_MAX_CMDS)
        return 0;
    uint32_t offset = 0, stored_len = 0;
    if (!arena_append(ctx->list, str, len, &offset, &stored_len))
        return 0;
    ctx->list->cmds[ctx->list->count++] = (LuaDrawCmd){
        .op          = LUA_DRAW_TEXT,
        .x           = x,
        .y           = y,
        .color       = color,
        .bold        = bold,
        .italic      = italic,
        .bar_font    = bar_font,
        .text_offset = offset,
        .text_length = stored_len,
    };
    return 0;
}

static int l_ctx_image(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    size_t len = 0;
    const char *path = luaL_checklstring(L, 2, &len);
    float x = check_finite_float(L, 3);
    float y = check_finite_float(L, 4);
    float w = check_finite_float(L, 5);
    float h = check_finite_float(L, 6);
    float alpha = lua_isnoneornil(L, 7) ? 1.0f : check_finite_float(L, 7);

    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    if (len == 0 || w <= 0.0f || h <= 0.0f ||
        ctx->list->count >= LUA_RENDER_MAX_CMDS)
        return 0;

    uint32_t offset = 0, stored_len = 0;
    if (!arena_append(ctx->list, path, len, &offset, &stored_len))
        return 0;
    ctx->list->cmds[ctx->list->count++] = (LuaDrawCmd){
        .op          = LUA_DRAW_IMAGE,
        .x           = x,
        .y           = y,
        .w           = w,
        .h           = h,
        .param       = alpha,
        .text_offset = offset,
        .text_length = stored_len,
    };
    return 0;
}

static int l_ctx_request_redraw(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    lua_Integer delay = luaL_checkinteger(L, 2);

    if (delay < 16) delay = 16;
    if (delay > 60000) delay = 60000;
    uint32_t d = (uint32_t)delay;
    if (ctx->list->redraw_delay_ms == 0 || d < ctx->list->redraw_delay_ms)
        ctx->list->redraw_delay_ms = d;
    return 0;
}

static int l_ctx_index(lua_State *L)
{
    LuaDrawContext *ctx = check_ctx(L, 1);
    const char *key = luaL_checkstring(L, 2);

    if (strcmp(key, "width") == 0)       { lua_pushinteger(L, ctx->width); return 1; }
    if (strcmp(key, "height") == 0)      { lua_pushinteger(L, ctx->height); return 1; }
    if (strcmp(key, "scale") == 0)       { lua_pushnumber(L, ctx->scale); return 1; }
    if (strcmp(key, "grid_left") == 0)   { lua_pushinteger(L, ctx->grid_left); return 1; }
    if (strcmp(key, "grid_top") == 0)    { lua_pushinteger(L, ctx->grid_top); return 1; }
    if (strcmp(key, "grid_width") == 0)  { lua_pushinteger(L, ctx->grid_width); return 1; }
    if (strcmp(key, "grid_height") == 0) { lua_pushinteger(L, ctx->grid_height); return 1; }
    if (strcmp(key, "cell_width") == 0)  { lua_pushinteger(L, ctx->cell_width); return 1; }
    if (strcmp(key, "cell_height") == 0) { lua_pushinteger(L, ctx->cell_height); return 1; }
    if (strcmp(key, "time_ms") == 0)     { lua_pushinteger(L, (lua_Integer)ctx->time_ms); return 1; }
    if (strcmp(key, "idle_ms") == 0)     { lua_pushinteger(L, (lua_Integer)ctx->idle_ms); return 1; }
    if (strcmp(key, "grid_idle_ms") == 0) { lua_pushinteger(L, (lua_Integer)ctx->grid_idle_ms); return 1; }
    if (strcmp(key, "input_idle_ms") == 0) { lua_pushinteger(L, (lua_Integer)ctx->input_idle_ms); return 1; }
    if (strcmp(key, "focused") == 0)     { lua_pushboolean(L, ctx->focused); return 1; }
    if (strcmp(key, "zen_mode") == 0)    { lua_pushboolean(L, ctx->zen_mode); return 1; }
    if (strcmp(key, "active_tab") == 0)  { lua_pushinteger(L, ctx->active_tab); return 1; }
    if (strcmp(key, "tab_count") == 0)   { lua_pushinteger(L, ctx->tab_count); return 1; }
    if (strcmp(key, "backdrop") == 0)    { lua_pushstring(L, ctx->backdrop ? ctx->backdrop : "panel"); return 1; }
    if (strcmp(key, "opacity") == 0)     { lua_pushnumber(L, ctx->opacity); return 1; }

    /* Fall back to method table stored in metatable's __methods. */
    luaL_getmetatable(L, LUA_DRAW_CTX_MT);
    lua_getfield(L, -1, "__methods");
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    return 1;
}

static void ensure_draw_context_metatable(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "fill_rect",      l_ctx_fill_rect },
        { "stroke_rect",    l_ctx_stroke_rect },
        { "rounded_rect",   l_ctx_rounded_rect },
        { "line",           l_ctx_line },
        { "text",           l_ctx_text },
        { "image",          l_ctx_image },
        { "request_redraw", l_ctx_request_redraw },
        { nullptr, nullptr }
    };

    if (luaL_newmetatable(L, LUA_DRAW_CTX_MT)) {
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__methods");
        lua_pushcfunction(L, l_ctx_index);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
}

bool lua_render_push_context(lua_State *L, LuaDrawList *list,
                             int pixel_width, int pixel_height,
                             float display_scale, int grid_left, int grid_top,
                             int grid_width, int grid_height,
                             int cell_width, int cell_height,
                             uint64_t time_ms, bool focused,
                             int active_tab, int tab_count,
                             const char *backdrop, float opacity,
                             void **out_guard)
{
    if (!L || !list)
        return false;
    draw_list_reset(list);
    ensure_draw_context_metatable(L);
    LuaDrawContext *ctx = (LuaDrawContext *)lua_newuserdatauv(L, sizeof *ctx, 0);
    *ctx = (LuaDrawContext){
        .list        = list,
        .alive       = true,
        .width       = pixel_width,
        .height      = pixel_height,
        .scale       = display_scale,
        .grid_left   = grid_left,
        .grid_top    = grid_top,
        .grid_width  = grid_width,
        .grid_height = grid_height,
        .cell_width  = cell_width,
        .cell_height = cell_height,
        .time_ms     = time_ms,
        .focused     = focused,
        .active_tab  = active_tab,
        .tab_count   = tab_count,
        .backdrop    = backdrop,
        .opacity     = opacity,
    };
    luaL_setmetatable(L, LUA_DRAW_CTX_MT);
    if (out_guard)
        *out_guard = ctx;
    return true;
}

void lua_render_release_context(void *guard)
{
    LuaDrawContext *ctx = (LuaDrawContext *)guard;
    if (ctx) {
        ctx->alive = false;
        ctx->list = nullptr;
    }
}

/* ------------------------------------------------------------------------- */
/* State management and hook evaluation                                      */
/* ------------------------------------------------------------------------- */

LuaRenderState *lua_render_create(void)
{
    LuaRenderState *state = calloc(1, sizeof *state);
    if (state)
        state->dirty = true;
    return state;
}

void lua_render_invalidate_textures(LuaRenderState *state)
{
    if (!state)
        return;
    for (int i = 0; i < LUA_RENDER_MAX_IMAGES; i++) {
        if (state->images[i].texture)
            SDL_DestroyTexture(state->images[i].texture);
        state->images[i] = (LuaImageSlot){};
    }
    state->dirty = true;
}

void lua_render_free(LuaRenderState *state)
{
    if (!state)
        return;
    lua_render_invalidate_textures(state);
    free(state);
}

void lua_render_invalidate(LuaRenderState *state)
{
    if (state)
        state->dirty = true;
}

typedef struct HookContextArgs {
    App         *app;
    LuaDrawList *list;
    int          pixel_width;
    int          pixel_height;
    uint64_t     now_ms;
    bool         focused;
    void        *guard;
} HookContextArgs;

static void push_render_ctx_cb(lua_State *L, void *userdata)
{
    HookContextArgs *args = (HookContextArgs *)userdata;
    App *app = args->app;
    int grid_w = app->columns * app->glyphs.cell_width;
    int grid_h = app->rows * app->glyphs.cell_height;

    lua_render_push_context(
        L, args->list, args->pixel_width, args->pixel_height,
        app->display_scale, app->grid_left, app->grid_top, grid_w, grid_h,
        app->glyphs.cell_width, app->glyphs.cell_height, args->now_ms,
        args->focused, app_tab_index(app) + 1, app_tab_count(app),
        settings_backdrop_name((int)app->backdrop), app->panel_opacity,
        &args->guard);
    if (args->guard) {
        LuaDrawContext *ctx = (LuaDrawContext *)args->guard;
        ctx->zen_mode = app->zen_mode;

        uint64_t input_ms = app->last_input_ms;
        uint64_t grid_ms = 0;
        Session *active = app_active_session(app);
        if (active)
            grid_ms = active->term.grid_change_ms;

        uint64_t idle_anchor = input_ms;
        if (grid_ms > idle_anchor)
            idle_anchor = grid_ms;

        ctx->input_idle_ms = input_ms && args->now_ms >= input_ms
            ? args->now_ms - input_ms : 0;
        ctx->grid_idle_ms = grid_ms && args->now_ms >= grid_ms
            ? args->now_ms - grid_ms : 0;
        ctx->idle_ms = idle_anchor && args->now_ms >= idle_anchor
            ? args->now_ms - idle_anchor : 0;
    }
}

static void run_render_hook(App *app, enum LuaHookKind kind,
                            LuaDrawList *list, int pixel_width,
                            int pixel_height, uint64_t now_ms, bool focused)
{
    char err[256] = "";
    HookContextArgs args = {
        .app          = app,
        .list         = list,
        .pixel_width  = pixel_width,
        .pixel_height = pixel_height,
        .now_ms       = now_ms,
        .focused      = focused,
        .guard        = nullptr,
    };

    if (!lua_engine_has_hook(app->lua, kind)) {
        draw_list_reset(list);
        return;
    }

    bool ok = lua_engine_call_hook(app->lua, kind, push_render_ctx_cb, &args,
                                   err, sizeof err);
    lua_render_release_context(args.guard);
    if (!ok) {
        draw_list_reset(list);
        lua_engine_disable_hook(app->lua, kind);
        fprintf(stderr, "lua render hook error: %s\n", err);
        toast_show(TOAST_WARNING, TR("Lua render hook failed; disabled until reload"));
    }
}

void lua_render_prepare(App *app, int pixel_width, int pixel_height)
{
    if (!app)
        return;

    bool has_bg = app->lua && lua_engine_has_hook(app->lua, LUA_HOOK_RENDER_BACKGROUND);
    bool has_fg = app->lua && lua_engine_has_hook(app->lua, LUA_HOOK_RENDER_OVERLAY);
    if (!has_bg && !has_fg) {
        if (app->lua_render) {
            draw_list_reset(&app->lua_render->bg_list);
            draw_list_reset(&app->lua_render->overlay_list);
            app->lua_render->next_redraw_ms = 0;
        }
        app->lua_next_redraw_ms = 0;
        return;
    }

    if (!app->lua_render) {
        app->lua_render = lua_render_create();
        if (!app->lua_render)
            return;
    }

    LuaRenderState *state = app->lua_render;
    if (state->renderer && state->renderer != app->renderer)
        lua_render_invalidate_textures(state);
    state->renderer = app->renderer;

    bool focused = app->window &&
                   app_window_focused(app);
    LuaRenderKey key = {
        .width          = pixel_width,
        .height         = pixel_height,
        .scale          = app->display_scale,
        .active_session = app_tab_index(app),
        .session_count  = app_tab_count(app),
        .focused        = focused,
        .opacity        = app->panel_opacity,
        .backdrop       = (int)app->backdrop,
        .lua            = app->lua,
    };

    uint64_t now = SDL_GetTicks();
    bool key_changed = !state->has_key ||
                       memcmp(&state->last_key, &key, sizeof key) != 0;
    bool anim_due = state->next_redraw_ms > 0 && now >= state->next_redraw_ms;

    if (!state->dirty && !key_changed && !anim_due)
        return;

    run_render_hook(app, LUA_HOOK_RENDER_BACKGROUND, &state->bg_list,
                    pixel_width, pixel_height, now, focused);
    run_render_hook(app, LUA_HOOK_RENDER_OVERLAY, &state->overlay_list,
                    pixel_width, pixel_height, now, focused);

    uint32_t delay = state->bg_list.redraw_delay_ms;
    if (state->overlay_list.redraw_delay_ms > 0 &&
        (delay == 0 || state->overlay_list.redraw_delay_ms < delay))
        delay = state->overlay_list.redraw_delay_ms;

    state->next_redraw_ms = delay > 0 ? (now + delay) : 0;
    app->lua_next_redraw_ms = state->next_redraw_ms;
    state->last_key = key;
    state->has_key = true;
    state->dirty = false;
}

/* ------------------------------------------------------------------------- */
/* Replay primitives                                                         */
/* ------------------------------------------------------------------------- */

static void draw_filled_rounded_rect(SDL_Renderer *renderer, float x, float y,
                                     float w, float h, float r, SDL_Color c)
{
    if (w <= 0.0f || h <= 0.0f || c.a == 0)
        return;
    if (r <= 0.5f) {
        chrome_fill_rect(renderer, x, y, w, h, c);
        return;
    }
    float max_r = (w < h ? w : h) * 0.5f;
    if (r > max_r) r = max_r;

    constexpr int SEGS = 8;
    constexpr int PERIM = 4 * (SEGS + 1);
    SDL_Vertex verts[1 + PERIM];
    int indices[PERIM * 3];
    SDL_FColor fc = {
        (float)c.r / 255.0f, (float)c.g / 255.0f,
        (float)c.b / 255.0f, (float)c.a / 255.0f
    };

    verts[0] = (SDL_Vertex){
        .position = { x + w * 0.5f, y + h * 0.5f },
        .color    = fc,
    };

    const float cx[4] = { x + w - r, x + r, x + r, x + w - r };
    const float cy[4] = { y + h - r, y + h - r, y + r, y + r };
    const float a0[4] = { 0.0f, 1.5707963f, 3.1415927f, 4.7123890f };

    int v = 1;
    for (int corner = 0; corner < 4; corner++) {
        for (int s = 0; s <= SEGS; s++) {
            float ang = a0[corner] + ((float)s / (float)SEGS) * 1.5707963f;
            verts[v++] = (SDL_Vertex){
                .position = { cx[corner] + cosf(ang) * r,
                              cy[corner] + sinf(ang) * r },
                .color    = fc,
            };
        }
    }

    for (int i = 0; i < PERIM; i++) {
        indices[i * 3 + 0] = 0;
        indices[i * 3 + 1] = 1 + i;
        indices[i * 3 + 2] = 1 + ((i + 1) % PERIM);
    }

    SDL_RenderGeometry(renderer, nullptr, verts, 1 + PERIM, indices, PERIM * 3);
}

static void draw_rounded_border(SDL_Renderer *renderer, float x, float y,
                                float w, float h, float r, SDL_Color c)
{
    if (w <= 2.0f || h <= 2.0f || c.a == 0)
        return;
    if (r <= 0.5f) {
        chrome_fill_rect(renderer, x, y, w, 1.0f, c);
        chrome_fill_rect(renderer, x, y + h - 1.0f, w, 1.0f, c);
        chrome_fill_rect(renderer, x, y, 1.0f, h, c);
        chrome_fill_rect(renderer, x + w - 1.0f, y, 1.0f, h, c);
        return;
    }
    float max_r = (w < h ? w : h) * 0.5f;
    if (r > max_r) r = max_r;

    constexpr int SEGS = 8;
    constexpr int PERIM = 4 * (SEGS + 1);
    SDL_FPoint pts[PERIM + 1];
    const float cx[4] = { x + w - r, x + r, x + r, x + w - r };
    const float cy[4] = { y + h - r, y + h - r, y + r, y + r };
    const float a0[4] = { 0.0f, 1.5707963f, 3.1415927f, 4.7123890f };

    int idx = 0;
    for (int corner = 0; corner < 4; corner++) {
        for (int s = 0; s <= SEGS; s++) {
            float ang = a0[corner] + ((float)s / (float)SEGS) * 1.5707963f;
            pts[idx++] = (SDL_FPoint){
                cx[corner] + cosf(ang) * r,
                cy[corner] + sinf(ang) * r
            };
        }
    }
    pts[PERIM] = pts[0];
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
    SDL_RenderLines(renderer, pts, PERIM + 1);
}

static void draw_utf8_text(Glyphs *glyphs, const char *text, float x, float y,
                           bool bold, bool italic, SDL_Color color)
{
    const char *p = text;
    int col = 0;

    if (!glyphs || glyphs->cell_width <= 0)
        return;
    while (*p) {
        char utf8[8];
        char *end;
        Uint32 cp = SDL_StepUTF8(&p, nullptr);
        if (!cp)
            break;
        end = SDL_UCS4ToUTF8(cp, utf8);
        *end = '\0';
        glyphs_draw_text(glyphs, utf8, (size_t)(end - utf8),
                         x + (float)(col * glyphs->cell_width), y,
                         bold, italic, color);
        col++;
    }
}

static SDL_Texture *get_lua_image(App *app, LuaRenderState *state,
                                  const char *path, int target_w, int target_h)
{
    int empty_slot = -1;

    for (int i = 0; i < LUA_RENDER_MAX_IMAGES; i++) {
        LuaImageSlot *slot = &state->images[i];
        if (!slot->attempted && empty_slot < 0)
            empty_slot = i;
        if (slot->attempted && strcmp(slot->path, path) == 0 &&
            slot->target_w == target_w && slot->target_h == target_h)
            return slot->texture;
    }

    int idx = empty_slot >= 0 ? empty_slot : 0;
    LuaImageSlot *slot = &state->images[idx];
    if (slot->texture)
        SDL_DestroyTexture(slot->texture);
    *slot = (LuaImageSlot){};
    SDL_strlcpy(slot->path, path, sizeof slot->path);
    slot->target_w = target_w;
    slot->target_h = target_h;
    slot->attempted = true;

    char cfg_file[512] = "";
    if (!settings_path(cfg_file, sizeof cfg_file))
        cfg_file[0] = '\0';
    SDL_Color fg = {
        app->settings.colors.foreground.r,
        app->settings.colors.foreground.g,
        app->settings.colors.foreground.b,
        255
    };
    slot->texture = chrome_load_image_texture(
        app->renderer, path, cfg_file, target_w, target_h, fg,
        &slot->w, &slot->h);
    return slot->texture;
}

static void replay_draw_list(App *app, LuaRenderState *state,
                             const LuaDrawList *list)
{
    SDL_Renderer *renderer = app->renderer;

    if (!list || list->count <= 0)
        return;

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < list->count; i++) {
        const LuaDrawCmd *cmd = &list->cmds[i];
        switch (cmd->op) {
        case LUA_DRAW_FILL_RECT:
            chrome_fill_rect(renderer, cmd->x, cmd->y, cmd->w, cmd->h,
                             cmd->color);
            break;
        case LUA_DRAW_STROKE_RECT: {
            float t = cmd->param;
            chrome_fill_rect(renderer, cmd->x, cmd->y, cmd->w, t, cmd->color);
            chrome_fill_rect(renderer, cmd->x, cmd->y + cmd->h - t, cmd->w, t,
                             cmd->color);
            chrome_fill_rect(renderer, cmd->x, cmd->y, t, cmd->h, cmd->color);
            chrome_fill_rect(renderer, cmd->x + cmd->w - t, cmd->y, t, cmd->h,
                             cmd->color);
            break;
        }
        case LUA_DRAW_ROUNDED_RECT:
            draw_filled_rounded_rect(renderer, cmd->x, cmd->y, cmd->w, cmd->h,
                                     cmd->param, cmd->color);
            if (cmd->has_border)
                draw_rounded_border(renderer, cmd->x, cmd->y, cmd->w, cmd->h,
                                    cmd->param, cmd->border_color);
            break;
        case LUA_DRAW_LINE:
            SDL_SetRenderDrawColor(renderer, cmd->color.r, cmd->color.g,
                                   cmd->color.b, cmd->color.a);
            SDL_RenderLine(renderer, cmd->x, cmd->y, cmd->w, cmd->h);
            break;
        case LUA_DRAW_TEXT: {
            const char *str = list->arena + cmd->text_offset;
            Glyphs *glyphs = cmd->bar_font ? &app->statusbar_glyphs
                                           : &app->glyphs;
            draw_utf8_text(glyphs, str, cmd->x, cmd->y, cmd->bold,
                           cmd->italic, cmd->color);
            break;
        }
        case LUA_DRAW_IMAGE: {
            const char *path = list->arena + cmd->text_offset;
            SDL_Texture *tex = get_lua_image(app, state, path,
                                             (int)(cmd->w + 0.5f),
                                             (int)(cmd->h + 0.5f));
            if (tex) {
                SDL_FRect dst = { cmd->x, cmd->y, cmd->w, cmd->h };
                SDL_SetTextureAlphaModFloat(tex, cmd->param);
                SDL_RenderTexture(renderer, tex, nullptr, &dst);
                SDL_SetTextureAlphaModFloat(tex, 1.0f);
            }
            break;
        }
        }
    }
}

void lua_render_draw_background(App *app)
{
    if (app && app->lua_render)
        replay_draw_list(app, app->lua_render, &app->lua_render->bg_list);
}

void lua_render_draw_overlay(App *app)
{
    if (app && app->lua_render)
        replay_draw_list(app, app->lua_render, &app->lua_render->overlay_list);
}
