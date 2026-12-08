/*
 * termica - embedded Lua 5.4 runtime for termica.lua configuration, key
 * callbacks, tab-title formatting, and render hooks.
 *
 * Strict C23.
 */

#include "lua_engine.h"

#include "app.h"
#include "chrome.h"
#include "colors.h"
#include "keys.h"
#include "lua_render.h"
#include "session.h"
#include "settings.h"
#include "toast.h"
#include "ui_settings.h"
#include "window.h"

#include <SDL3/SDL.h>
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include <math.h>
#include <stdckdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const unsigned char TERMICA_INIT_LUA[] = {
#embed "../assets/lua/termica_init.lua"
};

#define LUA_WINDOW_MT "termica.Window"
#define LUA_PANE_MT   "termica.Pane"

typedef struct LuaAllocState {
    LuaEngine *owner;
    size_t     used;
    size_t     limit;
} LuaAllocState;

struct LuaEngine {
    lua_State    *L;
    LuaAllocState alloc;
    char          config_dir[512];
    uint64_t      deadline_ns;
    bool          timed_out;
    bool          reload_requested;

    int           hook_refs[LUA_HOOK_COUNT];
    bool          hook_disabled[LUA_HOOK_COUNT];

    char          watched_paths[LUA_MAX_WATCHED_FILES][512];
    const char   *watched_ptrs[LUA_MAX_WATCHED_FILES];
    int           watched_count;
};

typedef struct LuaWindowProxy {
    App       *app;
    LuaEngine *engine;
    bool       alive;
} LuaWindowProxy;

typedef struct LuaPaneProxy {
    App     *app;
    Session *session;
    bool     alive;
} LuaPaneProxy;

static void set_error(char *error, size_t cap, const char *msg)
{
    if (error && cap > 0)
        snprintf(error, cap, "%s", msg ? msg : "unknown Lua error");
}

static void *lua_capped_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    LuaAllocState *state = (LuaAllocState *)ud;

    if (!ptr)
        osize = 0;

    if (nsize == 0) {
        state->used = (state->used >= osize) ? (state->used - osize) : 0;
        free(ptr);
        return nullptr;
    }

    if (nsize > osize) {
        size_t delta = nsize - osize;
        size_t next = 0;
        if (ckd_add(&next, state->used, delta) || next > state->limit)
            return nullptr;
    }

    void *np = realloc(ptr, nsize);
    if (!np)
        return nullptr;

    if (nsize >= osize)
        state->used += (nsize - osize);
    else
        state->used -= (osize - nsize);
    return np;
}

static LuaEngine *engine_from_lua(lua_State *L)
{
    void *ud = nullptr;
    lua_getallocf(L, &ud);
    LuaAllocState *alloc = (LuaAllocState *)ud;
    return alloc ? alloc->owner : nullptr;
}

static void lua_watchdog_hook(lua_State *L, [[maybe_unused]] lua_Debug *ar)
{
    LuaEngine *engine = engine_from_lua(L);
    if (engine && engine->deadline_ns > 0 &&
        SDL_GetTicksNS() >= engine->deadline_ns) {
        engine->timed_out = true;
        luaL_error(L, "Lua execution budget exceeded");
    }
}

static void begin_budget(LuaEngine *engine, uint64_t budget_ns)
{
    engine->timed_out = false;
    engine->deadline_ns = SDL_GetTicksNS() + budget_ns;
    lua_sethook(engine->L, lua_watchdog_hook, LUA_MASKCOUNT, 10000);
}

static void end_budget(LuaEngine *engine)
{
    lua_sethook(engine->L, nullptr, 0, 0);
    engine->deadline_ns = 0;
}

static bool is_absolute_path(const char *path)
{
    if (!path || !path[0])
        return false;
    if (path[0] == '/' || path[0] == '\\')
        return true;
    return ((path[0] >= 'a' && path[0] <= 'z') ||
            (path[0] >= 'A' && path[0] <= 'Z')) &&
           path[1] == ':';
}

static void normalize_path_separators(char *path)
{
#ifdef _WIN32
    for (size_t i = 0; path[i]; i++) {
        if (path[i] == '\\')
            path[i] = '/';
    }
#else
    (void)path;
#endif
}

static void track_watched_path(LuaEngine *engine, const char *raw)
{
    char resolved[512];

    if (!engine || !raw || !raw[0])
        return;
    if (engine->watched_count >= LUA_MAX_WATCHED_FILES)
        return;

    if (!is_absolute_path(raw) && engine->config_dir[0]) {
        if (snprintf(resolved, sizeof resolved, "%s/%s",
                     engine->config_dir, raw) >= (int)sizeof resolved)
            return;
    } else {
        if (snprintf(resolved, sizeof resolved, "%s", raw) >=
            (int)sizeof resolved)
            return;
    }
    normalize_path_separators(resolved);

    for (int i = 0; i < engine->watched_count; i++) {
#ifdef _WIN32
        if (SDL_strcasecmp(engine->watched_paths[i], resolved) == 0)
            return;
#else
        if (strcmp(engine->watched_paths[i], resolved) == 0)
            return;
#endif
    }

    int slot = engine->watched_count++;
    SDL_strlcpy(engine->watched_paths[slot], resolved,
                sizeof engine->watched_paths[slot]);
    engine->watched_ptrs[slot] = engine->watched_paths[slot];
}

static bool parse_hook_name(const char *name, enum LuaHookKind *out)
{
    if (!name || !out)
        return false;
    if (strcmp(name, "render-background") == 0) {
        *out = LUA_HOOK_RENDER_BACKGROUND;
        return true;
    }
    if (strcmp(name, "render-overlay") == 0) {
        *out = LUA_HOOK_RENDER_OVERLAY;
        return true;
    }
    if (strcmp(name, "format-tab-title") == 0) {
        *out = LUA_HOOK_FORMAT_TAB_TITLE;
        return true;
    }
    if (strcmp(name, "config-reloaded") == 0) {
        *out = LUA_HOOK_CONFIG_RELOADED;
        return true;
    }
    if (strcmp(name, "window-config-changed") == 0) {
        *out = LUA_HOOK_WINDOW_CONFIG_CHANGED;
        return true;
    }
    if (strcmp(name, "user-var-changed") == 0) {
        *out = LUA_HOOK_USER_VAR_CHANGED;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Built-in `termica` module functions                                       */
/* ------------------------------------------------------------------------- */

static int l_termica_on(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *event = luaL_checkstring(L, 1);
    enum LuaHookKind kind;

    if (!parse_hook_name(event, &kind))
        return luaL_error(L, "unknown termica event '%s'", event);

    if (lua_isnoneornil(L, 2)) {
        if (engine->hook_refs[kind] != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, engine->hook_refs[kind]);
            engine->hook_refs[kind] = LUA_NOREF;
        }
        engine->hook_disabled[kind] = false;
        return 0;
    }
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (engine->hook_refs[kind] != LUA_NOREF)
        luaL_unref(L, LUA_REGISTRYINDEX, engine->hook_refs[kind]);
    lua_pushvalue(L, 2);
    engine->hook_refs[kind] = luaL_ref(L, LUA_REGISTRYINDEX);
    engine->hook_disabled[kind] = false;
    return 0;
}

static int l_termica_add_watch(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *path = luaL_checkstring(L, 1);
    track_watched_path(engine, path);
    return 0;
}

static int l_termica_toast(lua_State *L)
{
    const char *level_str = luaL_checkstring(L, 1);
    const char *msg = luaL_checkstring(L, 2);
    ToastKind level = TOAST_INFO;

    if (strcmp(level_str, "warning") == 0 || strcmp(level_str, "warn") == 0)
        level = TOAST_WARNING;
    else if (strcmp(level_str, "error") == 0)
        level = TOAST_ERROR;
    toast_show(level, msg);
    return 0;
}

static int l_termica_log_info(lua_State *L)
{
    const char *msg = luaL_checkstring(L, 1);
    fprintf(stdout, "[termica.lua] %s\n", msg);
    return 0;
}

static int l_termica_log_warn(lua_State *L)
{
    const char *msg = luaL_checkstring(L, 1);
    fprintf(stderr, "[termica.lua warn] %s\n", msg);
    return 0;
}

static int l_termica_log_error(lua_State *L)
{
    const char *msg = luaL_checkstring(L, 1);
    fprintf(stderr, "[termica.lua error] %s\n", msg);
    return 0;
}

static int l_termica_reload_config(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    if (engine)
        engine->reload_requested = true;
    return 0;
}

static void push_color_preset_table(lua_State *L, const char *name)
{
    ColorScheme scheme = {};
    char hex[16];

    colors_preset(&scheme, name);
    lua_newtable(L);

    lua_pushstring(L, scheme.scheme_name);
    lua_setfield(L, -2, "scheme");

    colors_format_hex(scheme.foreground, hex, sizeof hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "foreground");

    colors_format_hex(scheme.background, hex, sizeof hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "background");

    colors_format_hex(scheme.cursor, hex, sizeof hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "cursor");

    if (scheme.has_selection_fg) {
        colors_format_hex(scheme.selection_fg, hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_setfield(L, -2, "selection_foreground");
    }
    if (scheme.has_selection_bg) {
        colors_format_hex(scheme.selection_bg, hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_setfield(L, -2, "selection_background");
    }

    lua_createtable(L, 16, 0);
    for (int i = 0; i < 16; i++) {
        colors_format_hex(scheme.palette[i], hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "palette");
}

static int luaopen_termica(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);

    static const luaL_Reg funcs[] = {
        { "on",                             l_termica_on },
        { "add_to_config_reload_watch_list", l_termica_add_watch },
        { "_track_module",                  l_termica_add_watch },
        { "toast",                          l_termica_toast },
        { "log_info",                       l_termica_log_info },
        { "log_warn",                       l_termica_log_warn },
        { "log_error",                      l_termica_log_error },
        { "reload_config",                  l_termica_reload_config },
        { nullptr, nullptr }
    };

    luaL_newlib(L, funcs);

    lua_pushstring(L, engine ? engine->config_dir : "");
    lua_setfield(L, -2, "config_dir");

#ifdef _WIN32
    lua_pushstring(L, "windows");
#elif defined(__APPLE__)
    lua_pushstring(L, "macos");
#else
    lua_pushstring(L, "linux");
#endif
    lua_setfield(L, -2, "platform");

#ifdef TERMICA_VERSION
    lua_pushstring(L, TERMICA_VERSION);
#else
    lua_pushstring(L, "0.3.0");
#endif
    lua_setfield(L, -2, "version");

    lua_newtable(L);
    push_color_preset_table(L, "dark");
    lua_setfield(L, -2, "dark");
    push_color_preset_table(L, "light");
    lua_setfield(L, -2, "light");
    lua_setfield(L, -2, "color_presets");

    if (luaL_loadbuffer(L, (const char *)TERMICA_INIT_LUA,
                        sizeof TERMICA_INIT_LUA, "@termica_init.lua") != LUA_OK) {
        return lua_error(L);
    }
    lua_pushvalue(L, -2); /* pass `termica` module table as `...` */
    lua_call(L, 1, 0);

    return 1;
}

/* ------------------------------------------------------------------------- */
/* Window & Pane proxies for key/event callbacks                             */
/* ------------------------------------------------------------------------- */

static LuaWindowProxy *check_window_proxy(lua_State *L, int idx)
{
    LuaWindowProxy *p = (LuaWindowProxy *)luaL_checkudata(L, idx, LUA_WINDOW_MT);
    if (!p->alive)
        luaL_error(L, "window proxy is no longer valid");
    return p;
}

static App *require_live_app(lua_State *L, const LuaWindowProxy *p)
{
    if (!p->app)
        luaL_error(L, "window instance is unavailable");
    return p->app;
}

static bool session_is_live(const App *app, const Session *session)
{
    if (!app || !session)
        return false;
    for (int i = 0; i < app->session_count; i++) {
        if (app->sessions[i] == session)
            return true;
    }
    return false;
}

static LuaPaneProxy *check_pane_proxy(lua_State *L, int idx)
{
    LuaPaneProxy *p = (LuaPaneProxy *)luaL_checkudata(L, idx, LUA_PANE_MT);
    if (!p->alive || !session_is_live(p->app, p->session))
        luaL_error(L, "pane proxy is no longer valid");
    return p;
}

static int l_win_toast(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    (void)p;
    const char *level_str = luaL_checkstring(L, 2);
    const char *msg = luaL_checkstring(L, 3);
    ToastKind level = TOAST_INFO;
    if (strcmp(level_str, "warning") == 0 || strcmp(level_str, "warn") == 0)
        level = TOAST_WARNING;
    else if (strcmp(level_str, "error") == 0)
        level = TOAST_ERROR;
    toast_show(level, msg);
    if (p->app)
        p->app->needs_redraw = true;
    return 0;
}

static int l_win_set_opacity(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    double val = luaL_checknumber(L, 2);

    if (!isfinite(val) || val < 0.0 || val > 1.0)
        return luaL_error(L, "opacity must be between 0.0 and 1.0");
    app->panel_opacity = (float)val;
    app->settings.panel_opacity = (float)val;
    ui_settings_save(app, "opacity");
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    app->needs_redraw = true;
    return 0;
}

static int l_win_set_backdrop(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    const char *name = luaL_checkstring(L, 2);
    int backdrop = 0;

    if (!settings_parse_backdrop(name, &backdrop))
        return luaL_error(L, "unknown backdrop '%s'", name);
    app->backdrop = window_sync_chrome(app->window, (WindowBackdrop)backdrop,
                                       app->decoration,
                                       chrome_corner_radius(app));
    if (window_backdrop_is_glass(app->backdrop))
        glass_sync_window_rect(&app->glass, app->window);
    app->settings.backdrop = (int)app->backdrop;
    ui_settings_save(app, "backdrop");
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    app->needs_redraw = true;
    return 0;
}

static int l_win_set_font_size(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    double pt = luaL_checknumber(L, 2);

    if (!isfinite(pt) || pt <= 0.0 || pt > 200.0)
        return luaL_error(L, "font size must be in (0, 200]");
    app_set_font_size(app, (float)pt);
    return 0;
}

static void push_user_vars_table(lua_State *L, const Term *term)
{
    unsigned count = term_user_var_count(term);
    lua_createtable(L, 0, (int)count);
    for (unsigned i = 0; i < count; i++) {
        const TermUserVar *uv = term_user_var_at(term, i);
        if (uv) {
            lua_pushstring(L, uv->value);
            lua_setfield(L, -2, uv->key);
        }
    }
}

static int l_win_new_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    SessionSpawnOptions opts = {};
    const char *argv_ptrs[SETTINGS_MAX_ARGS];
    SettingsEnv env_buf[SETTINGS_MAX_ENV];
    bool activate = true;
    bool has_user_vars = false;
    uint64_t tab_id = 0;

    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "activate");
        if (!lua_isnil(L, -1))
            activate = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);

        lua_getfield(L, 2, "cwd");
        if (lua_type(L, -1) == LUA_TSTRING)
            opts.cwd = lua_tostring(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, 2, "command");
        if (lua_istable(L, -1)) {
            lua_Integer len = (lua_Integer)lua_rawlen(L, -1);
            int n = 0;
            for (lua_Integer i = 1; i <= len && n < SETTINGS_MAX_ARGS; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_type(L, -1) == LUA_TSTRING)
                    argv_ptrs[n++] = lua_tostring(L, -1);
                lua_pop(L, 1);
            }
            if (n > 0) {
                opts.command = argv_ptrs;
                opts.command_argc = n;
            }
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "env");
        if (lua_istable(L, -1)) {
            int n = 0;
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (n < SETTINGS_MAX_ENV &&
                    lua_type(L, -2) == LUA_TSTRING &&
                    lua_type(L, -1) == LUA_TSTRING) {
                    SDL_strlcpy(env_buf[n].key, lua_tostring(L, -2),
                                sizeof env_buf[n].key);
                    SDL_strlcpy(env_buf[n].value, lua_tostring(L, -1),
                                sizeof env_buf[n].value);
                    n++;
                }
                lua_pop(L, 1);
            }
            if (n > 0) {
                opts.env = env_buf;
                opts.env_count = n;
            }
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "user_vars");
        has_user_vars = lua_istable(L, -1);
        lua_pop(L, 1);
    }

    if (!app_new_tab_ex(app, lua_istable(L, 2) ? &opts : nullptr,
                        activate, &tab_id)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (has_user_vars) {
        int idx = app_find_tab_by_id(app, tab_id);
        if (idx >= 0 && app->sessions[idx]) {
            lua_getfield(L, 2, "user_vars");
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING &&
                    lua_type(L, -1) == LUA_TSTRING) {
                    term_set_user_var(&app->sessions[idx]->term,
                                      lua_tostring(L, -2),
                                      lua_tostring(L, -1));
                }
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }
    }
    lua_pushinteger(L, (lua_Integer)tab_id);
    return 1;
}

static int l_win_activate_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    int index = (int)luaL_checkinteger(L, 2) - 1;
    app_switch_tab(app, index);
    return 0;
}

static int l_win_focus_tab_by_id(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    lua_Integer id = luaL_checkinteger(L, 2);
    int idx = (id > 0) ? app_find_tab_by_id(app, (uint64_t)id) : -1;
    if (idx < 0) {
        lua_pushboolean(L, 0);
        return 1;
    }
    app_switch_tab(app, idx);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_win_get_tabs(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    lua_createtable(L, app->session_count, 0);
    for (int i = 0; i < app->session_count; i++) {
        const Session *s = app->sessions[i];
        const char *pwd = term_pwd(&s->term);
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, i + 1);
        lua_setfield(L, -2, "tab_index");
        lua_pushinteger(L, (lua_Integer)s->tab_id);
        lua_setfield(L, -2, "tab_id");
        lua_pushboolean(L, i == app->active_session);
        lua_setfield(L, -2, "is_active");
        lua_pushstring(L, s->term.title);
        lua_setfield(L, -2, "title");
        lua_pushstring(L, pwd ? pwd : "");
        lua_setfield(L, -2, "cwd");
        lua_pushboolean(L, s->term.command_running);
        lua_setfield(L, -2, "command_running");
        push_user_vars_table(L, &s->term);
        lua_setfield(L, -2, "user_vars");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int l_win_send_text_to_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    lua_Integer id = luaL_checkinteger(L, 2);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 3, &len);
    int idx = (id > 0) ? app_find_tab_by_id(app, (uint64_t)id) : -1;
    if (idx < 0 || !app->sessions[idx]) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (len > 0) {
        session_jump_to_bottom(app->sessions[idx]);
        session_send(app->sessions[idx], text, len);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_win_close_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    int index = app->active_session;
    if (!lua_isnoneornil(L, 2))
        index = (int)luaL_checkinteger(L, 2) - 1;
    app_close_tab(app, index);
    return 0;
}

static int l_win_next_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    app_next_tab(app, 1);
    return 0;
}

static int l_win_prev_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    app_next_tab(app, -1);
    return 0;
}

static int l_win_toggle_tab_bar(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    app_toggle_tab_bar(app);
    ui_settings_save(app, "tab_bar");
    return 0;
}

static int l_win_reload_config(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    if (p->engine)
        p->engine->reload_requested = true;
    return 0;
}

static int l_win_request_redraw(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    app->needs_redraw = true;
    return 0;
}

static int l_win_get_dimensions(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    int pw = 0, ph = 0;

    if (app->window)
        SDL_GetWindowSizeInPixels(app->window, &pw, &ph);
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, pw);
    lua_setfield(L, -2, "pixel_width");
    lua_pushinteger(L, ph);
    lua_setfield(L, -2, "pixel_height");
    lua_pushinteger(L, app->columns);
    lua_setfield(L, -2, "columns");
    lua_pushinteger(L, app->rows);
    lua_setfield(L, -2, "rows");
    lua_pushnumber(L, (double)app->display_scale);
    lua_setfield(L, -2, "display_scale");
    lua_pushinteger(L, app->active_session + 1);
    lua_setfield(L, -2, "active_tab");
    lua_pushinteger(L, app->session_count);
    lua_setfield(L, -2, "tab_count");
    return 1;
}

static int l_pane_send_text(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (len > 0) {
        session_jump_to_bottom(p->session);
        session_send(p->session, text, len);
    }
    return 0;
}

static int l_pane_get_title(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    lua_pushstring(L, p->session->term.title);
    return 1;
}

static int l_pane_get_cwd(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    const char *pwd = term_pwd(&p->session->term);
    lua_pushstring(L, pwd ? pwd : "");
    return 1;
}

static int l_pane_is_command_running(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    lua_pushboolean(L, p->session->term.command_running);
    return 1;
}

static int l_pane_get_dimensions(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, p->app ? p->app->columns : (int)p->session->term.columns);
    lua_setfield(L, -2, "columns");
    lua_pushinteger(L, p->app ? p->app->rows : (int)p->session->term.rows);
    lua_setfield(L, -2, "rows");
    return 1;
}

static int l_pane_get_tab_id(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    lua_pushinteger(L, (lua_Integer)p->session->tab_id);
    return 1;
}

static int l_pane_get_user_vars(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    push_user_vars_table(L, &p->session->term);
    return 1;
}

static int l_pane_get_user_var(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    const char *key = luaL_checkstring(L, 2);
    const char *val = term_get_user_var(&p->session->term, key);
    if (val)
        lua_pushstring(L, val);
    else
        lua_pushnil(L);
    return 1;
}

static int l_pane_set_user_var(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    const char *key = luaL_checkstring(L, 2);
    const char *val = lua_isnoneornil(L, 3) ? "" : luaL_checkstring(L, 3);
    bool ok = term_set_user_var(&p->session->term, key, val);
    if (ok && p->app) {
        p->session->lua_tab_title_valid = false;
        if (p->app->lua_render)
            lua_render_invalidate(p->app->lua_render);
        p->app->needs_redraw = true;
    }
    lua_pushboolean(L, ok);
    return 1;
}

static int l_pane_get_selection(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    size_t len = 0;
    char *text = term_selection_text(&p->session->term, &len);
    if (text) {
        lua_pushlstring(L, text, len);
        free(text);
    } else {
        lua_pushliteral(L, "");
    }
    return 1;
}

static int l_pane_get_visible_text(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    size_t len = 0;
    char *text = term_visible_text(&p->session->term, &len);
    if (text) {
        lua_pushlstring(L, text, len);
        free(text);
    } else {
        lua_pushliteral(L, "");
    }
    return 1;
}

static int l_pane_get_screen_text(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    int max_lines = 0;
    if (!lua_isnoneornil(L, 2))
        max_lines = (int)luaL_checkinteger(L, 2);
    size_t len = 0;
    char *text = term_screen_text(&p->session->term, max_lines, &len);
    if (text) {
        lua_pushlstring(L, text, len);
        free(text);
    } else {
        lua_pushliteral(L, "");
    }
    return 1;
}

static void register_proxy_metatables(lua_State *L)
{
    static const luaL_Reg win_methods[] = {
        { "toast",          l_win_toast },
        { "set_opacity",    l_win_set_opacity },
        { "set_backdrop",   l_win_set_backdrop },
        { "set_font_size",  l_win_set_font_size },
        { "new_tab",          l_win_new_tab },
        { "close_tab",        l_win_close_tab },
        { "activate_tab",     l_win_activate_tab },
        { "switch_tab",       l_win_activate_tab },
        { "focus_tab_by_id",  l_win_focus_tab_by_id },
        { "get_tabs",         l_win_get_tabs },
        { "send_text_to_tab", l_win_send_text_to_tab },
        { "next_tab",         l_win_next_tab },
        { "prev_tab",         l_win_prev_tab },
        { "toggle_tab_bar",   l_win_toggle_tab_bar },
        { "reload_config",    l_win_reload_config },
        { "request_redraw",   l_win_request_redraw },
        { "get_dimensions",   l_win_get_dimensions },
        { nullptr, nullptr }
    };
    static const luaL_Reg pane_methods[] = {
        { "send_text",          l_pane_send_text },
        { "get_title",          l_pane_get_title },
        { "get_cwd",            l_pane_get_cwd },
        { "is_command_running", l_pane_is_command_running },
        { "get_dimensions",     l_pane_get_dimensions },
        { "get_tab_id",         l_pane_get_tab_id },
        { "get_user_vars",      l_pane_get_user_vars },
        { "get_user_var",       l_pane_get_user_var },
        { "set_user_var",       l_pane_set_user_var },
        { "get_selection",      l_pane_get_selection },
        { "get_visible_text",   l_pane_get_visible_text },
        { "get_screen_text",    l_pane_get_screen_text },
        { nullptr, nullptr }
    };
    if (luaL_newmetatable(L, LUA_WINDOW_MT)) {
        luaL_newlib(L, win_methods);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);

    if (luaL_newmetatable(L, LUA_PANE_MT)) {
        luaL_newlib(L, pane_methods);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
}

/* ------------------------------------------------------------------------- */
/* Config table extraction and validation                                    */
/* ------------------------------------------------------------------------- */

static bool read_strict_string(lua_State *L, int idx, const char **out_ptr,
                               size_t *out_len)
{
    size_t len = 0;
    const char *s;

    if (lua_type(L, idx) != LUA_TSTRING)
        return false;
    s = lua_tolstring(L, idx, &len);
    if (!s || memchr(s, '\0', len) != nullptr)
        return false;
    *out_ptr = s;
    if (out_len)
        *out_len = len;
    return true;
}

static bool extract_font(lua_State *L, int table_idx, Settings *s,
                         char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *key = lua_tostring(L, -2);
            if (strcmp(key, "face") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                if (!read_strict_string(L, -1, &str, &len) ||
                    len >= sizeof s->font) {
                    set_error(err, cap, "invalid font.face");
                    lua_pop(L, 2);
                    return false;
                }
                memcpy(s->font, str, len);
                s->font[len] = '\0';
            } else if (strcmp(key, "size") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER) {
                    set_error(err, cap, "invalid font.size");
                    lua_pop(L, 2);
                    return false;
                }
                double n = lua_tonumber(L, -1);
                if (!isfinite(n) || n <= 0.0 || n > 200.0) {
                    set_error(err, cap, "invalid font.size");
                    lua_pop(L, 2);
                    return false;
                }
                s->point_size = (float)n;
            } else if (strcmp(key, "ligatures") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid font.ligatures");
                    lua_pop(L, 2);
                    return false;
                }
                s->ligatures = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "fallback") == 0) {
                if (lua_type(L, -1) != LUA_TTABLE) {
                    set_error(err, cap, "invalid font.fallback");
                    lua_pop(L, 2);
                    return false;
                }
                lua_Unsigned count = lua_rawlen(L, -1);
                if (count > (lua_Unsigned)SETTINGS_MAX_FALLBACKS) {
                    set_error(err, cap, "too many font.fallback entries");
                    lua_pop(L, 2);
                    return false;
                }
                s->font_fallback_count = 0;
                for (lua_Unsigned i = 1; i <= count; i++) {
                    const char *str = nullptr;
                    size_t len = 0;
                    lua_rawgeti(L, -1, (lua_Integer)i);
                    bool ok = read_strict_string(L, -1, &str, &len) &&
                              len > 0 && len < sizeof s->font_fallback[0];
                    if (ok) {
                        memcpy(s->font_fallback[s->font_fallback_count], str, len);
                        s->font_fallback[s->font_fallback_count][len] = '\0';
                        s->font_fallback_count++;
                    }
                    lua_pop(L, 1);
                    if (!ok) {
                        set_error(err, cap, "invalid font.fallback element");
                        lua_pop(L, 2);
                        return false;
                    }
                }
            }
        }
        lua_pop(L, 1);
    }
    return true;
}

static bool extract_window(lua_State *L, int table_idx, Settings *s,
                           char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *key = lua_tostring(L, -2);
            if (strcmp(key, "opacity") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER) {
                    set_error(err, cap, "invalid window.opacity");
                    lua_pop(L, 2);
                    return false;
                }
                double n = lua_tonumber(L, -1);
                if (!isfinite(n) || n < 0.0 || n > 1.0) {
                    set_error(err, cap, "invalid window.opacity");
                    lua_pop(L, 2);
                    return false;
                }
                s->panel_opacity = (float)n;
            } else if (strcmp(key, "backdrop") == 0) {
                const char *str = nullptr;
                int backdrop = 0;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_backdrop(str, &backdrop)) {
                    set_error(err, cap, "invalid window.backdrop");
                    lua_pop(L, 2);
                    return false;
                }
                s->backdrop = backdrop;
            } else if (strcmp(key, "decoration") == 0) {
                const char *str = nullptr;
                int deco = 0;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_decoration(str, &deco)) {
                    set_error(err, cap, "invalid window.decoration");
                    lua_pop(L, 2);
                    return false;
                }
                s->decoration = deco;
            } else if (strcmp(key, "title_bar") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid window.title_bar");
                    lua_pop(L, 2);
                    return false;
                }
                s->title_bar = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "tab_bar") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid window.tab_bar");
                    lua_pop(L, 2);
                    return false;
                }
                s->tab_bar = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "statusbar") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid window.statusbar");
                    lua_pop(L, 2);
                    return false;
                }
                s->statusbar = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "top_bar") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid window.top_bar");
                    lua_pop(L, 2);
                    return false;
                }
                s->top_bar = lua_toboolean(L, -1) != 0;
            }
        }
        lua_pop(L, 1);
    }
    return true;
}

static bool extract_terminal_command(lua_State *L, int arr_idx, Settings *s,
                                     char *err, size_t cap)
{
    if (lua_type(L, arr_idx) != LUA_TTABLE) {
        set_error(err, cap, "invalid terminal.command");
        return false;
    }
    lua_Unsigned count = lua_rawlen(L, arr_idx);
    if (count > (lua_Unsigned)SETTINGS_MAX_ARGS) {
        set_error(err, cap, "too many terminal.command arguments");
        return false;
    }
    s->command_argc = 0;
    for (lua_Unsigned i = 1; i <= count; i++) {
        const char *str = nullptr;
        size_t len = 0;
        lua_rawgeti(L, arr_idx, (lua_Integer)i);
        bool ok = read_strict_string(L, -1, &str, &len) &&
                  len < (size_t)SETTINGS_ARG_MAX &&
                  !(i == 1 && len == 0);
        if (ok) {
            memcpy(s->command[s->command_argc], str, len);
            s->command[s->command_argc][len] = '\0';
            s->command_argc++;
        }
        lua_pop(L, 1);
        if (!ok) {
            set_error(err, cap, "invalid terminal.command element");
            return false;
        }
    }
    return true;
}

static bool extract_terminal_env(lua_State *L, int env_idx, Settings *s,
                                 char *err, size_t cap)
{
    if (lua_type(L, env_idx) != LUA_TTABLE) {
        set_error(err, cap, "invalid terminal.env");
        return false;
    }
    s->env_count = 0;
    lua_pushnil(L);
    while (lua_next(L, env_idx) != 0) {
        const char *k = nullptr;
        const char *v = nullptr;
        size_t klen = 0, vlen = 0;
        if (!read_strict_string(L, -2, &k, &klen) || klen == 0 ||
            klen >= (size_t)SETTINGS_ENV_KEY_MAX || strchr(k, '=') != nullptr ||
            !read_strict_string(L, -1, &v, &vlen) ||
            vlen >= (size_t)SETTINGS_ENV_VAL_MAX) {
            set_error(err, cap, "invalid terminal.env entry");
            lua_pop(L, 2);
            return false;
        }
        if (s->env_count >= SETTINGS_MAX_ENV) {
            set_error(err, cap, "too many terminal.env entries");
            lua_pop(L, 2);
            return false;
        }
        memcpy(s->env[s->env_count].key, k, klen + 1);
        memcpy(s->env[s->env_count].value, v, vlen + 1);
        s->env_count++;
        lua_pop(L, 1);
    }
    return true;
}

static bool extract_terminal(lua_State *L, int table_idx, Settings *s,
                             char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *key = lua_tostring(L, -2);
            if (strcmp(key, "copy_on_select") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.copy_on_select");
                    lua_pop(L, 2);
                    return false;
                }
                s->copy_on_select = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "shell") == 0) {
                const char *str = nullptr;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_shell(str, &s->shell)) {
                    set_error(err, cap, "invalid terminal.shell");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "osc52") == 0) {
                const char *str = nullptr;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_policy(str, &s->osc52)) {
                    set_error(err, cap, "invalid terminal.osc52");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "notifications") == 0) {
                const char *str = nullptr;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_policy(str, &s->notifications)) {
                    set_error(err, cap, "invalid terminal.notifications");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "bell") == 0) {
                const char *str = nullptr;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_bell(str, &s->bell)) {
                    set_error(err, cap, "invalid terminal.bell");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "cursor_shape") == 0) {
                const char *str = nullptr;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_cursor_shape(str, &s->cursor_shape)) {
                    set_error(err, cap, "invalid terminal.cursor_shape");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "scrollback_lines") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER || !lua_isinteger(L, -1)) {
                    set_error(err, cap, "invalid terminal.scrollback_lines");
                    lua_pop(L, 2);
                    return false;
                }
                lua_Integer v = lua_tointeger(L, -1);
                if (v < 0 || v > SETTINGS_SCROLLBACK_MAX) {
                    set_error(err, cap, "invalid terminal.scrollback_lines");
                    lua_pop(L, 2);
                    return false;
                }
                s->scrollback_lines = (int)v;
            } else if (strcmp(key, "ipc") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.ipc");
                    lua_pop(L, 2);
                    return false;
                }
                s->ipc = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "ipc_path") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                if (!read_strict_string(L, -1, &str, &len) ||
                    len >= sizeof s->ipc_path) {
                    set_error(err, cap, "invalid terminal.ipc_path");
                    lua_pop(L, 2);
                    return false;
                }
                memcpy(s->ipc_path, str, len + 1);
            } else if (strcmp(key, "copilot_host") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                if (!read_strict_string(L, -1, &str, &len) ||
                    len >= sizeof s->copilot_host) {
                    set_error(err, cap, "invalid terminal.copilot_host");
                    lua_pop(L, 2);
                    return false;
                }
                memcpy(s->copilot_host, str, len + 1);
            } else if (strcmp(key, "copilot_poll_seconds") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER || !lua_isinteger(L, -1)) {
                    set_error(err, cap, "invalid terminal.copilot_poll_seconds");
                    lua_pop(L, 2);
                    return false;
                }
                lua_Integer v = lua_tointeger(L, -1);
                if (v < 15 || v > 86400) {
                    set_error(err, cap, "invalid terminal.copilot_poll_seconds");
                    lua_pop(L, 2);
                    return false;
                }
                s->copilot_poll_seconds = (int)v;
            } else if (strcmp(key, "cwd") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                if (!read_strict_string(L, -1, &str, &len) ||
                    len >= sizeof s->cwd) {
                    set_error(err, cap, "invalid terminal.cwd");
                    lua_pop(L, 2);
                    return false;
                }
                memcpy(s->cwd, str, len + 1);
            } else if (strcmp(key, "command") == 0) {
                int abs_idx = lua_absindex(L, -1);
                if (!extract_terminal_command(L, abs_idx, s, err, cap)) {
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "env") == 0) {
                int abs_idx = lua_absindex(L, -1);
                if (!extract_terminal_env(L, abs_idx, s, err, cap)) {
                    lua_pop(L, 2);
                    return false;
                }
            }
        }
        lua_pop(L, 1);
    }
    return true;
}

static bool extract_colors(lua_State *L, int table_idx, Settings *s,
                           char *err, size_t cap)
{
    static const char *const palette_names[16] = {
        "black", "red", "green", "yellow",
        "blue", "magenta", "cyan", "white",
        "bright_black", "bright_red", "bright_green", "bright_yellow",
        "bright_blue", "bright_magenta", "bright_cyan", "bright_white"
    };

    /* Pass 1: apply scheme preset first so individual overrides win. */
    lua_getfield(L, table_idx, "scheme");
    if (!lua_isnil(L, -1)) {
        const char *scheme = nullptr;
        if (!read_strict_string(L, -1, &scheme, nullptr) ||
            !colors_preset(&s->colors, scheme)) {
            set_error(err, cap, "invalid colors.scheme");
            lua_pop(L, 1);
            return false;
        }
        s->colors.custom = true;
    }
    lua_pop(L, 1);

    /* Pass 2: palette array and individual colors. */
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *key = lua_tostring(L, -2);
            if (strcmp(key, "scheme") == 0) {
                /* handled in pass 1 */
            } else if (strcmp(key, "palette") == 0) {
                if (lua_type(L, -1) != LUA_TTABLE) {
                    set_error(err, cap, "invalid colors.palette");
                    lua_pop(L, 2);
                    return false;
                }
                lua_Unsigned count = lua_rawlen(L, -1);
                if (count > 16) {
                    set_error(err, cap, "colors.palette exceeds 16 entries");
                    lua_pop(L, 2);
                    return false;
                }
                for (lua_Unsigned i = 1; i <= count; i++) {
                    const char *hex = nullptr;
                    ColorRgb rgb = {};
                    lua_rawgeti(L, -1, (lua_Integer)i);
                    bool ok = read_strict_string(L, -1, &hex, nullptr) &&
                              colors_parse_hex(hex, &rgb);
                    lua_pop(L, 1);
                    if (!ok) {
                        set_error(err, cap, "invalid colors.palette entry");
                        lua_pop(L, 2);
                        return false;
                    }
                    s->colors.palette[i - 1] = rgb;
                    s->colors.custom = true;
                }
            } else {
                bool is_color_key = strcmp(key, "foreground") == 0 ||
                                    strcmp(key, "background") == 0 ||
                                    strcmp(key, "cursor") == 0 ||
                                    strcmp(key, "selection_foreground") == 0 ||
                                    strcmp(key, "selection_fg") == 0 ||
                                    strcmp(key, "selection_background") == 0 ||
                                    strcmp(key, "selection_bg") == 0;
                int palette_idx = -1;
                if (!is_color_key) {
                    for (int p = 0; p < 16; p++) {
                        if (strcmp(key, palette_names[p]) == 0) {
                            palette_idx = p;
                            is_color_key = true;
                            break;
                        }
                    }
                }
                if (is_color_key) {
                    const char *hex = nullptr;
                    ColorRgb rgb = {};
                    if (!read_strict_string(L, -1, &hex, nullptr) ||
                        !colors_parse_hex(hex, &rgb)) {
                        char msg[96];
                        snprintf(msg, sizeof msg, "invalid colors.%s", key);
                        set_error(err, cap, msg);
                        lua_pop(L, 2);
                        return false;
                    }
                    if (palette_idx >= 0) {
                        s->colors.palette[palette_idx] = rgb;
                    } else if (strcmp(key, "foreground") == 0) {
                        s->colors.foreground = rgb;
                    } else if (strcmp(key, "background") == 0) {
                        s->colors.background = rgb;
                    } else if (strcmp(key, "cursor") == 0) {
                        s->colors.cursor = rgb;
                    } else if (strcmp(key, "selection_foreground") == 0 ||
                               strcmp(key, "selection_fg") == 0) {
                        s->colors.selection_fg = rgb;
                        s->colors.has_selection_fg = true;
                    } else {
                        s->colors.selection_bg = rgb;
                        s->colors.has_selection_bg = true;
                    }
                    s->colors.custom = true;
                }
            }
        }
        lua_pop(L, 1);
    }
    return true;
}

static bool install_lua_key_action(lua_State *L, int action_idx,
                                   SDL_Scancode scancode, uint8_t mods,
                                   Settings *s, char *err, size_t cap)
{
    int type = lua_type(L, action_idx);

    if (type == LUA_TSTRING) {
        const char *str = nullptr;
        KeyAction action = KEY_ACTION_NONE;
        if (!read_strict_string(L, action_idx, &str, nullptr) ||
            !keys_parse_action(str, &action) ||
            action == KEY_ACTION_LUA_CALLBACK) {
            set_error(err, cap, "unknown key action");
            return false;
        }
        if (!keys_set(&s->keys, scancode, mods, action)) {
            set_error(err, cap, "too many key bindings");
            return false;
        }
        return true;
    }

    if (type == LUA_TFUNCTION) {
        lua_pushvalue(L, action_idx);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        if (!keys_set_lua(&s->keys, scancode, mods, ref)) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
            set_error(err, cap, "too many key bindings");
            return false;
        }
        return true;
    }

    if (type == LUA_TTABLE) {
        lua_getfield(L, action_idx, "__termica_callback");
        if (lua_type(L, -1) == LUA_TFUNCTION) {
            int ref = luaL_ref(L, LUA_REGISTRYINDEX);
            if (!keys_set_lua(&s->keys, scancode, mods, ref)) {
                luaL_unref(L, LUA_REGISTRYINDEX, ref);
                set_error(err, cap, "too many key bindings");
                return false;
            }
            return true;
        }
        lua_pop(L, 1);
    }

    set_error(err, cap, "invalid key action value");
    return false;
}

static bool extract_keys(lua_State *L, int table_idx, Settings *s,
                         char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        SDL_Scancode scancode = SDL_SCANCODE_UNKNOWN;
        uint8_t mods = 0;

        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *chord = nullptr;
            if (!read_strict_string(L, -2, &chord, nullptr) ||
                !keys_parse_chord(chord, &scancode, &mods)) {
                set_error(err, cap, "invalid key chord");
                lua_pop(L, 2);
                return false;
            }
            if (!install_lua_key_action(L, lua_absindex(L, -1), scancode,
                                        mods, s, err, cap)) {
                lua_pop(L, 2);
                return false;
            }
        } else if (lua_isinteger(L, -2)) {
            int entry_idx = lua_absindex(L, -1);
            const char *key_str = nullptr;
            const char *mods_str = "";

            if (lua_type(L, entry_idx) != LUA_TTABLE) {
                set_error(err, cap, "keys array entry must be a table");
                lua_pop(L, 2);
                return false;
            }
            lua_getfield(L, entry_idx, "key");
            if (!read_strict_string(L, -1, &key_str, nullptr)) {
                set_error(err, cap, "keys entry missing string 'key'");
                lua_pop(L, 3);
                return false;
            }
            lua_getfield(L, entry_idx, "mods");
            if (!lua_isnil(L, -1) &&
                !read_strict_string(L, -1, &mods_str, nullptr)) {
                set_error(err, cap, "keys entry 'mods' must be a string");
                lua_pop(L, 4);
                return false;
            }
            if (!keys_parse_mods_and_key(mods_str, key_str, &scancode, &mods)) {
                set_error(err, cap, "invalid keys entry key/mods");
                lua_pop(L, 4);
                return false;
            }
            lua_getfield(L, entry_idx, "action");
            bool ok = install_lua_key_action(L, lua_absindex(L, -1),
                                             scancode, mods, s, err, cap);
            lua_pop(L, 3); /* key, mods, action */
            if (!ok) {
                lua_pop(L, 2);
                return false;
            }
        } else {
            set_error(err, cap, "invalid key in keys table");
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    return true;
}

static bool extract_config_table(lua_State *L, int cfg_idx, Settings *s,
                                 char *err, size_t cap)
{
    static const char *const sections[] = {
        "font", "window", "terminal", "colors", "keys"
    };

    for (size_t i = 0; i < SDL_arraysize(sections); i++) {
        const char *name = sections[i];
        lua_getfield(L, cfg_idx, name);
        if (!lua_isnil(L, -1)) {
            if (lua_type(L, -1) != LUA_TTABLE) {
                char msg[64];
                snprintf(msg, sizeof msg, "[%s] must be a table", name);
                set_error(err, cap, msg);
                lua_pop(L, 1);
                return false;
            }
            int abs_idx = lua_absindex(L, -1);
            bool ok = true;
            if (strcmp(name, "font") == 0)
                ok = extract_font(L, abs_idx, s, err, cap);
            else if (strcmp(name, "window") == 0)
                ok = extract_window(L, abs_idx, s, err, cap);
            else if (strcmp(name, "terminal") == 0)
                ok = extract_terminal(L, abs_idx, s, err, cap);
            else if (strcmp(name, "colors") == 0)
                ok = extract_colors(L, abs_idx, s, err, cap);
            else if (strcmp(name, "keys") == 0)
                ok = extract_keys(L, abs_idx, s, err, cap);
            if (!ok) {
                lua_pop(L, 1);
                return false;
            }
        }
        lua_pop(L, 1);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Public LuaEngine API                                                      */
/* ------------------------------------------------------------------------- */

LuaEngine *lua_engine_create(const char *config_dir,
                             char *error, size_t error_cap)
{
    LuaEngine *engine = calloc(1, sizeof *engine);
    if (!engine) {
        set_error(error, error_cap, "out of memory creating LuaEngine");
        return nullptr;
    }
    engine->alloc.owner = engine;
    engine->alloc.limit = LUA_ENGINE_MEMORY_LIMIT;
    for (int i = 0; i < LUA_HOOK_COUNT; i++)
        engine->hook_refs[i] = LUA_NOREF;
    if (config_dir && config_dir[0]) {
        SDL_strlcpy(engine->config_dir, config_dir, sizeof engine->config_dir);
        normalize_path_separators(engine->config_dir);
    }

    lua_State *L = lua_newstate(lua_capped_alloc, &engine->alloc);
    if (!L) {
        free(engine);
        set_error(error, error_cap, "failed to create Lua state");
        return nullptr;
    }
    engine->L = L;

    luaL_openlibs(L);
    lua_gc(L, LUA_GCGEN, 20, 100);
    register_proxy_metatables(L);

    /* Configure package.path so `require("mod")` resolves inside config_dir. */
    if (engine->config_dir[0]) {
        lua_getglobal(L, "package");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "path");
            const char *existing = lua_tostring(L, -1);
            lua_pushfstring(L, "%s/?.lua;%s/?/init.lua;%s",
                            engine->config_dir, engine->config_dir,
                            existing ? existing : "");
            lua_setfield(L, -3, "path");
            lua_pop(L, 1); /* old path */
        }
        lua_pop(L, 1); /* package */
    }

    /* Register package.preload["termica"] and bootstrap it immediately so
     * `package.searchers` tracking is active even if termica.lua skips require. */
    luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
    lua_pushcfunction(L, luaopen_termica);
    lua_setfield(L, -2, "termica");
    lua_pop(L, 1);

    lua_getglobal(L, "require");
    lua_pushstring(L, "termica");
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        set_error(error, error_cap, lua_tostring(L, -1));
        lua_pop(L, 1);
        lua_engine_destroy(engine);
        return nullptr;
    }
    lua_pop(L, 1);
    return engine;
}

void lua_engine_destroy(LuaEngine *engine)
{
    if (!engine)
        return;
    if (engine->L)
        lua_close(engine->L);
    free(engine);
}

static bool run_chunk_and_extract(LuaEngine *engine, int load_status,
                                  Settings *out_settings,
                                  char *error, size_t error_cap)
{
    lua_State *L = engine->L;

    if (error && error_cap)
        error[0] = '\0';

    if (load_status != LUA_OK) {
        set_error(error, error_cap, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }

    begin_budget(engine, LUA_LOAD_BUDGET_NS);
    int call_status = lua_pcall(L, 0, 1, 0);
    end_budget(engine);

    if (call_status != LUA_OK) {
        set_error(error, error_cap, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }

    settings_default(out_settings);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return true;
    }
    if (lua_type(L, -1) != LUA_TTABLE) {
        set_error(error, error_cap, "termica.lua must return a config table");
        lua_pop(L, 1);
        return false;
    }

    bool ok = extract_config_table(L, lua_absindex(L, -1), out_settings,
                                   error, error_cap);
    lua_pop(L, 1);
    return ok;
}

bool lua_engine_load_file(LuaEngine *engine, const char *path,
                          Settings *out_settings,
                          char *error, size_t error_cap)
{
    size_t len = 0;
    char *code;

    if (!engine || !engine->L || !path || !out_settings) {
        set_error(error, error_cap, "invalid arguments to lua_engine_load_file");
        return false;
    }

    code = (char *)SDL_LoadFile(path, &len);
    if (!code) {
        set_error(error, error_cap, "cannot read termica.lua");
        return false;
    }

    char chunk_name[540];
    snprintf(chunk_name, sizeof chunk_name, "@%s", path);
    int status = luaL_loadbuffer(engine->L, code, len, chunk_name);
    SDL_free(code);
    return run_chunk_and_extract(engine, status, out_settings,
                                 error, error_cap);
}

bool lua_engine_load_string(LuaEngine *engine, const char *code,
                            size_t length, const char *chunk_name,
                            Settings *out_settings,
                            char *error, size_t error_cap)
{
    if (!engine || !engine->L || !code || !out_settings) {
        set_error(error, error_cap, "invalid arguments to lua_engine_load_string");
        return false;
    }
    int status = luaL_loadbuffer(engine->L, code, length,
                                 chunk_name ? chunk_name : "=chunk");
    return run_chunk_and_extract(engine, status, out_settings,
                                 error, error_cap);
}

bool lua_engine_has_hook(const LuaEngine *engine, enum LuaHookKind kind)
{
    if (!engine || kind >= LUA_HOOK_COUNT)
        return false;
    return engine->hook_refs[kind] != LUA_NOREF && !engine->hook_disabled[kind];
}

void lua_engine_disable_hook(LuaEngine *engine, enum LuaHookKind kind)
{
    if (engine && kind < LUA_HOOK_COUNT)
        engine->hook_disabled[kind] = true;
}

int lua_engine_watched_paths(const LuaEngine *engine,
                             const char *const **out_paths)
{
    if (!engine) {
        if (out_paths)
            *out_paths = nullptr;
        return 0;
    }
    if (out_paths)
        *out_paths = engine->watched_ptrs;
    return engine->watched_count;
}

bool lua_engine_take_reload_request(LuaEngine *engine)
{
    if (!engine || !engine->reload_requested)
        return false;
    engine->reload_requested = false;
    return true;
}

static LuaWindowProxy *push_window_proxy(lua_State *L, App *app, LuaEngine *engine)
{
    LuaWindowProxy *p =
        (LuaWindowProxy *)lua_newuserdatauv(L, sizeof *p, 0);
    p->app = app;
    p->engine = engine;
    p->alive = true;
    luaL_setmetatable(L, LUA_WINDOW_MT);
    return p;
}

static LuaPaneProxy *push_pane_proxy(lua_State *L, App *app, Session *session)
{
    LuaPaneProxy *p = (LuaPaneProxy *)lua_newuserdatauv(L, sizeof *p, 0);
    p->app = app;
    p->session = session;
    p->alive = true;
    luaL_setmetatable(L, LUA_PANE_MT);
    return p;
}

bool lua_engine_call_key_action(LuaEngine *engine, App *app, int lua_ref,
                                char *error, size_t error_cap)
{
    if (error && error_cap)
        error[0] = '\0';
    if (!engine || !engine->L || lua_ref == LUA_NOREF) {
        set_error(error, error_cap, "invalid Lua key action");
        return false;
    }

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, lua_ref);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        set_error(error, error_cap, "key action is not a function");
        return false;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = nullptr;
    Session *active = app ? app_active_session(app) : nullptr;
    if (active)
        pane = push_pane_proxy(L, app, active);
    else
        lua_pushnil(L);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_pcall(L, 2, 0, 0);
    end_budget(engine);

    win->alive = false;
    if (pane)
        pane->alive = false;

    if (status != LUA_OK) {
        set_error(error, error_cap, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    return true;
}

bool lua_engine_format_tab_title(LuaEngine *engine, const Session *session,
                                 int index, bool active,
                                 char *out, size_t capacity)
{
    if (!lua_engine_has_hook(engine, LUA_HOOK_FORMAT_TAB_TITLE) ||
        !session || !out || capacity == 0)
        return false;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX,
                engine->hook_refs[LUA_HOOK_FORMAT_TAB_TITLE]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return false;
    }

    const char *pwd = term_pwd(&session->term);
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, index + 1);
    lua_setfield(L, -2, "tab_index");
    lua_pushinteger(L, (lua_Integer)session->tab_id);
    lua_setfield(L, -2, "tab_id");
    lua_pushboolean(L, active);
    lua_setfield(L, -2, "is_active");
    lua_pushstring(L, session->term.title);
    lua_setfield(L, -2, "title");
    lua_pushstring(L, pwd ? pwd : "");
    lua_setfield(L, -2, "cwd");
    lua_pushboolean(L, session->term.command_running);
    lua_setfield(L, -2, "command_running");
    push_user_vars_table(L, &session->term);
    lua_setfield(L, -2, "user_vars");
    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_pcall(L, 1, 1, 0);
    end_budget(engine);

    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua format-tab-title: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, "Lua format-tab-title failed; disabled until reload");
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_FORMAT_TAB_TITLE);
        return false;
    }

    bool ok = false;
    if (lua_type(L, -1) == LUA_TSTRING) {
        size_t len = 0;
        const char *str = lua_tolstring(L, -1, &len);
        if (str && len > 0) {
            if (len >= capacity)
                len = capacity - 1;
            memcpy(out, str, len);
            out[len] = '\0';
            ok = true;
        }
    }
    lua_pop(L, 1);
    return ok;
}

bool lua_engine_call_hook(LuaEngine *engine, enum LuaHookKind kind,
                          LuaPushArgFn push_arg, void *userdata,
                          char *error, size_t error_cap)
{
    if (error && error_cap)
        error[0] = '\0';
    if (!lua_engine_has_hook(engine, kind))
        return true;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, engine->hook_refs[kind]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return true;
    }

    int nargs = 0;
    if (push_arg) {
        push_arg(L, userdata);
        nargs = 1;
    }

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_pcall(L, nargs, 0, 0);
    end_budget(engine);

    if (status != LUA_OK) {
        set_error(error, error_cap, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    return true;
}

void lua_engine_emit_simple_event(LuaEngine *engine, App *app,
                                  enum LuaHookKind kind)
{
    if (!lua_engine_has_hook(engine, kind))
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, engine->hook_refs[kind]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_pcall(L, 1, 0, 0);
    end_budget(engine);

    win->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua event error: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, "Lua event handler failed");
        lua_pop(L, 1);
    }
}

void lua_engine_emit_user_var_changed(LuaEngine *engine, App *app,
                                      Session *session, const char *name,
                                      const char *value)
{
    if (!lua_engine_has_hook(engine, LUA_HOOK_USER_VAR_CHANGED) ||
        !session || !name)
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX,
                engine->hook_refs[LUA_HOOK_USER_VAR_CHANGED]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = push_pane_proxy(L, app, session);
    lua_pushstring(L, name);
    lua_pushstring(L, value ? value : "");

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_pcall(L, 4, 0, 0);
    end_budget(engine);

    win->alive = false;
    pane->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua user-var-changed: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, "Lua user-var-changed failed; disabled until reload");
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_USER_VAR_CHANGED);
    }
}

void lua_engine_gc_step(LuaEngine *engine)
{
    if (engine && engine->L)
        lua_gc(engine->L, LUA_GCSTEP, 2);
}

size_t lua_engine_memory_used(const LuaEngine *engine)
{
    return engine ? engine->alloc.used : 0;
}

const char *lua_engine_config_dir(const LuaEngine *engine)
{
    return engine ? engine->config_dir : "";
}
