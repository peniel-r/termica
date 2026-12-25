/*
 * termica - embedded Lua 5.4 runtime for termica.lua configuration, key
 * callbacks, tab-title formatting, and render hooks.
 *
 * Strict C23.
 */

#include "lua_engine.h"

#include "app.h"
#include "approvals_ui.h"
#include "appearance.h"
#include "chrome.h"
#include "colors.h"
#include "keys.h"
#include "lua_render.h"
#include "lua_serial.h"
#include "lua_ui.h"
#include "plugin.h"
#include "session.h"
#include "settings.h"
#include "toast.h"
#include "i18n.h"
#include "a11y.h"
#include "statusbar.h"
#include "theme.h"
#include "tomlc17.h"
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
#embed "../../assets/lua/termica_init.lua"
};

static const unsigned char TERMICA_PLUGIN_HOST_LUA[] = {
#embed "../../assets/lua/plugin_host.lua"
};

#define LUA_WINDOW_MT "termica.Window"
#define LUA_PANE_MT   "termica.Pane"

#define LUA_TOML_GUARD_MT "termica.TomlGuard"

constexpr size_t   LUA_TOML_MAX_BYTES         = 256u * 1024u;
constexpr int      LUA_TOML_MAX_DEPTH         = 32;
constexpr uint32_t LUA_CUSTOM_MIN_INTERVAL_MS = 250u;
constexpr uint32_t LUA_CUSTOM_DEF_INTERVAL_MS = 5000u;
constexpr int      LUA_MAX_ASYNC_PROCS      = 8;
constexpr size_t   LUA_ASYNC_MAX_STDOUT     = 64u * 1024u;
constexpr int      LUA_ASYNC_MAX_ARGS       = 32;
constexpr uint32_t LUA_ASYNC_DEF_TIMEOUT_MS = 15000u;
constexpr uint32_t LUA_ASYNC_MAX_TIMEOUT_MS = 60000u;

typedef struct LuaAsyncProc {
    SDL_Process *proc;
    int          cb_ref;
    char        *buf;
    size_t       len;
    size_t       cap;
    uint64_t     start_ms;
    uint32_t     timeout_ms;
} LuaAsyncProc;

typedef struct TomlDocGuard {
    toml_result_t doc;
    bool          active;
} TomlDocGuard;

typedef struct LuaCustomBarModule {
    StatusbarCustomModule defaults;
    int                   update_ref;
    uint32_t              interval_ms;
    bool                  on_change;
    bool                  disabled;
    bool                  dirty;
    uint64_t              last_run_ms;
} LuaCustomBarModule;
typedef struct LuaAllocState {
    LuaEngine *owner;
    size_t     used;
    size_t     limit;
} LuaAllocState;

struct LuaEngine {
    lua_State    *L;
    App          *app;
    LuaUiState   *ui_state;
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

    LuaCustomBarModule    custom_modules[STATUSBAR_MAX_CUSTOM];
    StatusbarCustomValue  custom_values[STATUSBAR_MAX_CUSTOM];
    int                   custom_count;
    bool                  statusbar_dirty;
    bool                  statusbar_value_changed;

    bool                  has_statusbar_overlay;
    bool                  statusbar_inherit;
    char                 *statusbar_overlay;
    size_t                statusbar_overlay_len;

    bool                  has_top_bar_overlay;
    bool                  top_bar_inherit;
    char                 *top_bar_overlay;
    size_t                top_bar_overlay_len;

    LuaAsyncProc          async_procs[LUA_MAX_ASYNC_PROCS];
    int                   active_async_count;

    struct {
        char        name[PLUGIN_NAME_MAX];
        char        version[PLUGIN_VERSION_MAX];
        PluginState state;
        char        reason[256];
        char        granted[512];
    }                     plugins[PLUGINS_MAX + 8];
    int                   plugin_count;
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

static const char LUA_BUDGET_ERROR[] = "Lua execution budget exceeded";

static void lua_watchdog_hook(lua_State *L, [[maybe_unused]] lua_Debug *ar)
{
    LuaEngine *engine = engine_from_lua(L);
    if (engine && engine->deadline_ns > 0 &&
        SDL_GetTicksNS() >= engine->deadline_ns) {
        engine->timed_out = true;
        /* Again at the next instruction, or a loop around pcall would go on.
         * Hooks belong to one coroutine, so arm the main thread as well. */
        lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 1);
        lua_sethook(engine->L, lua_watchdog_hook, LUA_MASKCOUNT, 1);
        luaL_error(L, "%s", LUA_BUDGET_ERROR);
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

static bool budget_exceeded(lua_State *L)
{
    const LuaEngine *engine = engine_from_lua(L);
    return engine && engine->deadline_ns > 0 && engine->timed_out;
}

/* Lua calls the message handler of xpcall before the error leaves the hook,
 * where it has turned hooks off, so a handler that loops would never stop.
 * Upvalue: the script's handler. */
static int l_message_handler(lua_State *L)
{
    if (!budget_exceeded(L)) {
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, lua_gettop(L) - 1, 1);
    }
    return 1;
}

/* Upvalue: Lua's own xpcall */
static int l_xpcall(lua_State *L)
{
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    lua_pushcclosure(L, l_message_handler, 1);
    lua_replace(L, 2);
    return lua_tocfunction(L, lua_upvalueindex(1))(L);
}

/* As auxresume in Lua's lcorolib.c. Returns the number of results, or -1 with
 * the error on the stack. Hooks belong to one coroutine, so after a timeout
 * the one that goes on needs it too. */
static int resume_coroutine(lua_State *L, lua_State *co, int nargs)
{
    int status, nresults;

    if (!lua_checkstack(co, nargs)) {
        lua_pushliteral(L, "too many arguments to resume");
        return -1;
    }
    lua_xmove(L, co, nargs);
    status = lua_resume(co, L, nargs, &nresults);
    if (budget_exceeded(L))
        lua_sethook(L, lua_watchdog_hook, LUA_MASKCOUNT, 1);
    if (status != LUA_OK && status != LUA_YIELD) {
        lua_xmove(co, L, 1);
        return -1;
    }
    if (!lua_checkstack(L, nresults + 1)) {
        lua_pop(co, nresults);
        lua_pushliteral(L, "too many results to resume");
        return -1;
    }
    lua_xmove(co, L, nresults);
    return nresults;
}

static int l_coroutine_resume(lua_State *L)
{
    lua_State *co = lua_tothread(L, 1);
    int nresults;

    luaL_argexpected(L, co, 1, "thread");
    nresults = resume_coroutine(L, co, lua_gettop(L) - 1);
    lua_pushboolean(L, nresults >= 0);
    lua_insert(L, nresults >= 0 ? -(nresults + 1) : -2);
    return nresults >= 0 ? nresults + 1 : 2;
}

/* As luaB_auxwrap in Lua's lcorolib.c */
static int l_call_wrapped(lua_State *L)
{
    lua_State *co = lua_tothread(L, lua_upvalueindex(1));
    int status, nresults = resume_coroutine(L, co, lua_gettop(L));

    if (nresults >= 0)
        return nresults;
    /* Hooks stay off in a coroutine that one has stopped, so its __close
     * handlers must not run after a timeout */
    status = lua_status(co);
    if (status != LUA_OK && status != LUA_YIELD && !budget_exceeded(L)) {
        status = lua_closethread(co, L);
        lua_xmove(co, L, 1);
    }
    if (status != LUA_ERRMEM && lua_type(L, -1) == LUA_TSTRING) {
        luaL_where(L, 1);
        lua_insert(L, -2);
        lua_concat(L, 2);
    }
    return lua_error(L);
}

static int l_coroutine_wrap(lua_State *L)
{
    lua_State *co;

    luaL_checktype(L, 1, LUA_TFUNCTION);
    co = lua_newthread(L);
    lua_pushvalue(L, 1);
    lua_xmove(L, co, 1);
    lua_pushcclosure(L, l_call_wrapped, 1);
    return 1;
}

/* Replaces the functions of Lua through which a script could outlast its
 * budget. Plugins get copies of these. */
static void guard_budget(lua_State *L)
{
    lua_getglobal(L, "xpcall");
    lua_pushcclosure(L, l_xpcall, 1);
    lua_setglobal(L, "xpcall");

    lua_getglobal(L, LUA_COLIBNAME);
    lua_pushcfunction(L, l_coroutine_resume);
    lua_setfield(L, -2, "resume");
    lua_pushcfunction(L, l_coroutine_wrap);
    lua_setfield(L, -2, "wrap");
    lua_pop(L, 1);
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
    if (strcmp(name, "pane-focus-changed") == 0) {
        *out = LUA_HOOK_PANE_FOCUS_CHANGED;
        return true;
    }
    if (strcmp(name, "pane-cwd-changed") == 0) {
        *out = LUA_HOOK_PANE_CWD_CHANGED;
        return true;
    }
    if (strcmp(name, "program-status-changed") == 0) {
        *out = LUA_HOOK_PROGRAM_STATUS_CHANGED;
        return true;
    }
    if (strcmp(name, "command-finished") == 0) {
        *out = LUA_HOOK_COMMAND_FINISHED;
        return true;
    }
    if (strcmp(name, "approval-requested") == 0) {
        *out = LUA_HOOK_APPROVAL_REQUESTED;
        return true;
    }
    if (strcmp(name, "approval-decided") == 0) {
        *out = LUA_HOOK_APPROVAL_DECIDED;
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

static App *require_engine_app(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    App *app = lua_engine_app(engine);
    if (!app)
        luaL_error(L, "window instance is unavailable");
    return app;
}

static void termica_runtime_refresh(App *app)
{
    if (!app)
        return;
    if (app->lua_render)
        lua_render_invalidate(app->lua_render);
    /* Force a full layout/refit pass so visual changes apply immediately even
     * when triggered from a docked panel click. */
    app_refit_layout(app);
    app->needs_redraw = true;
}

static int l_termica_set_opacity(lua_State *L)
{
    App *app = require_engine_app(L);
    double val = luaL_checknumber(L, 1);

    if (!isfinite(val) || val < 0.0 || val > 1.0)
        return luaL_error(L, "opacity must be between 0.0 and 1.0");
    app->panel_opacity = (float)val;
    app->settings.panel_opacity = (float)val;
    ui_settings_save(app, "opacity");
    termica_runtime_refresh(app);
    return 0;
}

static int l_termica_set_backdrop(lua_State *L)
{
    App *app = require_engine_app(L);
    const char *name = luaL_checkstring(L, 1);
    int backdrop = 0;

    if (!settings_parse_backdrop(name, &backdrop))
        return luaL_error(L, "unknown backdrop '%s'", name);
    app->backdrop = window_sync_chrome(app->window, (WindowBackdrop)backdrop,
                                       app->decoration,
                                       chrome_corner_radius(app));
    if (app->backdrop != WINDOW_BACKDROP_PANEL)
        glass_sync_window_rect(&app->glass, app->window);
    app->settings.backdrop = (int)app->backdrop;
    ui_settings_save(app, "backdrop");
    termica_runtime_refresh(app);
    return 0;
}

static int l_termica_set_font_size(lua_State *L)
{
    App *app = require_engine_app(L);
    double pt = luaL_checknumber(L, 1);

    if (!isfinite(pt) || pt <= 0.0 || pt > 200.0)
        return luaL_error(L, "font size must be in (0, 200]");
    app_set_font_size(app, (float)pt);
    termica_runtime_refresh(app);
    return 0;
}

static int l_termica_set_theme(lua_State *L)
{
    App *app = require_engine_app(L);
    const char *name = luaL_checkstring(L, 1);
    char err[256] = "";

    if (!app_apply_theme(app, name, err, sizeof err)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, err[0] ? err : "failed to apply theme");
        return 2;
    }
    termica_runtime_refresh(app);
    lua_pushboolean(L, 1);
    return 1;
}

/* IP-007: show a theme without saving it (picker preview). */
static int l_termica_preview_theme(lua_State *L)
{
    App *app = require_engine_app(L);
    const char *name = luaL_checkstring(L, 1);
    char err[256] = "";

    if (!app_preview_theme(app, name, err, sizeof err)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, err[0] ? err : "failed to preview theme");
        return 2;
    }
    termica_runtime_refresh(app);
    lua_pushboolean(L, 1);
    return 1;
}

static void push_hex_color(lua_State *L, ColorRgb c)
{
    char hex[8];
    colors_format_hex(c, hex, sizeof hex);
    lua_pushstring(L, hex);
}

/* IP-007: every theme with what a picker needs to draw it:
 * { id, name, variant, background, foreground, colors = { 16 "#rrggbb" } }.
 * Themes that fail to load are left out. */
static int l_termica_list_themes(lua_State *L)
{
    ThemeMeta *list = (ThemeMeta *)calloc((size_t)THEME_MAX_LIST, sizeof *list);
    int count, n = 0;

    if (!list)
        return luaL_error(L, "out of memory");
    count = theme_list(list, THEME_MAX_LIST);
    lua_createtable(L, count > 0 ? count : 0, 0);
    for (int i = 0; i < count; i++) {
        ColorScheme scheme = {};
        ThemeMeta meta = {};

        if (!theme_load(list[i].id, &scheme, &meta, nullptr, 0))
            continue;
        lua_createtable(L, 0, 6);
        lua_pushstring(L, list[i].id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, list[i].name[0] ? list[i].name : list[i].id);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, strcmp(list[i].variant, "light") == 0 ? "light" : "dark");
        lua_setfield(L, -2, "variant");
        push_hex_color(L, scheme.background);
        lua_setfield(L, -2, "background");
        push_hex_color(L, scheme.foreground);
        lua_setfield(L, -2, "foreground");
        lua_createtable(L, 16, 0);
        for (int c = 0; c < 16; c++) {
            push_hex_color(L, scheme.palette[c]);
            lua_rawseti(L, -2, c + 1);
        }
        lua_setfield(L, -2, "colors");
        lua_rawseti(L, -2, ++n);
    }
    free(list);
    return 1;
}

/* IP-007: "light" or "dark", as the system reports it now. */
static int l_termica_get_appearance(lua_State *L)
{
    lua_pushstring(L, appearance_system_is_light() ? "light" : "dark");
    return 1;
}

/* IP-302: termica.tr(text) returns the translation of an English chrome
 * string (the text itself when the language has none); termica.language()
 * the language in use, e.g. "en" or "es". The catalog never formats: it
 * returns plain text for Lua to use. */
static int l_termica_tr(lua_State *L)
{
    const char *text = luaL_checkstring(L, 1);
    lua_pushstring(L, i18n_tr(text));
    return 1;
}

static int l_termica_language(lua_State *L)
{
    lua_pushstring(L, i18n_language());
    return 1;
}

static int l_termica_get_theme(lua_State *L)
{
    App *app = require_engine_app(L);
    lua_pushstring(L, app->settings.colors.scheme_name);
    return 1;
}

static int l_termica_cycle_theme(lua_State *L)
{
    App *app = require_engine_app(L);
    int delta = lua_isnoneornil(L, 1) ? 1 : (int)luaL_checkinteger(L, 1);
    app_cycle_theme(app, delta);
    termica_runtime_refresh(app);
    lua_pushstring(L, app->settings.colors.scheme_name);
    return 1;
}

/* termica.agent_ledger(query, limit): ledger entries newest first. The
 * query takes the palette's filters (agent:, state:, risk:, tab:, cwd:). */
static int l_termica_agent_ledger(lua_State *L)
{
    App *app = require_engine_app(L);
    const char *query = luaL_optstring(L, 1, "");
    lua_Integer limit = luaL_optinteger(L, 2, 50);
    const AgentLedgerEntry **found;
    int n;

    if (limit < 1)
        limit = 1;
    if (limit > AGENT_LEDGER_MEMORY_MAX)
        limit = AGENT_LEDGER_MEMORY_MAX;
    found = (const AgentLedgerEntry **)malloc((size_t)limit * sizeof *found);
    if (!found)
        return luaL_error(L, "out of memory");
    n = approvals_ui_ledger_search(app, query, found, (int)limit);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        const AgentLedgerEntry *e = found[i];

        lua_createtable(L, 0, 16);
        lua_pushstring(L, e->id);
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, (lua_Integer)e->created_ms);
        lua_setfield(L, -2, "created_ms");
        lua_pushinteger(L, (lua_Integer)e->decided_ms);
        lua_setfield(L, -2, "decided_ms");
        lua_pushstring(L, e->kind);
        lua_setfield(L, -2, "kind");
        lua_pushstring(L, e->source);
        lua_setfield(L, -2, "source");
        lua_pushstring(L, e->agent);
        lua_setfield(L, -2, "agent");
        lua_pushinteger(L, (lua_Integer)e->origin_tab);
        lua_setfield(L, -2, "origin_tab");
        lua_pushinteger(L, (lua_Integer)e->target_tab);
        lua_setfield(L, -2, "target_tab");
        lua_pushstring(L, e->cwd);
        lua_setfield(L, -2, "cwd");
        lua_pushstring(L, e->command);   /* already masked */
        lua_setfield(L, -2, "command");
        lua_pushstring(L, e->reason);
        lua_setfield(L, -2, "reason");
        lua_pushstring(L, command_risk_level_name(e->risk.level));
        lua_setfield(L, -2, "risk");
        lua_pushstring(L, agent_ledger_state_name(e->state));
        lua_setfield(L, -2, "state");
        lua_pushstring(L, e->decided_by);
        lua_setfield(L, -2, "decided_by");
        if (e->has_exit) {
            lua_pushinteger(L, e->exit_code);
            lua_setfield(L, -2, "exit_code");
        }
        if (e->has_duration) {
            lua_pushinteger(L, (lua_Integer)e->duration_ms);
            lua_setfield(L, -2, "duration_ms");
        }
        lua_rawseti(L, -2, i + 1);
    }
    free(found);
    return 1;
}

static int l_termica_toggle_tab_bar(lua_State *L)
{
    App *app = require_engine_app(L);
    app_toggle_tab_bar(app);
    termica_runtime_refresh(app);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* C-backed TOML loader (`termica.parse_toml` / `termica.load_toml`)         */
/* ------------------------------------------------------------------------- */

static int l_toml_guard_gc(lua_State *L)
{
    TomlDocGuard *g = (TomlDocGuard *)luaL_checkudata(L, 1, LUA_TOML_GUARD_MT);
    if (g->active) {
        toml_free(g->doc);
        g->active = false;
    }
    return 0;
}

static void push_toml_datum(lua_State *L, toml_datum_t d, int depth)
{
    char ts_buf[64];

    if (depth > LUA_TOML_MAX_DEPTH)
        luaL_error(L, "TOML document exceeds maximum nesting depth");
    luaL_checkstack(L, 6, "out of Lua stack converting TOML");

    switch (d.type) {
    case TOML_STRING:
        lua_pushlstring(L, d.u.str.ptr ? d.u.str.ptr : "",
                        d.u.str.len > 0 ? (size_t)d.u.str.len : 0u);
        break;
    case TOML_INT64:
        lua_pushinteger(L, (lua_Integer)d.u.int64);
        break;
    case TOML_FP64:
        lua_pushnumber(L, d.u.fp64);
        break;
    case TOML_BOOLEAN:
        lua_pushboolean(L, d.u.boolean ? 1 : 0);
        break;
    case TOML_DATE:
        snprintf(ts_buf, sizeof ts_buf, "%04d-%02d-%02d",
                 (int)d.u.ts.year, (int)d.u.ts.month, (int)d.u.ts.day);
        lua_pushstring(L, ts_buf);
        break;
    case TOML_TIME:
        snprintf(ts_buf, sizeof ts_buf, "%02d:%02d:%02d",
                 (int)d.u.ts.hour, (int)d.u.ts.minute, (int)d.u.ts.second);
        lua_pushstring(L, ts_buf);
        break;
    case TOML_DATETIME:
        snprintf(ts_buf, sizeof ts_buf, "%04d-%02d-%02dT%02d:%02d:%02d",
                 (int)d.u.ts.year, (int)d.u.ts.month, (int)d.u.ts.day,
                 (int)d.u.ts.hour, (int)d.u.ts.minute, (int)d.u.ts.second);
        lua_pushstring(L, ts_buf);
        break;
    case TOML_DATETIMETZ: {
        int tz = (int)d.u.ts.tz;
        if (tz == 0) {
            snprintf(ts_buf, sizeof ts_buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                     (int)d.u.ts.year, (int)d.u.ts.month, (int)d.u.ts.day,
                     (int)d.u.ts.hour, (int)d.u.ts.minute, (int)d.u.ts.second);
        } else {
            char sign = tz < 0 ? '-' : '+';
            int atz = tz < 0 ? -tz : tz;
            snprintf(ts_buf, sizeof ts_buf,
                     "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
                     (int)d.u.ts.year, (int)d.u.ts.month, (int)d.u.ts.day,
                     (int)d.u.ts.hour, (int)d.u.ts.minute, (int)d.u.ts.second,
                     sign, atz / 60, atz % 60);
        }
        lua_pushstring(L, ts_buf);
        break;
    }
    case TOML_ARRAY:
        lua_createtable(L, d.u.arr.size > 0 ? d.u.arr.size : 0, 0);
        for (int32_t i = 0; i < d.u.arr.size; i++) {
            push_toml_datum(L, d.u.arr.elem[i], depth + 1);
            lua_rawseti(L, -2, (lua_Integer)i + 1);
        }
        break;
    case TOML_TABLE:
        lua_createtable(L, 0, d.u.tab.size > 0 ? d.u.tab.size : 0);
        for (int32_t i = 0; i < d.u.tab.size; i++) {
            const char *k = d.u.tab.key[i] ? d.u.tab.key[i] : "";
            size_t klen = (d.u.tab.len && d.u.tab.len[i] >= 0)
                              ? (size_t)d.u.tab.len[i]
                              : strlen(k);
            lua_pushlstring(L, k, klen);
            push_toml_datum(L, d.u.tab.value[i], depth + 1);
            lua_rawset(L, -3);
        }
        break;
    default:
        lua_pushnil(L);
        break;
    }
}

static int l_termica_parse_toml(lua_State *L)
{
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);

    if (len > LUA_TOML_MAX_BYTES)
        return luaL_error(L, "TOML input exceeds %d bytes", (int)LUA_TOML_MAX_BYTES);

    TomlDocGuard *g = (TomlDocGuard *)lua_newuserdatauv(L, sizeof *g, 0);
    g->active = false;
    luaL_setmetatable(L, LUA_TOML_GUARD_MT);

    g->doc = toml_parse(src, (int)len);
    g->active = true;
    if (!g->doc.ok) {
        char errmsg[220];
        SDL_strlcpy(errmsg, g->doc.errmsg, sizeof errmsg);
        toml_free(g->doc);
        g->active = false;
        return luaL_error(L, "TOML parse error: %s", errmsg);
    }

    push_toml_datum(L, g->doc.toptab, 0);
    toml_free(g->doc);
    g->active = false;
    lua_remove(L, -2);
    return 1;
}

static bool resolve_toml_load_path(const LuaEngine *engine, const char *raw,
                                   char *out, size_t cap)
{
    SDL_PathInfo info;

    if (!raw || !raw[0] || !out || cap == 0)
        return false;
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\\')) {
#ifdef _WIN32
        const char *home = getenv("USERPROFILE");
        if (!home || !home[0])
            home = getenv("HOME");
#else
        const char *home = getenv("HOME");
#endif
        if (!home || !home[0])
            return false;
        if (snprintf(out, cap, "%s/%s", home, raw + 2) >= (int)cap)
            return false;
        normalize_path_separators(out);
        return true;
    }
    if (!is_absolute_path(raw) && engine && engine->config_dir[0]) {
        if (snprintf(out, cap, "%s/%s", engine->config_dir, raw) < (int)cap) {
            normalize_path_separators(out);
            if (SDL_GetPathInfo(out, &info) && info.type == SDL_PATHTYPE_FILE)
                return true;
        }
        if (SDL_GetPathInfo(raw, &info) && info.type == SDL_PATHTYPE_FILE) {
            if (snprintf(out, cap, "%s", raw) >= (int)cap)
                return false;
            normalize_path_separators(out);
            return true;
        }
        if (snprintf(out, cap, "%s/%s", engine->config_dir, raw) >= (int)cap)
            return false;
        normalize_path_separators(out);
        return true;
    }
    if (snprintf(out, cap, "%s", raw) >= (int)cap)
        return false;
    normalize_path_separators(out);
    return true;
}

static int l_termica_load_toml(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *raw_path = luaL_checkstring(L, 1);
    char resolved[512];
    size_t len = 0;
    char *contents;

    if (!resolve_toml_load_path(engine, raw_path, resolved, sizeof resolved))
        return luaL_error(L, "load_toml: invalid path '%s'", raw_path);

    track_watched_path(engine, resolved);

    TomlDocGuard *g = (TomlDocGuard *)lua_newuserdatauv(L, sizeof *g, 0);
    g->active = false;
    luaL_setmetatable(L, LUA_TOML_GUARD_MT);

    contents = (char *)SDL_LoadFile(resolved, &len);
    if (!contents)
        return luaL_error(L, "load_toml: cannot read '%s'", resolved);
    if (len > LUA_TOML_MAX_BYTES) {
        SDL_free(contents);
        return luaL_error(L, "load_toml: '%s' exceeds %d bytes",
                          resolved, (int)LUA_TOML_MAX_BYTES);
    }

    g->doc = toml_parse_named(contents, (int)len, resolved);
    SDL_free(contents);
    g->active = true;

    if (!g->doc.ok) {
        char errmsg[240];
        SDL_strlcpy(errmsg, g->doc.errmsg, sizeof errmsg);
        toml_free(g->doc);
        g->active = false;
        return luaL_error(L, "load_toml '%s': %s", raw_path, errmsg);
    }

    push_toml_datum(L, g->doc.toptab, 0);
    toml_free(g->doc);
    g->active = false;
    lua_remove(L, -2);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Custom statusbar Lua modules (`termica.statusbar.*`)                      */
/* ------------------------------------------------------------------------- */

static bool is_valid_bar_ident(const char *s)
{
    size_t i = 0;
    if (!s || !s[0])
        return false;
    for (; s[i]; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok || i >= 63)
            return false;
    }
    return true;
}

static bool ident_equals_ci(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (ca == '-') ca = '_';
        if (cb == '-') cb = '_';
        if (ca != cb)
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool strict_bar_style(const char *text)
{
    const char *p = text ? text : "";
    while (*p) {
        char token[64];
        size_t n = 0;
        StatusbarStyle st;
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        while (*p && *p != ' ') {
            if (n + 1 >= sizeof token)
                return false;
            token[n++] = *p++;
        }
        token[n] = '\0';
        if (!statusbar_style_parse(token, &st))
            return false;
    }
    return true;
}

static int find_or_create_custom_slot(LuaEngine *engine, const char *name)
{
    if (!engine || !is_valid_bar_ident(name))
        return -1;
    for (int i = 0; i < engine->custom_count; i++) {
        if (ident_equals_ci(engine->custom_modules[i].defaults.name, name))
            return i;
    }
    if (engine->custom_count >= STATUSBAR_MAX_CUSTOM)
        return -1;
    int slot = engine->custom_count++;
    LuaCustomBarModule *m = &engine->custom_modules[slot];
    memset(m, 0, sizeof *m);
    SDL_strlcpy(m->defaults.name, name, sizeof m->defaults.name);
    snprintf(m->defaults.format, sizeof m->defaults.format, "%s",
             "[$symbol$value]($style)");
    snprintf(m->defaults.style_warning, sizeof m->defaults.style_warning, "%s",
             "fg:#e0af68");
    snprintf(m->defaults.style_critical, sizeof m->defaults.style_critical, "%s",
             "fg:#f7768e bold");
    m->defaults.display = STATUSBAR_DISPLAY_BOTH;
    m->update_ref = LUA_NOREF;
    m->interval_ms = LUA_CUSTOM_DEF_INTERVAL_MS;
    m->on_change = true;
    m->dirty = true;

    memset(&engine->custom_values[slot], 0, sizeof engine->custom_values[slot]);
    SDL_strlcpy(engine->custom_values[slot].name, name,
                sizeof engine->custom_values[slot].name);
    return slot;
}

static bool scalar_to_buf(lua_State *L, int idx, char *out, size_t cap)
{
    int t = lua_type(L, idx);
    if (t == LUA_TSTRING) {
        size_t len = 0;
        const char *s = lua_tolstring(L, idx, &len);
        if (!s || memchr(s, '\0', len))
            return false;
        if (len >= cap)
            len = cap - 1;
        memcpy(out, s, len);
        out[len] = '\0';
        return true;
    }
    if (t == LUA_TNUMBER) {
        if (lua_isinteger(L, idx)) {
            snprintf(out, cap, "%lld", (long long)lua_tointeger(L, idx));
            return true;
        }
        double d = lua_tonumber(L, idx);
        if (!isfinite(d))
            return false;
        snprintf(out, cap, "%.1f", d);
        return true;
    }
    return false;
}

static bool parse_custom_value(lua_State *L, int idx, const char *name,
                               StatusbarCustomValue *out)
{
    int abs_idx = lua_absindex(L, idx);
    int t = lua_type(L, abs_idx);

    memset(out, 0, sizeof *out);
    SDL_strlcpy(out->name, name, sizeof out->name);

    if (t == LUA_TNIL || (t == LUA_TBOOLEAN && !lua_toboolean(L, abs_idx))) {
        out->active = false;
        return true;
    }
    if (t == LUA_TSTRING || t == LUA_TNUMBER) {
        if (!scalar_to_buf(L, abs_idx, out->value, sizeof out->value))
            return false;
        out->active = out->value[0] != '\0';
        return true;
    }
    if (t != LUA_TTABLE)
        return false;

    lua_getfield(L, abs_idx, "symbol");
    if (!lua_isnil(L, -1)) {
        if (scalar_to_buf(L, -1, out->symbol, sizeof out->symbol))
            out->has_symbol = true;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "style");
    if (lua_type(L, -1) == LUA_TSTRING) {
        const char *st = lua_tostring(L, -1);
        if (st && st[0] && statusbar_style_parse(st, &out->parsed_override))
            out->has_style_override = true;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "severity");
    if (lua_type(L, -1) == LUA_TSTRING) {
        const char *sev = lua_tostring(L, -1);
        if (ident_equals_ci(sev, "warn") || ident_equals_ci(sev, "warning"))
            out->severity = 1;
        else if (ident_equals_ci(sev, "crit") || ident_equals_ci(sev, "critical") ||
                 ident_equals_ci(sev, "error"))
            out->severity = 2;
    } else if (lua_isinteger(L, -1)) {
        lua_Integer sv = lua_tointeger(L, -1);
        if (sv >= 0 && sv <= 2)
            out->severity = (int)sv;
    }
    lua_pop(L, 1);

    /* Optional usage fields (`used`, `total`, `free`, `remaining`, `percentage`, `quantity`). */
    bool has_num_total = false;
    double num_total = 0.0, num_used = -1.0, num_rem = -1.0;
    bool bytes_mode = false;

    lua_getfield(L, abs_idx, "bytes");
    if (lua_type(L, -1) == LUA_TBOOLEAN)
        bytes_mode = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "total");
    if (lua_type(L, -1) == LUA_TNUMBER) {
        num_total = lua_tonumber(L, -1);
        has_num_total = isfinite(num_total) && num_total > 0.0;
    }
    scalar_to_buf(L, -1, out->usage.total, sizeof out->usage.total);
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "used");
    if (lua_type(L, -1) == LUA_TNUMBER) {
        double d = lua_tonumber(L, -1);
        if (isfinite(d) && d >= 0.0)
            num_used = d;
    }
    scalar_to_buf(L, -1, out->usage.used, sizeof out->usage.used);
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "free");
    scalar_to_buf(L, -1, out->usage.free, sizeof out->usage.free);
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "remaining");
    if (lua_type(L, -1) == LUA_TNUMBER) {
        double d = lua_tonumber(L, -1);
        if (isfinite(d) && d >= 0.0)
            num_rem = d;
    }
    if (!out->usage.free[0])
        scalar_to_buf(L, -1, out->usage.free, sizeof out->usage.free);
    lua_pop(L, 1);

    if (bytes_mode && has_num_total && num_used >= 0.0 && num_used <= num_total) {
        uint64_t u = (uint64_t)num_used;
        uint64_t tot = (uint64_t)num_total;
        uint64_t avail = num_rem >= 0.0 && num_rem <= num_total
                             ? (uint64_t)num_rem
                             : (tot - u);
        statusbar_usage(&out->usage, u, tot, avail);
        out->has_usage = out->usage.value[0] != '\0';
    } else if (has_num_total && (num_used >= 0.0 || num_rem >= 0.0)) {
        double primary = (num_rem >= 0.0) ? num_rem : num_used;
        double pct = (primary / num_total) * 100.0;
        if (pct < 0.0) pct = 0.0;
        if (pct > 100.0) pct = 100.0;
        if (num_rem >= 0.0 && num_used < 0.0) {
            double u = num_total - num_rem;
            if (u < 0.0) u = 0.0;
            snprintf(out->usage.used, sizeof out->usage.used, "%.0f", u);
        } else if (num_used >= 0.0 && !out->usage.free[0]) {
            double f = num_total - num_used;
            if (f < 0.0) f = 0.0;
            snprintf(out->usage.free, sizeof out->usage.free, "%.0f", f);
        }
        snprintf(out->usage.quantity, sizeof out->usage.quantity, "%.0f/%.0f",
                 primary, num_total);
        snprintf(out->usage.percentage, sizeof out->usage.percentage, "%.0f%%",
                 pct);
        snprintf(out->usage.value, sizeof out->usage.value, "%s (%s)",
                 out->usage.quantity, out->usage.percentage);
        out->has_usage = true;
    }

    lua_getfield(L, abs_idx, "percentage");
    if (lua_type(L, -1) == LUA_TNUMBER) {
        double p = lua_tonumber(L, -1);
        if (isfinite(p)) {
            double rounded = round(p);
            if (fabs(p - rounded) < 0.05)
                snprintf(out->usage.percentage, sizeof out->usage.percentage,
                         "%.0f%%", rounded);
            else
                snprintf(out->usage.percentage, sizeof out->usage.percentage,
                         "%.1f%%", p);
            out->has_usage = true;
        }
    } else if (lua_type(L, -1) == LUA_TSTRING) {
        if (scalar_to_buf(L, -1, out->usage.percentage,
                          sizeof out->usage.percentage) &&
            out->usage.percentage[0])
            out->has_usage = true;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "quantity");
    if (!lua_isnil(L, -1)) {
        if (scalar_to_buf(L, -1, out->usage.quantity,
                          sizeof out->usage.quantity) &&
            out->usage.quantity[0])
            out->has_usage = true;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "value");
    if (!lua_isnil(L, -1))
        scalar_to_buf(L, -1, out->value, sizeof out->value);
    lua_pop(L, 1);

    if (out->has_usage && !out->usage.value[0]) {
        if (out->value[0]) {
            SDL_strlcpy(out->usage.value, out->value, sizeof out->usage.value);
        } else if (out->usage.quantity[0] && out->usage.percentage[0]) {
            snprintf(out->usage.value, sizeof out->usage.value, "%s (%s)",
                     out->usage.quantity, out->usage.percentage);
        } else if (out->usage.quantity[0]) {
            SDL_strlcpy(out->usage.value, out->usage.quantity,
                        sizeof out->usage.value);
        } else if (out->usage.percentage[0]) {
            SDL_strlcpy(out->usage.value, out->usage.percentage,
                        sizeof out->usage.value);
        }
    } else if (out->has_usage && out->value[0]) {
        SDL_strlcpy(out->usage.value, out->value, sizeof out->usage.value);
    }

    if (!out->value[0] && out->has_usage && out->usage.value[0])
        SDL_strlcpy(out->value, out->usage.value, sizeof out->value);

    out->active = out->value[0] != '\0' ||
                  (out->has_symbol && out->symbol[0] != '\0') ||
                  (out->has_usage && out->usage.value[0] != '\0');
    return true;
}

static bool read_strict_string(lua_State *L, int idx, const char **out_ptr,
                               size_t *out_len);

static bool configure_custom_slot_from_table(LuaEngine *engine, lua_State *L,
                                             int opts_idx, const char *name,
                                             char *err, size_t err_cap)
{
    int abs_idx = lua_absindex(L, opts_idx);
    int slot = find_or_create_custom_slot(engine, name);
    if (slot < 0) {
        set_error(err, err_cap, "invalid or too many custom statusbar modules");
        return false;
    }
    LuaCustomBarModule *m = &engine->custom_modules[slot];

    lua_getfield(L, abs_idx, "format");
    if (!lua_isnil(L, -1)) {
        const char *s = nullptr;
        size_t len = 0;
        if (!read_strict_string(L, -1, &s, &len) || len >= sizeof m->defaults.format) {
            lua_pop(L, 1);
            set_error(err, err_cap, "invalid custom module format");
            return false;
        }
        memcpy(m->defaults.format, s, len + 1);
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "symbol");
    if (!lua_isnil(L, -1)) {
        const char *s = nullptr;
        size_t len = 0;
        if (!read_strict_string(L, -1, &s, &len) || len >= sizeof m->defaults.symbol) {
            lua_pop(L, 1);
            set_error(err, err_cap, "invalid custom module symbol");
            return false;
        }
        memcpy(m->defaults.symbol, s, len + 1);
    }
    lua_pop(L, 1);

    const char *style_keys[] = { "style", "style_warning", "style_critical" };
    char *style_dsts[] = { m->defaults.style, m->defaults.style_warning,
                           m->defaults.style_critical };
    size_t style_caps[] = { sizeof m->defaults.style,
                            sizeof m->defaults.style_warning,
                            sizeof m->defaults.style_critical };
    for (int k = 0; k < 3; k++) {
        lua_getfield(L, abs_idx, style_keys[k]);
        if (!lua_isnil(L, -1)) {
            const char *s = nullptr;
            size_t len = 0;
            if (!read_strict_string(L, -1, &s, &len) || len >= style_caps[k] ||
                !strict_bar_style(s)) {
                lua_pop(L, 1);
                set_error(err, err_cap, "invalid custom module style");
                return false;
            }
            memcpy(style_dsts[k], s, len + 1);
        }
        lua_pop(L, 1);
    }

    lua_getfield(L, abs_idx, "display");
    if (!lua_isnil(L, -1)) {
        const char *s = nullptr;
        if (!read_strict_string(L, -1, &s, nullptr)) {
            lua_pop(L, 1);
            set_error(err, err_cap, "invalid custom module display");
            return false;
        }
        if (ident_equals_ci(s, "both"))
            m->defaults.display = STATUSBAR_DISPLAY_BOTH;
        else if (ident_equals_ci(s, "percent") || ident_equals_ci(s, "percentage"))
            m->defaults.display = STATUSBAR_DISPLAY_PERCENT;
        else if (ident_equals_ci(s, "quantity") || ident_equals_ci(s, "quantities"))
            m->defaults.display = STATUSBAR_DISPLAY_QUANTITY;
        else {
            lua_pop(L, 1);
            set_error(err, err_cap, "invalid custom module display");
            return false;
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "interval_ms");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TNUMBER || !lua_isinteger(L, -1)) {
            lua_pop(L, 1);
            set_error(err, err_cap, "custom module interval_ms must be an integer");
            return false;
        }
        lua_Integer iv = lua_tointeger(L, -1);
        if (iv < 0 || iv > 86'400'000) {
            lua_pop(L, 1);
            set_error(err, err_cap, "custom module interval_ms out of range");
            return false;
        }
        if (iv == 0)
            m->interval_ms = 0;
        else if (iv < (lua_Integer)LUA_CUSTOM_MIN_INTERVAL_MS)
            m->interval_ms = LUA_CUSTOM_MIN_INTERVAL_MS;
        else
            m->interval_ms = (uint32_t)iv;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "on_change");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TBOOLEAN) {
            lua_pop(L, 1);
            set_error(err, err_cap, "custom module on_change must be a boolean");
            return false;
        }
        m->on_change = lua_toboolean(L, -1) != 0;
    }
    lua_pop(L, 1);

    lua_getfield(L, abs_idx, "update");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TFUNCTION) {
            lua_pop(L, 1);
            set_error(err, err_cap, "custom module update must be a function");
            return false;
        }
        if (m->update_ref != LUA_NOREF)
            luaL_unref(L, LUA_REGISTRYINDEX, m->update_ref);
        m->update_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        m->disabled = false;
        m->dirty = true;
    } else {
        lua_pop(L, 1);
    }

    lua_getfield(L, abs_idx, "value");
    if (!lua_isnil(L, -1)) {
        StatusbarCustomValue init_val;
        if (!parse_custom_value(L, -1, m->defaults.name, &init_val)) {
            lua_pop(L, 1);
            set_error(err, err_cap, "invalid custom module initial value");
            return false;
        }
        engine->custom_values[slot] = init_val;
        engine->statusbar_dirty = true;
        engine->statusbar_value_changed = true;
    }
    lua_pop(L, 1);

    return true;
}

static int l_statusbar_register(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *name = luaL_checkstring(L, 1);
    char err[128] = "";

    if (!is_valid_bar_ident(name))
        return luaL_error(L, "statusbar.register: invalid module name '%s'", name);

    if (lua_type(L, 2) == LUA_TFUNCTION) {
        int slot = find_or_create_custom_slot(engine, name);
        if (slot < 0)
            return luaL_error(L, "statusbar.register: maximum (%d) custom modules reached",
                              STATUSBAR_MAX_CUSTOM);
        LuaCustomBarModule *m = &engine->custom_modules[slot];
        if (m->update_ref != LUA_NOREF)
            luaL_unref(L, LUA_REGISTRYINDEX, m->update_ref);
        lua_pushvalue(L, 2);
        m->update_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        m->disabled = false;
        m->dirty = true;
        engine->statusbar_dirty = true;
        return 0;
    }

    luaL_checktype(L, 2, LUA_TTABLE);
    if (!configure_custom_slot_from_table(engine, L, 2, name, err, sizeof err))
        return luaL_error(L, "statusbar.register '%s': %s", name, err);
    engine->statusbar_dirty = true;
    return 0;
}

static int l_statusbar_set(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *name = luaL_checkstring(L, 1);
    StatusbarCustomValue next;

    if (!is_valid_bar_ident(name))
        return luaL_error(L, "statusbar.set: invalid module name '%s'", name);
    int slot = find_or_create_custom_slot(engine, name);
    if (slot < 0)
        return luaL_error(L, "statusbar.set: maximum (%d) custom modules reached",
                          STATUSBAR_MAX_CUSTOM);
    if (lua_gettop(L) < 2)
        lua_pushnil(L);
    if (!parse_custom_value(L, 2, engine->custom_modules[slot].defaults.name, &next))
        return luaL_error(L, "statusbar.set '%s': invalid value", name);
    if (memcmp(&engine->custom_values[slot], &next, sizeof next) != 0) {
        engine->custom_values[slot] = next;
        engine->statusbar_dirty = true;
        engine->statusbar_value_changed = true;
    }
    return 0;
}

static int l_statusbar_refresh(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    if (!engine)
        return 0;
    if (lua_isnoneornil(L, 1)) {
        for (int i = 0; i < engine->custom_count; i++)
            engine->custom_modules[i].dirty = true;
        engine->statusbar_dirty = true;
        return 0;
    }
    const char *name = luaL_checkstring(L, 1);
    for (int i = 0; i < engine->custom_count; i++) {
        if (ident_equals_ci(engine->custom_modules[i].defaults.name, name)) {
            engine->custom_modules[i].dirty = true;
            engine->statusbar_dirty = true;
            break;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Non-blocking background subprocesses (`termica.spawn_async`)              */
/* ------------------------------------------------------------------------- */

static void async_proc_append_output(LuaAsyncProc *job, const char *data, size_t n)
{
    if (!job || !data || n == 0 || job->len >= LUA_ASYNC_MAX_STDOUT)
        return;
    if (n > LUA_ASYNC_MAX_STDOUT - job->len)
        n = LUA_ASYNC_MAX_STDOUT - job->len;
    size_t needed = job->len + n + 1u;
    if (needed > job->cap) {
        size_t next_cap = job->cap ? job->cap * 2u : 512u;
        while (next_cap < needed)
            next_cap *= 2u;
        if (next_cap > LUA_ASYNC_MAX_STDOUT + 1u)
            next_cap = LUA_ASYNC_MAX_STDOUT + 1u;
        char *np = (char *)realloc(job->buf, next_cap);
        if (!np)
            return;
        job->buf = np;
        job->cap = next_cap;
    }
    memcpy(job->buf + job->len, data, n);
    job->len += n;
    job->buf[job->len] = '\0';
}

static void async_proc_drain_stdout(LuaAsyncProc *job)
{
    if (!job || !job->proc)
        return;
    SDL_PropertiesID props = SDL_GetProcessProperties(job->proc);
    SDL_IOStream *io = props
        ? (SDL_IOStream *)SDL_GetPointerProperty(props, SDL_PROP_PROCESS_STDOUT_POINTER, nullptr)
        : nullptr;
    if (!io)
        return;
    char chunk[4096];
    for (;;) {
        size_t got = SDL_ReadIO(io, chunk, sizeof chunk);
        if (got == 0)
            break;
        async_proc_append_output(job, chunk, got);
    }
}

static int l_termica_spawn_async(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *argv[LUA_ASYNC_MAX_ARGS + 1] = {};
    const char *cwd = nullptr;
    uint32_t timeout_ms = LUA_ASYNC_DEF_TIMEOUT_MS;
    int cb_idx = 2;

    if (!engine)
        return luaL_error(L, "spawn_async: unavailable Lua engine");
    luaL_checktype(L, 1, LUA_TTABLE);

    if (lua_type(L, 2) == LUA_TTABLE) {
        cb_idx = 3;
        lua_getfield(L, 2, "timeout_ms");
        if (!lua_isnil(L, -1)) {
            lua_Integer t = luaL_checkinteger(L, -1);
            if (t < 500)
                timeout_ms = 500u;
            else if (t > (lua_Integer)LUA_ASYNC_MAX_TIMEOUT_MS)
                timeout_ms = LUA_ASYNC_MAX_TIMEOUT_MS;
            else
                timeout_ms = (uint32_t)t;
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "cwd");
        if (lua_type(L, -1) == LUA_TSTRING)
            cwd = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    luaL_checktype(L, cb_idx, LUA_TFUNCTION);

    lua_Integer argc = (lua_Integer)lua_rawlen(L, 1);
    if (argc < 1 || argc > LUA_ASYNC_MAX_ARGS)
        return luaL_error(L, "spawn_async: argv must have 1..%d string arguments",
                          LUA_ASYNC_MAX_ARGS);
    for (lua_Integer i = 1; i <= argc; i++) {
        lua_rawgeti(L, 1, i);
        const char *arg = nullptr;
        size_t alen = 0;
        if (!read_strict_string(L, -1, &arg, &alen) ||
            (i == 1 && alen == 0)) {
            lua_pop(L, 1);
            return luaL_error(L, "spawn_async: invalid argv[%d]", (int)i);
        }
        argv[i - 1] = arg;
        lua_pop(L, 1);
    }
    argv[argc] = nullptr;

    int slot = -1;
    for (int i = 0; i < LUA_MAX_ASYNC_PROCS; i++) {
        if (!engine->async_procs[i].proc) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "too many concurrent async processes");
        return 2;
    }

    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, SDL_GetError());
        return 2;
    }
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)argv);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    if (cwd && cwd[0])
        SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, cwd);

    SDL_Process *proc = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!proc) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, SDL_GetError());
        return 2;
    }

    LuaAsyncProc *job = &engine->async_procs[slot];
    free(job->buf);
    job->buf = nullptr;
    job->len = 0;
    job->cap = 0;
    if (job->cb_ref != 0 && job->cb_ref != LUA_NOREF)
        luaL_unref(L, LUA_REGISTRYINDEX, job->cb_ref);
    lua_pushvalue(L, cb_idx);
    job->cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    job->proc = proc;
    job->start_ms = SDL_GetTicks() ? SDL_GetTicks() : 1u;
    job->timeout_ms = timeout_ms;
    engine->active_async_count++;

    lua_pushboolean(L, 1);
    return 1;
}

static void pump_async_procs(LuaEngine *engine, uint64_t now_ms)
{
    if (!engine || !engine->L || engine->active_async_count <= 0)
        return;
    lua_State *L = engine->L;

    for (int i = 0; i < LUA_MAX_ASYNC_PROCS; i++) {
        LuaAsyncProc *job = &engine->async_procs[i];
        if (!job->proc)
            continue;

        async_proc_drain_stdout(job);

        int exit_code = -1;
        bool exited = SDL_WaitProcess(job->proc, false, &exit_code);
        bool timed_out = false;
        if (!exited && now_ms >= job->start_ms &&
            now_ms - job->start_ms >= job->timeout_ms) {
            timed_out = true;
            (void)SDL_KillProcess(job->proc, true);
            (void)SDL_WaitProcess(job->proc, false, &exit_code);
            exited = true;
            exit_code = -1;
        }
        if (!exited)
            continue;

        async_proc_drain_stdout(job);
        SDL_DestroyProcess(job->proc);
        job->proc = nullptr;
        if (engine->active_async_count > 0)
            engine->active_async_count--;

        int cb_ref = job->cb_ref;
        job->cb_ref = LUA_NOREF;
        if (cb_ref == 0 || cb_ref == LUA_NOREF) {
            free(job->buf);
            job->buf = nullptr;
            job->len = 0;
            job->cap = 0;
            continue;
        }

        lua_rawgeti(L, LUA_REGISTRYINDEX, cb_ref);
        luaL_unref(L, LUA_REGISTRYINDEX, cb_ref);
        if (lua_type(L, -1) != LUA_TFUNCTION) {
            lua_pop(L, 1);
            free(job->buf);
            job->buf = nullptr;
            job->len = 0;
            job->cap = 0;
            continue;
        }

        lua_pushinteger(L, (lua_Integer)exit_code);
        lua_pushlstring(L, job->buf ? job->buf : "", job->len);
        free(job->buf);
        job->buf = nullptr;
        job->len = 0;
        job->cap = 0;
        lua_pushboolean(L, timed_out ? 1 : 0);

        begin_budget(engine, LUA_HOOK_BUDGET_NS);
        int status = lua_pcall(L, 3, 0, 0);
        end_budget(engine);
        if (status != LUA_OK) {
            const char *err = lua_tostring(L, -1);
            fprintf(stderr, "lua spawn_async callback: %s\n", err ? err : "error");
            lua_pop(L, 1);
        }
    }
}

static int l_termica_mkdir(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    const char *raw = luaL_checkstring(L, 1);
    char resolved[512];

    if (!raw[0] || !resolve_toml_load_path(engine, raw, resolved, sizeof resolved)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, SDL_CreateDirectory(resolved) ? 1 : 0);
    return 1;
}

static void push_color_scheme_table(lua_State *L, const ColorScheme *scheme,
                                    const ThemeMeta *meta)
{
    char hex[16];

    lua_newtable(L);

    lua_pushstring(L, scheme->scheme_name);
    lua_setfield(L, -2, "scheme");

    if (meta) {
        lua_pushstring(L, meta->id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, meta->name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, meta->author);
        lua_setfield(L, -2, "author");
        lua_pushstring(L, meta->variant);
        lua_setfield(L, -2, "variant");
        lua_pushstring(L, meta->source_path);
        lua_setfield(L, -2, "path");
    }

    colors_format_hex(scheme->foreground, hex, sizeof hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "foreground");

    colors_format_hex(scheme->background, hex, sizeof hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "background");

    colors_format_hex(scheme->cursor, hex, sizeof hex);
    lua_pushstring(L, hex);
    lua_setfield(L, -2, "cursor");

    if (scheme->has_selection_fg) {
        colors_format_hex(scheme->selection_fg, hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_setfield(L, -2, "selection_foreground");
    }
    if (scheme->has_selection_bg) {
        colors_format_hex(scheme->selection_bg, hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_setfield(L, -2, "selection_background");
    }
    if (scheme->has_accent) {
        colors_format_hex(scheme->accent, hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_setfield(L, -2, "accent");
    }

    lua_createtable(L, 16, 0);
    for (int i = 0; i < 16; i++) {
        colors_format_hex(scheme->palette[i], hex, sizeof hex);
        lua_pushstring(L, hex);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "palette");
}

static void push_color_preset_table(lua_State *L, const char *name)
{
    ColorScheme scheme = {};
    colors_preset(&scheme, name);
    push_color_scheme_table(L, &scheme, nullptr);
}

static int l_themes_dirs(lua_State *L)
{
    char dirs[THEME_MAX_DIRS][512];
    int count = theme_search_dirs(dirs, THEME_MAX_DIRS);

    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        lua_pushstring(L, dirs[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int l_themes_list(lua_State *L)
{
    ThemeMeta *items = (ThemeMeta *)calloc((size_t)THEME_MAX_LIST, sizeof *items);
    if (!items)
        return luaL_error(L, "out of memory listing themes");
    int count = theme_list(items, THEME_MAX_LIST);

    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        lua_createtable(L, 0, 5);
        lua_pushstring(L, items[i].id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, items[i].name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, items[i].author);
        lua_setfield(L, -2, "author");
        lua_pushstring(L, items[i].variant);
        lua_setfield(L, -2, "variant");
        lua_pushstring(L, items[i].source_path);
        lua_setfield(L, -2, "path");
        lua_rawseti(L, -2, i + 1);
    }
    free(items);
    return 1;
}

static int l_themes_load(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    ColorScheme scheme = {};
    ThemeMeta meta = {};
    char err[256] = "";

    if (!theme_load(name, &scheme, &meta, err, sizeof err)) {
        lua_pushnil(L);
        lua_pushstring(L, err[0] ? err : "failed to load theme");
        return 2;
    }
    push_color_scheme_table(L, &scheme, &meta);
    return 1;
}

static int luaopen_termica(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);

    static const luaL_Reg funcs[] = {
        { "on",                             l_termica_on },
        { "add_to_config_reload_watch_list", l_termica_add_watch },
        { "_track_module",                  l_termica_add_watch },
        { "parse_toml",                     l_termica_parse_toml },
        { "load_toml",                      l_termica_load_toml },
        { "spawn_async",                    l_termica_spawn_async },
        { "mkdir",                          l_termica_mkdir },
        { "toast",                          l_termica_toast },
        { "log_info",                       l_termica_log_info },
        { "log_warn",                       l_termica_log_warn },
        { "log_error",                      l_termica_log_error },
        { "reload_config",                  l_termica_reload_config },
        { "set_opacity",                    l_termica_set_opacity },
        { "set_backdrop",                   l_termica_set_backdrop },
        { "set_font_size",                  l_termica_set_font_size },
        { "set_theme",                      l_termica_set_theme },
        { "get_theme",                      l_termica_get_theme },
        { "preview_theme",                  l_termica_preview_theme },
        { "list_themes",                    l_termica_list_themes },
        { "get_appearance",                 l_termica_get_appearance },
        { "tr",                             l_termica_tr },
        { "language",                       l_termica_language },
        { "cycle_theme",                    l_termica_cycle_theme },
        { "toggle_tab_bar",                 l_termica_toggle_tab_bar },
        { "agent_ledger",                   l_termica_agent_ledger },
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
    lua_pushstring(L, "0.3.1");
#endif
    lua_setfield(L, -2, "version");

    lua_newtable(L);
    push_color_preset_table(L, "dark");
    lua_setfield(L, -2, "dark");
    push_color_preset_table(L, "light");
    lua_setfield(L, -2, "light");
    lua_setfield(L, -2, "color_presets");

    static const luaL_Reg statusbar_funcs[] = {
        { "register", l_statusbar_register },
        { "set",      l_statusbar_set },
        { "refresh",  l_statusbar_refresh },
        { nullptr, nullptr }
    };
    luaL_newlib(L, statusbar_funcs);
    lua_setfield(L, -2, "statusbar");

    static const luaL_Reg theme_funcs[] = {
        { "list", l_themes_list },
        { "load", l_themes_load },
        { "dirs", l_themes_dirs },
        { nullptr, nullptr }
    };
    luaL_newlib(L, theme_funcs);
    lua_setfield(L, -2, "themes");

    if (luaL_loadbuffer(L, (const char *)TERMICA_INIT_LUA,
                        sizeof TERMICA_INIT_LUA, "@termica_init.lua") != LUA_OK) {
        return lua_error(L);
    }
    lua_pushvalue(L, -2); /* pass `termica` module table as `...` */
    lua_call(L, 1, 0);

    lua_ui_register(L, engine);
    lua_serial_register(L);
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

static LuaPaneProxy *check_pane_proxy(lua_State *L, int idx)
{
    LuaPaneProxy *p = (LuaPaneProxy *)luaL_checkudata(L, idx, LUA_PANE_MT);
    if (!p->alive || !p->app || !app_has_session(p->app, p->session))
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
    if (app->backdrop != WINDOW_BACKDROP_PANEL)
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

static int l_win_set_theme(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    const char *name = luaL_checkstring(L, 2);
    char err[256] = "";

    if (!app_apply_theme(app, name, err, sizeof err)) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, err[0] ? err : "failed to apply theme");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_win_get_theme(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    lua_pushstring(L, app->settings.colors.scheme_name);
    return 1;
}

static int l_win_cycle_theme(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    int delta = lua_isnoneornil(L, 2) ? 1 : (int)luaL_checkinteger(L, 2);
    app_cycle_theme(app, delta);
    lua_pushstring(L, app->settings.colors.scheme_name);
    return 1;
}

/* IP-006: the highest attention reason as a string, or nil. */
static void push_attention(lua_State *L, uint8_t reasons)
{
    const char *name = attention_name(reasons);

    if (name)
        lua_pushstring(L, name);
    else
        lua_pushnil(L);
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
        Session *s = app_session_by_tab_id(app, tab_id, NULL);
        if (s) {
            lua_getfield(L, 2, "user_vars");
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING &&
                    lua_type(L, -1) == LUA_TSTRING) {
                    app_set_session_user_var(app, s, lua_tostring(L, -2), lua_tostring(L, -1));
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
    lua_pushboolean(L, id > 0 && app_focus_tab_id(app, (uint64_t)id));
    return 1;
}

static LuaPaneProxy *push_pane_proxy(lua_State *L, App *app, Session *session);

/* IP-108: window:pending_attention() -> { { pane, reason, waited_ms }, ... }
 * in the order next_attention visits them. seen is true for a pane whose
 * program is still blocked after its attention was cleared. */
static int l_win_pending_attention(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    AppPendingAttention items[LAYOUT_MAX_PANES];
    int count = app_pending_attention(app, items, LAYOUT_MAX_PANES);
    int n = 0;

    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        Pane *pane = layout_find_pane(&app->layout, items[i].pane_id);
        const char *reason = attention_name(items[i].reason);

        if (!pane || !pane->session)
            continue;
        lua_createtable(L, 0, 3);
        push_pane_proxy(L, app, pane->session);
        lua_setfield(L, -2, "pane");
        lua_pushstring(L, reason ? reason : "blocked");
        lua_setfield(L, -2, "reason");
        lua_pushboolean(L, reason == nullptr);
        lua_setfield(L, -2, "seen");
        lua_pushinteger(L, (lua_Integer)items[i].waited_ms);
        lua_setfield(L, -2, "waited_ms");
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

/* IP-306: a request as Lua sees it. Times are wall clock ms. */
static void push_approval(lua_State *L, const ApprovalRequest *r)
{
    SDL_Time now = 0;
    int64_t offset;

    (void)SDL_GetCurrentTime(&now);
    offset = (int64_t)(now / 1000000) - (int64_t)SDL_GetTicks();
    lua_createtable(L, 0, 12);
    lua_pushinteger(L, (lua_Integer)r->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, approvals_kind_name(r->kind));
    lua_setfield(L, -2, "kind");
    lua_pushstring(L, approvals_source_name(r->source));
    lua_setfield(L, -2, "source");
    lua_pushstring(L, r->agent);
    lua_setfield(L, -2, "agent");
    lua_pushinteger(L, (lua_Integer)r->origin_tab);
    lua_setfield(L, -2, "origin_tab");
    lua_pushinteger(L, (lua_Integer)r->target_tab);
    lua_setfield(L, -2, "target_tab");
    lua_pushstring(L, r->cwd);
    lua_setfield(L, -2, "cwd");
    lua_pushlstring(L, r->command, r->command_len);
    lua_setfield(L, -2, "command");
    lua_pushstring(L, command_risk_level_name(r->risk.level));
    lua_setfield(L, -2, "risk");
    lua_pushinteger(L, (lua_Integer)((int64_t)r->created_ms + offset));
    lua_setfield(L, -2, "created_ms");
    lua_pushstring(L, approvals_state_name(r->state));
    lua_setfield(L, -2, "state");
    lua_pushstring(L, approvals_decided_by_name(r->decided_by));
    lua_setfield(L, -2, "decided_by");
}

/* window:approval_queue(): pending requests, oldest first. Read only: no
 * Lua function decides (ADR-029). */
static int l_win_approval_queue(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    const ApprovalRequest *items[APPROVALS_PENDING_MAX];
    int count = approvals_ui_pending_requests(app, items, APPROVALS_PENDING_MAX);

    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        push_approval(L, items[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int l_win_get_tabs(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    int tab_count = app_tab_count(app);
    int active_tab = app_tab_index(app);
    lua_createtable(L, tab_count, 0);
    for (int i = 0; i < tab_count; i++) {
        const Session *s = app_tab_session(app, i);
        const char *pwd = term_pwd(&s->term);
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, i + 1);
        lua_setfield(L, -2, "tab_index");
        lua_pushinteger(L, (lua_Integer)s->tab_id);
        lua_setfield(L, -2, "tab_id");
        lua_pushboolean(L, i == active_tab);
        lua_setfield(L, -2, "is_active");
        lua_pushstring(L, s->term.title);
        lua_setfield(L, -2, "title");
        lua_pushstring(L, pwd ? pwd : "");
        lua_setfield(L, -2, "cwd");
        lua_pushboolean(L, s->term.command_running);
        lua_setfield(L, -2, "command_running");
        push_attention(L, app_tab_attention(app, i));
        lua_setfield(L, -2, "attention");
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
    Session *s = id > 0 ? app_session_by_tab_id(app, (uint64_t)id, NULL) : NULL;
    if (!s) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (len > 0) {
        session_jump_to_bottom(s);
        session_send(s, text, len);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_win_close_tab(lua_State *L)
{
    LuaWindowProxy *p = check_window_proxy(L, 1);
    App *app = require_live_app(L, p);
    int index = app_tab_index(app);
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
    lua_pushinteger(L, app_tab_index(app) + 1);
    lua_setfield(L, -2, "active_tab");
    lua_pushinteger(L, app_tab_count(app));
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

static int l_pane_attention(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    push_attention(L, p->session->attention.reasons);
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
    bool ok = app_set_session_user_var(p->app, p->session, key, val);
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

/* IP-008: pane:export_text{format = "text"|"html", scope = "all"|"visible"|
 * "selection"}. Text by default, over the whole buffer; nil when the scope
 * holds nothing. */
static int l_pane_export_text(lua_State *L)
{
    static const char *const formats[] = { "text", "html", nullptr };
    static const char *const scopes[] = { "all", "visible", "selection", nullptr };
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    int format = 0, scope = 0;
    size_t len = 0;
    char *text;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "format");
        format = luaL_checkoption(L, -1, "text", formats);
        lua_getfield(L, 2, "scope");
        scope = luaL_checkoption(L, -1, "all", scopes);
        lua_pop(L, 2);
    }
    text = app_export_pane(p->app, p->session,
                           scope == 1 ? TERM_EXPORT_VISIBLE
                           : scope == 2 ? TERM_EXPORT_SELECTION : TERM_EXPORT_ALL,
                           format == 1 ? EXPORT_FORMAT_HTML : EXPORT_FORMAT_TEXT,
                           &len);
    if (text) {
        lua_pushlstring(L, text, len);
        free(text);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

/* IP-101: a pane's program status records as an array sorted by id. Each
 * entry is a fresh table, so scripts cannot change the stored records. */
static void push_program_status(lua_State *L, const Term *term)
{
    const ProgramStatus *ps = &term->program_status;
    int order[PROGRAM_STATUS_MAX];
    int count = program_status_sorted(ps, order);

    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        const ProgramStatusRecord *r = &ps->records[order[i]];
        const char *kind = program_status_kind_name(r->kind);

        lua_createtable(L, 0, 8);
        lua_pushstring(L, r->id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, program_status_app(ps, order[i]));
        lua_setfield(L, -2, "app");
        lua_pushstring(L, r->title);
        lua_setfield(L, -2, "title");
        lua_pushstring(L, r->message);
        lua_setfield(L, -2, "message");
        lua_pushstring(L, program_status_state_name(r->state));
        lua_setfield(L, -2, "state");
        if (kind) {
            lua_pushstring(L, kind);
            lua_setfield(L, -2, "kind");
        }
        if (r->progress >= 0) {
            lua_pushinteger(L, r->progress);
            lua_setfield(L, -2, "progress");
        }
        lua_pushinteger(L, (lua_Integer)r->updated_ms);
        lua_setfield(L, -2, "updated_ms");
        lua_rawseti(L, -2, i + 1);
    }
}

static int l_pane_program_status(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);

    push_program_status(L, &p->session->term);
    return 1;
}

/* IP-102: one command block as a table. */
static void push_block(lua_State *L, Term *term, const Block *block)
{
    static const char *const states[] = { "prompt", "input", "running", "done" };
    GhosttyTerminalScrollbar bar = { 0 };
    BlockRows rows;

    (void)term_scrollbar(term, &bar);
    lua_createtable(L, 0, 10);
    lua_pushinteger(L, (lua_Integer)block->id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, states[block->state]);
    lua_setfield(L, -2, "state");
    lua_pushstring(L, block->command);
    lua_setfield(L, -2, "command");
    if (block->has_exit) {
        lua_pushinteger(L, block->exit_code);
        lua_setfield(L, -2, "exit_code");
    }
    lua_pushboolean(L, block->folded);
    lua_setfield(L, -2, "folded");
    if (block->state == BLOCK_DONE && block->ended_ms >= block->started_ms) {
        lua_pushinteger(L, (lua_Integer)(block->ended_ms - block->started_ms));
        lua_setfield(L, -2, "duration_ms");
    }
    if (blocks_rows(block, bar.total, &rows)) {
        lua_pushinteger(L, (lua_Integer)(rows.last >= rows.output_first
                                             ? rows.last - rows.output_first + 1 : 0));
        lua_setfield(L, -2, "output_rows");
    }
}

static int l_pane_blocks(lua_State *L)
{
    LuaPaneProxy *p = check_pane_proxy(L, 1);
    TermBlocks *blocks = &p->session->term.blocks;
    int n = 0;

    lua_createtable(L, blocks->count, 0);
    for (int i = blocks->count - 1; i >= 0; i--) {
        const Block *block = blocks_newest(blocks, i);

        if (!block || block->state < BLOCK_RUNNING)
            continue;
        push_block(L, &p->session->term, block);
        lua_rawseti(L, -2, ++n);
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
        { "set_theme",        l_win_set_theme },
        { "get_theme",        l_win_get_theme },
        { "cycle_theme",      l_win_cycle_theme },
        { "new_tab",          l_win_new_tab },
        { "close_tab",        l_win_close_tab },
        { "activate_tab",     l_win_activate_tab },
        { "switch_tab",       l_win_activate_tab },
        { "focus_tab_by_id",  l_win_focus_tab_by_id },
        { "get_tabs",         l_win_get_tabs },
        { "pending_attention", l_win_pending_attention },
        { "approval_queue",   l_win_approval_queue },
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
    { "attention", l_pane_attention },
        { "get_dimensions",     l_pane_get_dimensions },
        { "get_tab_id",         l_pane_get_tab_id },
        { "get_user_vars",      l_pane_get_user_vars },
        { "get_user_var",       l_pane_get_user_var },
        { "set_user_var",       l_pane_set_user_var },
        { "get_selection",      l_pane_get_selection },
        { "get_visible_text",   l_pane_get_visible_text },
        { "export_text",        l_pane_export_text },
        { "program_status",     l_pane_program_status },
        { "blocks",             l_pane_blocks },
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

    if (luaL_newmetatable(L, LUA_TOML_GUARD_MT)) {
        lua_pushcfunction(L, l_toml_guard_gc);
        lua_setfield(L, -2, "__gc");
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
            } else if (strcmp(key, "cell_height") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER) {
                    set_error(err, cap, "invalid font.cell_height");
                    lua_pop(L, 2);
                    return false;
                }
                double n = lua_tonumber(L, -1);
                if (!isfinite(n) || n < 0.5 || n > 3.0) {
                    set_error(err, cap, "invalid font.cell_height");
                    lua_pop(L, 2);
                    return false;
                }
                s->cell_height = (float)n;
            } else if (strcmp(key, "cell_width") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER) {
                    set_error(err, cap, "invalid font.cell_width");
                    lua_pop(L, 2);
                    return false;
                }
                double n = lua_tonumber(L, -1);
                if (!isfinite(n) || n < 0.5 || n > 3.0) {
                    set_error(err, cap, "invalid font.cell_width");
                    lua_pop(L, 2);
                    return false;
                }
                s->cell_width = (float)n;
            } else if (strcmp(key, "rendering") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                SettingsFontRendering mode;
                if (!read_strict_string(L, -1, &str, &len) ||
                    !settings_parse_font_rendering(str, &mode)) {
                    set_error(err, cap, "invalid font.rendering");
                    lua_pop(L, 2);
                    return false;
                }
                s->font_rendering = mode;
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

static bool read_window_int(lua_State *L, double min_value, double max_value,
                            int *out)
{
    double n;

    if (!out || lua_type(L, -1) != LUA_TNUMBER)
        return false;
    n = lua_tonumber(L, -1);
    if (!isfinite(n) || n < min_value || n > max_value)
        return false;
    *out = (int)(n + 0.5);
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
            } else if (strcmp(key, "corner_radius") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER) {
                    set_error(err, cap, "invalid window.corner_radius");
                    lua_pop(L, 2);
                    return false;
                }
                double n = lua_tonumber(L, -1);
                if (!isfinite(n) || n < 0.0 || n > 48.0) {
                    set_error(err, cap, "invalid window.corner_radius");
                    lua_pop(L, 2);
                    return false;
                }
                s->corner_radius = (float)n;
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
            } else if (strcmp(key, "background_image") == 0) {
                int vtype = lua_type(L, -1);
                if (vtype == LUA_TBOOLEAN && !lua_toboolean(L, -1)) {
                    s->background_image[0] = '\0';
                } else if (vtype == LUA_TSTRING) {
                    const char *str = nullptr;
                    size_t len = 0;
                    if (!read_strict_string(L, -1, &str, &len) ||
                        len >= sizeof s->background_image) {
                        set_error(err, cap, "invalid window.background_image");
                        lua_pop(L, 2);
                        return false;
                    }
                    SDL_strlcpy(s->background_image, str, sizeof s->background_image);
                    if (s->background_image[0])
                        track_watched_path(engine_from_lua(L), s->background_image);
                } else if (vtype == LUA_TTABLE) {
                    lua_pushnil(L);
                    while (lua_next(L, -2) != 0) {
                        if (lua_type(L, -2) == LUA_TSTRING) {
                            const char *bkey = lua_tostring(L, -2);
                            if (strcmp(bkey, "path") == 0) {
                                const char *str = nullptr;
                                size_t len = 0;
                                if (!read_strict_string(L, -1, &str, &len) ||
                                    len >= sizeof s->background_image) {
                                    set_error(err, cap, "invalid window.background_image.path");
                                    lua_pop(L, 4);
                                    return false;
                                }
                                SDL_strlcpy(s->background_image, str,
                                            sizeof s->background_image);
                                if (s->background_image[0])
                                    track_watched_path(engine_from_lua(L),
                                                       s->background_image);
                            } else if (strcmp(bkey, "opacity") == 0) {
                                if (lua_type(L, -1) != LUA_TNUMBER) {
                                    set_error(err, cap, "invalid window.background_image.opacity");
                                    lua_pop(L, 4);
                                    return false;
                                }
                                double n = lua_tonumber(L, -1);
                                if (!isfinite(n) || n < 0.0 || n > 1.0) {
                                    set_error(err, cap, "invalid window.background_image.opacity");
                                    lua_pop(L, 4);
                                    return false;
                                }
                                s->background_image_opacity = (float)n;
                            } else if (strcmp(bkey, "fit") == 0) {
                                const char *str = nullptr;
                                SettingsBackgroundFit fit = SETTINGS_BG_FIT_COVER;
                                if (!read_strict_string(L, -1, &str, nullptr) ||
                                    !settings_parse_background_fit(str, &fit)) {
                                    set_error(err, cap, "invalid window.background_image.fit");
                                    lua_pop(L, 4);
                                    return false;
                                }
                                s->background_image_fit = fit;
                            } else if (strcmp(bkey, "align_x") == 0) {
                                if (lua_type(L, -1) == LUA_TNUMBER) {
                                    double n = lua_tonumber(L, -1);
                                    if (!isfinite(n) || n < 0.0 || n > 1.0) {
                                        set_error(err, cap, "invalid window.background_image.align_x");
                                        lua_pop(L, 4);
                                        return false;
                                    }
                                    s->background_image_align_x = (float)n;
                                } else if (lua_type(L, -1) == LUA_TSTRING) {
                                    const char *str = lua_tostring(L, -1);
                                    if (strcmp(str, "left") == 0)
                                        s->background_image_align_x = 0.0f;
                                    else if (strcmp(str, "center") == 0)
                                        s->background_image_align_x = 0.5f;
                                    else if (strcmp(str, "right") == 0)
                                        s->background_image_align_x = 1.0f;
                                    else {
                                        set_error(err, cap, "invalid window.background_image.align_x");
                                        lua_pop(L, 4);
                                        return false;
                                    }
                                } else {
                                    set_error(err, cap, "invalid window.background_image.align_x");
                                    lua_pop(L, 4);
                                    return false;
                                }
                            } else if (strcmp(bkey, "align_y") == 0) {
                                if (lua_type(L, -1) == LUA_TNUMBER) {
                                    double n = lua_tonumber(L, -1);
                                    if (!isfinite(n) || n < 0.0 || n > 1.0) {
                                        set_error(err, cap, "invalid window.background_image.align_y");
                                        lua_pop(L, 4);
                                        return false;
                                    }
                                    s->background_image_align_y = (float)n;
                                } else if (lua_type(L, -1) == LUA_TSTRING) {
                                    const char *str = lua_tostring(L, -1);
                                    if (strcmp(str, "top") == 0)
                                        s->background_image_align_y = 0.0f;
                                    else if (strcmp(str, "center") == 0)
                                        s->background_image_align_y = 0.5f;
                                    else if (strcmp(str, "bottom") == 0)
                                        s->background_image_align_y = 1.0f;
                                    else {
                                        set_error(err, cap, "invalid window.background_image.align_y");
                                        lua_pop(L, 4);
                                        return false;
                                    }
                                } else {
                                    set_error(err, cap, "invalid window.background_image.align_y");
                                    lua_pop(L, 4);
                                    return false;
                                }
                            }
                        }
                        lua_pop(L, 1);
                    }
                } else {
                    set_error(err, cap, "invalid window.background_image");
                    lua_pop(L, 2);
                    return false;
                }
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
            } else if (strcmp(key, "tab_shape") == 0) {
                SettingsTabShape shape;
                if (lua_type(L, -1) != LUA_TSTRING ||
                    !settings_parse_tab_shape(lua_tostring(L, -1), &shape)) {
                    set_error(err, cap, "invalid window.tab_shape");
                    lua_pop(L, 2);
                    return false;
                }
                s->tab_shape = shape;
            } else if (strcmp(key, "padding") == 0) {
                if (lua_type(L, -1) == LUA_TNUMBER) {
                    int all = 0;
                    if (!read_window_int(L, 0.0, 64.0, &all)) {
                        set_error(err, cap, "invalid window.padding");
                        lua_pop(L, 2);
                        return false;
                    }
                    s->padding_left = all;
                    s->padding_right = all;
                    s->padding_top = all;
                    s->padding_bottom = all;
                } else if (lua_type(L, -1) == LUA_TTABLE) {
                    lua_pushnil(L);
                    while (lua_next(L, -2) != 0) {
                        if (lua_type(L, -2) == LUA_TSTRING) {
                            const char *pkey = lua_tostring(L, -2);
                            int *target = nullptr;
                            if (strcmp(pkey, "left") == 0)
                                target = &s->padding_left;
                            else if (strcmp(pkey, "right") == 0)
                                target = &s->padding_right;
                            else if (strcmp(pkey, "top") == 0)
                                target = &s->padding_top;
                            else if (strcmp(pkey, "bottom") == 0 ||
                                     strcmp(pkey, "down") == 0)
                                target = &s->padding_bottom;
                            if (target && !read_window_int(L, 0.0, 64.0, target)) {
                                char msg[96];
                                SDL_snprintf(msg, sizeof msg, "invalid window.padding.%s", pkey);
                                set_error(err, cap, msg);
                                lua_pop(L, 4);
                                return false;
                            }
                        }
                        lua_pop(L, 1);
                    }
                } else {
                    set_error(err, cap, "invalid window.padding");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "pane_cards") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid window.pane_cards");
                    lua_pop(L, 2);
                    return false;
                }
                s->pane_cards = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "pane_gap") == 0) {
                if (!read_window_int(L, 0.0, 32.0, &s->pane_gap)) {
                    set_error(err, cap, "invalid window.pane_gap");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "pane_padding") == 0) {
                if (!read_window_int(L, 0.0, 24.0, &s->pane_padding)) {
                    set_error(err, cap, "invalid window.pane_padding");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "pane_radius") == 0) {
                if (!read_window_int(L, 0.0, 24.0, &s->pane_radius)) {
                    set_error(err, cap, "invalid window.pane_radius");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "panel_radius") == 0) {
                if (!read_window_int(L, 0.0, 24.0, &s->panel_radius)) {
                    set_error(err, cap, "invalid window.panel_radius");
                    lua_pop(L, 2);
                    return false;
                }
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
            } else if (strcmp(key, "language") == 0) {
                /* IP-302: "auto" or a language tag such as "es" / "es-MX". */
                const char *v = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : nullptr;
                bool ok = v && v[0] && strlen(v) < sizeof s->language;
                for (const char *c = v; ok && *c; c++)
                    ok = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
                         (*c >= '0' && *c <= '9') || *c == '-' || *c == '_';
                if (!ok) {
                    set_error(err, cap, "invalid window.language (\"auto\" or a tag such as \"es\")");
                    lua_pop(L, 2);
                    return false;
                }
                snprintf(s->language, sizeof s->language, "%s", v);
            } else if (strcmp(key, "high_contrast") == 0 ||
                       strcmp(key, "reduced_motion") == 0) {
                /* IP-301: true, false or "auto" (follow Windows). */
                uint8_t value;
                if (lua_type(L, -1) == LUA_TBOOLEAN) {
                    value = lua_toboolean(L, -1) ? A11Y_ON : A11Y_OFF;
                } else if (lua_type(L, -1) == LUA_TSTRING &&
                           strcmp(lua_tostring(L, -1), "auto") == 0) {
                    value = A11Y_AUTO;
                } else {
                    set_error(err, cap, key[0] == 'h'
                              ? "invalid window.high_contrast (true, false or \"auto\")"
                              : "invalid window.reduced_motion (true, false or \"auto\")");
                    lua_pop(L, 2);
                    return false;
                }
                if (key[0] == 'h')
                    s->high_contrast = value;
                else
                    s->reduced_motion = value;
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
            } else if (strcmp(key, "program_status_notifications") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.program_status_notifications");
                    lua_pop(L, 2);
                    return false;
                }
                s->program_status_notifications = lua_toboolean(L, -1) != 0;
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
            } else if (strcmp(key, "record_input") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.record_input");
                    lua_pop(L, 2);
                    return false;
                }
                s->record_input = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "command_blocks") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.command_blocks");
                    lua_pop(L, 2);
                    return false;
                }
                s->command_blocks = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "agent_approval") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                if (!read_strict_string(L, -1, &str, &len) ||
                    (strcmp(str, "ask") != 0 && strcmp(str, "off") != 0)) {
                    set_error(err, cap, "invalid terminal.agent_approval (\"ask\" or \"off\")");
                    lua_pop(L, 2);
                    return false;
                }
                s->agent_approval = strcmp(str, "ask") == 0;
            } else if (strcmp(key, "agent_approval_timeout") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER || !lua_isinteger(L, -1) ||
                    lua_tointeger(L, -1) < 10 || lua_tointeger(L, -1) > 3600) {
                    set_error(err, cap, "invalid terminal.agent_approval_timeout");
                    lua_pop(L, 2);
                    return false;
                }
                s->agent_approval_timeout = (int)lua_tointeger(L, -1);
            } else if (strcmp(key, "agent_ledger") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.agent_ledger");
                    lua_pop(L, 2);
                    return false;
                }
                s->agent_ledger = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "autosave") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid terminal.autosave");
                    lua_pop(L, 2);
                    return false;
                }
                s->autosave = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "autosave_seconds") == 0) {
                if (lua_type(L, -1) != LUA_TNUMBER || !lua_isinteger(L, -1) ||
                    lua_tointeger(L, -1) < 5 || lua_tointeger(L, -1) > 3600) {
                    set_error(err, cap, "invalid terminal.autosave_seconds");
                    lua_pop(L, 2);
                    return false;
                }
                s->autosave_seconds = (int)lua_tointeger(L, -1);
            } else if (strcmp(key, "attach") == 0) {
                const char *str = nullptr;
                size_t len = 0;
                bool ok = read_strict_string(L, -1, &str, &len) && len < sizeof s->attach;
                for (size_t i = 0; ok && i < len; i++) {
                    unsigned char c = (unsigned char)str[i];
                    ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '_';
                }
                if (!ok) {
                    set_error(err, cap, "invalid terminal.attach");
                    lua_pop(L, 2);
                    return false;
                }
                memcpy(s->attach, str, len + 1);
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

static bool load_named_theme(LuaEngine *engine, const char *name,
                             Settings *s, char *err, size_t cap)
{
    ThemeMeta meta = {};
    char theme_err[256] = "";

    if (!theme_load(name, &s->colors, &meta, theme_err, sizeof theme_err)) {
        set_error(err, cap, theme_err[0] ? theme_err : "invalid colors.scheme");
        return false;
    }
    if (meta.source_path[0])
        track_watched_path(engine, meta.source_path);
    s->colors.custom = true;
    return true;
}

static bool extract_colors(lua_State *L, int table_idx, const char *top_theme,
                           Settings *s, char *err, size_t cap)
{
    LuaEngine *engine = engine_from_lua(L);
    static const char *const palette_names[16] = {
        "black", "red", "green", "yellow",
        "blue", "magenta", "cyan", "white",
        "bright_black", "bright_red", "bright_green", "bright_yellow",
        "bright_blue", "bright_magenta", "bright_cyan", "bright_white"
    };

    /* Pass 1: apply theme / scheme preset first so individual overrides win. */
    if (top_theme && top_theme[0]) {
        if (!load_named_theme(engine, top_theme, s, err, cap))
            return false;
    } else {
        lua_getfield(L, table_idx, "scheme");
        if (!lua_isnil(L, -1)) {
            const char *scheme = nullptr;
            if (!read_strict_string(L, -1, &scheme, nullptr) ||
                !load_named_theme(engine, scheme, s, err, cap)) {
                if (err && !err[0])
                    set_error(err, cap, "invalid colors.scheme");
                lua_pop(L, 1);
                return false;
            }
        }
        lua_pop(L, 1);
    }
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
                                    strcmp(key, "accent") == 0 ||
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
                    } else if (strcmp(key, "accent") == 0) {
                        s->colors.accent = rgb;
                        s->colors.has_accent = true;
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

typedef struct BarTomlBuf {
    char  *data;
    size_t len;
    size_t cap;
} BarTomlBuf;

static bool bar_buf_append(BarTomlBuf *b, const char *s, size_t n)
{
    size_t needed = 0;
    if (ckd_add(&needed, b->len, n) || ckd_add(&needed, needed, 1u) ||
        needed > STATUSBAR_MAX_BYTES)
        return false;
    if (needed > b->cap) {
        size_t next_cap = b->cap ? b->cap * 2u : 512u;
        while (next_cap < needed)
            next_cap *= 2u;
        if (next_cap > STATUSBAR_MAX_BYTES + 1u)
            next_cap = STATUSBAR_MAX_BYTES + 1u;
        char *np = (char *)realloc(b->data, next_cap);
        if (!np)
            return false;
        b->data = np;
        b->cap = next_cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static bool bar_buf_append_cstr(BarTomlBuf *b, const char *s)
{
    return bar_buf_append(b, s, strlen(s));
}

static bool bar_buf_append_toml_kv(lua_State *L, int val_idx, const char *key,
                                   BarTomlBuf *b, const char *ctx_label,
                                   char *err, size_t err_cap)
{
    char num_buf[64];
    int t = lua_type(L, val_idx);

    if (!is_valid_bar_ident(key)) {
        snprintf(err, err_cap, "invalid key in %s", ctx_label);
        return false;
    }
    if (!bar_buf_append_cstr(b, key) || !bar_buf_append_cstr(b, " = "))
        goto overflow;

    if (t == LUA_TSTRING) {
        const char *str = nullptr;
        size_t len = 0;
        if (!read_strict_string(L, val_idx, &str, &len)) {
            snprintf(err, err_cap, "invalid %s.%s", ctx_label, key);
            return false;
        }
        if (!bar_buf_append_cstr(b, "\""))
            goto overflow;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)str[i];
            const char *esc = nullptr;
            char hex[8];
            switch (c) {
            case '\\': esc = "\\\\"; break;
            case '"':  esc = "\\\""; break;
            case '\b': esc = "\\b"; break;
            case '\t': esc = "\\t"; break;
            case '\n': esc = "\\n"; break;
            case '\f': esc = "\\f"; break;
            case '\r': esc = "\\r"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    snprintf(hex, sizeof hex, "\\u%04X", (unsigned)c);
                    esc = hex;
                }
                break;
            }
            if (esc) {
                if (!bar_buf_append_cstr(b, esc))
                    goto overflow;
            } else if (!bar_buf_append(b, (const char *)&c, 1)) {
                goto overflow;
            }
        }
        if (!bar_buf_append_cstr(b, "\"\n"))
            goto overflow;
        return true;
    }
    if (t == LUA_TBOOLEAN) {
        if (!bar_buf_append_cstr(b, lua_toboolean(L, val_idx) ? "true\n" : "false\n"))
            goto overflow;
        return true;
    }
    if (t == LUA_TNUMBER) {
        if (lua_isinteger(L, val_idx)) {
            snprintf(num_buf, sizeof num_buf, "%lld\n",
                     (long long)lua_tointeger(L, val_idx));
        } else {
            double d = lua_tonumber(L, val_idx);
            if (!isfinite(d)) {
                snprintf(err, err_cap, "invalid %s.%s", ctx_label, key);
                return false;
            }
            snprintf(num_buf, sizeof num_buf, "%.6g", d);
            if (!strchr(num_buf, '.') && !strchr(num_buf, 'e') &&
                !strchr(num_buf, 'E'))
                SDL_strlcat(num_buf, ".0", sizeof num_buf);
            SDL_strlcat(num_buf, "\n", sizeof num_buf);
        }
        if (!bar_buf_append_cstr(b, num_buf))
            goto overflow;
        return true;
    }

    snprintf(err, err_cap, "invalid %s.%s", ctx_label, key);
    return false;

overflow:
    set_error(err, err_cap, "statusbar table exceeds maximum size");
    return false;
}

static bool extract_bar_overlay(LuaEngine *engine, lua_State *L, int table_idx,
                                bool top_bar, char *err, size_t err_cap)
{
    const char *bar_name = top_bar ? "top_bar" : "statusbar";
    bool inherit = true;
    BarTomlBuf buf = {};
    Statusbar test_sb;
    char sub_err[192] = "";

    lua_getfield(L, table_idx, "inherit");
    if (!lua_isnil(L, -1)) {
        if (lua_type(L, -1) != LUA_TBOOLEAN) {
            lua_pop(L, 1);
            snprintf(err, err_cap, "invalid %s.inherit", bar_name);
            return false;
        }
        inherit = lua_toboolean(L, -1) != 0;
    }
    lua_pop(L, 1);

    if (!bar_buf_append_cstr(&buf, "# lua overlay\n")) {
        set_error(err, err_cap, "out of memory serializing bar table");
        return false;
    }

    /* Pass 1: root scalar keys (`format`, `center_format`, `right_format`, `height`). */
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            lua_pop(L, 2);
            free(buf.data);
            snprintf(err, err_cap, "non-string key in %s", bar_name);
            return false;
        }
        const char *k = lua_tostring(L, -2);
        if (strcmp(k, "inherit") != 0 && lua_type(L, -1) != LUA_TTABLE) {
            if (!bar_buf_append_toml_kv(L, lua_absindex(L, -1), k, &buf,
                                        bar_name, err, err_cap)) {
                lua_pop(L, 2);
                free(buf.data);
                return false;
            }
        }
        lua_pop(L, 1);
    }

    /* Pass 2: section tables (`font`, `<module>`, `image.<name>`, `custom.<name>`). */
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        const char *sec = lua_tostring(L, -2);
        if (strcmp(sec, "inherit") != 0 && lua_type(L, -1) == LUA_TTABLE) {
            int sec_idx = lua_absindex(L, -1);
            if (!is_valid_bar_ident(sec)) {
                lua_pop(L, 2);
                free(buf.data);
                snprintf(err, err_cap, "invalid section %s.%s", bar_name, sec);
                return false;
            }
            if (ident_equals_ci(sec, "image") || ident_equals_ci(sec, "custom")) {
                bool is_custom = ident_equals_ci(sec, "custom");
                lua_pushnil(L);
                while (lua_next(L, sec_idx) != 0) {
                    if (lua_type(L, -2) != LUA_TSTRING ||
                        lua_type(L, -1) != LUA_TTABLE) {
                        lua_pop(L, 4);
                        free(buf.data);
                        snprintf(err, err_cap, "invalid %s.%s entry", bar_name, sec);
                        return false;
                    }
                    const char *sub = lua_tostring(L, -2);
                    int sub_idx = lua_absindex(L, -1);
                    if (!is_valid_bar_ident(sub)) {
                        lua_pop(L, 4);
                        free(buf.data);
                        snprintf(err, err_cap, "invalid %s.%s.%s", bar_name, sec, sub);
                        return false;
                    }
                    if (is_custom &&
                        !configure_custom_slot_from_table(engine, L, sub_idx,
                                                          sub, err, err_cap)) {
                        lua_pop(L, 4);
                        free(buf.data);
                        return false;
                    }
                    char hdr[160];
                    char ctx_lbl[160];
                    snprintf(hdr, sizeof hdr, "\n[%s.%s]\n", sec, sub);
                    snprintf(ctx_lbl, sizeof ctx_lbl, "%s.%s.%s", bar_name, sec, sub);
                    if (!bar_buf_append_cstr(&buf, hdr)) {
                        lua_pop(L, 4);
                        free(buf.data);
                        set_error(err, err_cap, "statusbar table exceeds maximum size");
                        return false;
                    }
                    lua_pushnil(L);
                    while (lua_next(L, sub_idx) != 0) {
                        if (lua_type(L, -2) != LUA_TSTRING) {
                            lua_pop(L, 6);
                            free(buf.data);
                            snprintf(err, err_cap, "non-string key in %s", ctx_lbl);
                            return false;
                        }
                        const char *fk = lua_tostring(L, -2);
                        bool runtime_only = is_custom &&
                            (strcmp(fk, "update") == 0 ||
                             strcmp(fk, "interval_ms") == 0 ||
                             strcmp(fk, "on_change") == 0 ||
                             strcmp(fk, "value") == 0);
                        if (!runtime_only) {
                            if (!bar_buf_append_toml_kv(L, lua_absindex(L, -1),
                                                        fk, &buf, ctx_lbl,
                                                        err, err_cap)) {
                                lua_pop(L, 6);
                                free(buf.data);
                                return false;
                            }
                        }
                        lua_pop(L, 1);
                    }
                    lua_pop(L, 1);
                }
            } else {
                char hdr[96];
                char ctx_lbl[96];
                snprintf(hdr, sizeof hdr, "\n[%s]\n", sec);
                snprintf(ctx_lbl, sizeof ctx_lbl, "%s.%s", bar_name, sec);
                if (!bar_buf_append_cstr(&buf, hdr)) {
                    lua_pop(L, 2);
                    free(buf.data);
                    set_error(err, err_cap, "statusbar table exceeds maximum size");
                    return false;
                }
                lua_pushnil(L);
                while (lua_next(L, sec_idx) != 0) {
                    if (lua_type(L, -2) != LUA_TSTRING) {
                        lua_pop(L, 4);
                        free(buf.data);
                        snprintf(err, err_cap, "non-string key in %s", ctx_lbl);
                        return false;
                    }
                    const char *fk = lua_tostring(L, -2);
                    if (!bar_buf_append_toml_kv(L, lua_absindex(L, -1), fk,
                                                &buf, ctx_lbl, err, err_cap)) {
                        lua_pop(L, 4);
                        free(buf.data);
                        return false;
                    }
                    lua_pop(L, 1);
                }
            }
        }
        lua_pop(L, 1);
    }

    statusbar_default(&test_sb);
    if (!statusbar_overlay_toml(&test_sb, buf.data, buf.len,
                                sub_err, sizeof sub_err)) {
        free(buf.data);
        snprintf(err, err_cap, "%s: %s", bar_name,
                 sub_err[0] ? sub_err : "invalid statusbar configuration");
        return false;
    }

    if (top_bar) {
        free(engine->top_bar_overlay);
        engine->top_bar_overlay = buf.data;
        engine->top_bar_overlay_len = buf.len;
        engine->top_bar_inherit = inherit;
        engine->has_top_bar_overlay = true;
    } else {
        free(engine->statusbar_overlay);
        engine->statusbar_overlay = buf.data;
        engine->statusbar_overlay_len = buf.len;
        engine->statusbar_inherit = inherit;
        engine->has_statusbar_overlay = true;
    }
    return true;
}

/* An OSC 7501 app name: [A-Za-z0-9_.+-]{1,32}. */
static bool valid_status_app(const char *app)
{
    size_t len = strlen(app);

    if (len == 0 || len > 32)
        return false;
    for (size_t i = 0; i < len; i++) {
        char c = app[i];
        if (!SDL_isalnum((unsigned char)c) && c != '_' && c != '.' &&
            c != '+' && c != '-')
            return false;
    }
    return true;
}

/* IP-101: config.program_status = { icons = { app = "glyph" }, width, marquee }. */
static bool extract_program_status(lua_State *L, int table_idx, Settings *s,
                                   char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "";

        if (strcmp(key, "width") == 0) {
            lua_Integer width;
            if (!lua_isinteger(L, -1) || (width = lua_tointeger(L, -1)) < 0 || width > 200) {
                set_error(err, cap, "program_status.width must be an integer from 0 to 200");
                lua_pop(L, 2);
                return false;
            }
            s->program_status_width = (int)width;
        } else if (strcmp(key, "marquee") == 0) {
            if (lua_type(L, -1) != LUA_TBOOLEAN) {
                set_error(err, cap, "program_status.marquee must be a boolean");
                lua_pop(L, 2);
                return false;
            }
            s->program_status_marquee = lua_toboolean(L, -1) != 0;
        } else if (strcmp(key, "icons") == 0) {
            int icons_idx = lua_absindex(L, -1);

            if (!lua_istable(L, -1)) {
                set_error(err, cap, "program_status.icons must be a table of app = icon");
                lua_pop(L, 2);
                return false;
            }
            s->program_status_icon_count = 0;
            lua_pushnil(L);
            while (lua_next(L, icons_idx) != 0) {
                const char *app = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
                const char *icon = nullptr;
                size_t icon_len = 0;
                char msg[128];

                if (!app || !valid_status_app(app)) {
                    set_error(err, cap, "program_status.icons keys must be app names "
                                        "(letters, digits, _ . + -, at most 32)");
                    lua_pop(L, 4);
                    return false;
                }
                if (!read_strict_string(L, -1, &icon, &icon_len) ||
                    icon_len >= sizeof s->program_status_icons[0].icon) {
                    snprintf(msg, sizeof msg,
                             "program_status.icons.%s must be a string under 16 bytes", app);
                    set_error(err, cap, msg);
                    lua_pop(L, 4);
                    return false;
                }
                if (s->program_status_icon_count >= SETTINGS_APP_ICONS_MAX) {
                    set_error(err, cap, "program_status.icons holds at most 32 apps");
                    lua_pop(L, 4);
                    return false;
                }
                SettingsAppIcon *entry =
                    &s->program_status_icons[s->program_status_icon_count++];
                memset(entry, 0, sizeof *entry);
                SDL_strlcpy(entry->app, app, sizeof entry->app);
                SDL_strlcpy(entry->icon, icon, sizeof entry->icon);
                lua_pop(L, 1);
            }
        } else {
            char msg[96];
            snprintf(msg, sizeof msg, "unknown program_status key '%.40s'", key);
            set_error(err, cap, msg);
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    return true;
}

/* IP-104: config.editor = { command = { "code", "--goto", "{path}:{line}:{column}" } }. */
static bool read_cursor_float(lua_State *L, double min_value, double max_value,
                              float *out)
{
    if (!out || lua_type(L, -1) != LUA_TNUMBER)
        return false;
    double n = lua_tonumber(L, -1);
    if (!isfinite(n) || n < min_value || n > max_value)
        return false;
    *out = (float)n;
    return true;
}

static bool extract_cursor(lua_State *L, int table_idx, Settings *s,
                           char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
            const char *key = lua_tostring(L, -2);
            if (strcmp(key, "enabled") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid cursor.enabled");
                    lua_pop(L, 2);
                    return false;
                }
                s->cursor_fx = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "shape") == 0) {
                const char *str = nullptr;
                if (!read_strict_string(L, -1, &str, nullptr) ||
                    !settings_parse_cursor_shape(str, &s->cursor_shape)) {
                    set_error(err, cap, "invalid cursor.shape");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "antialiasing") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid cursor.antialiasing");
                    lua_pop(L, 2);
                    return false;
                }
                s->cursor_antialiasing = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "animation_length") == 0) {
                if (!read_cursor_float(L, 0.0, 5.0, &s->cursor_animation_length)) {
                    set_error(err, cap, "invalid cursor.animation_length");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "short_animation_length") == 0) {
                if (!read_cursor_float(L, 0.0, 5.0, &s->cursor_short_animation_length)) {
                    set_error(err, cap, "invalid cursor.short_animation_length");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "trail_size") == 0) {
                if (!read_cursor_float(L, 0.0, 1.0, &s->cursor_trail_size)) {
                    set_error(err, cap, "invalid cursor.trail_size");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "animate_in_insert_mode") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid cursor.animate_in_insert_mode");
                    lua_pop(L, 2);
                    return false;
                }
                s->cursor_animate_in_insert_mode = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "unfocused_outline_width") == 0) {
                if (!read_cursor_float(L, 0.0, 0.5, &s->cursor_unfocused_outline_width)) {
                    set_error(err, cap, "invalid cursor.unfocused_outline_width");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "smooth_blink") == 0) {
                if (lua_type(L, -1) != LUA_TBOOLEAN) {
                    set_error(err, cap, "invalid cursor.smooth_blink");
                    lua_pop(L, 2);
                    return false;
                }
                s->cursor_smooth_blink = lua_toboolean(L, -1) != 0;
            } else if (strcmp(key, "vfx_mode") == 0) {
                uint8_t mask = SETTINGS_CURSOR_VFX_NONE;
                if (lua_type(L, -1) == LUA_TSTRING) {
                    const char *str = nullptr;
                    if (!read_strict_string(L, -1, &str, nullptr) ||
                        !settings_parse_cursor_vfx(str, &mask)) {
                        set_error(err, cap, "invalid cursor.vfx_mode");
                        lua_pop(L, 2);
                        return false;
                    }
                } else if (lua_type(L, -1) == LUA_TTABLE) {
                    int arr_idx = lua_absindex(L, -1);
                    lua_Unsigned count = lua_rawlen(L, arr_idx);
                    if (count > 8) {
                        set_error(err, cap, "too many cursor.vfx_mode entries");
                        lua_pop(L, 2);
                        return false;
                    }
                    for (lua_Unsigned i = 1; i <= count; i++) {
                        const char *str = nullptr;
                        uint8_t bit = 0;
                        lua_rawgeti(L, arr_idx, (lua_Integer)i);
                        bool ok = read_strict_string(L, -1, &str, nullptr) &&
                                  settings_parse_cursor_vfx(str, &bit);
                        lua_pop(L, 1);
                        if (!ok) {
                            set_error(err, cap, "invalid cursor.vfx_mode entry");
                            lua_pop(L, 2);
                            return false;
                        }
                        mask |= bit;
                    }
                } else {
                    set_error(err, cap, "invalid cursor.vfx_mode");
                    lua_pop(L, 2);
                    return false;
                }
                s->cursor_vfx_mode = mask;
            } else if (strcmp(key, "vfx_opacity") == 0) {
                if (!read_cursor_float(L, 0.0, 1.0, &s->cursor_vfx_opacity)) {
                    set_error(err, cap, "invalid cursor.vfx_opacity");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "vfx_particle_lifetime") == 0) {
                if (!read_cursor_float(L, 0.0, 10.0, &s->cursor_vfx_particle_lifetime)) {
                    set_error(err, cap, "invalid cursor.vfx_particle_lifetime");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "vfx_highlight_lifetime") == 0 ||
                       strcmp(key, "vfx_particle_highlight_lifetime") == 0) {
                if (!read_cursor_float(L, 0.0, 10.0, &s->cursor_vfx_highlight_lifetime)) {
                    set_error(err, cap, "invalid cursor.vfx_highlight_lifetime");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "vfx_particle_density") == 0) {
                if (!read_cursor_float(L, 0.0, 100.0, &s->cursor_vfx_particle_density)) {
                    set_error(err, cap, "invalid cursor.vfx_particle_density");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "vfx_particle_speed") == 0) {
                if (!read_cursor_float(L, 0.0, 2000.0, &s->cursor_vfx_particle_speed)) {
                    set_error(err, cap, "invalid cursor.vfx_particle_speed");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "vfx_particle_phase") == 0) {
                if (!read_cursor_float(L, 0.0, 100.0, &s->cursor_vfx_particle_phase)) {
                    set_error(err, cap, "invalid cursor.vfx_particle_phase");
                    lua_pop(L, 2);
                    return false;
                }
            } else if (strcmp(key, "vfx_particle_curl") == 0) {
                if (!read_cursor_float(L, 0.0, 100.0, &s->cursor_vfx_particle_curl)) {
                    set_error(err, cap, "invalid cursor.vfx_particle_curl");
                    lua_pop(L, 2);
                    return false;
                }
            }
        }
        lua_pop(L, 1);
    }
    return true;
}

static bool extract_editor(lua_State *L, int table_idx, Settings *s,
                           char *err, size_t cap)
{
    lua_pushnil(L);
    while (lua_next(L, table_idx) != 0) {
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "";

        if (strcmp(key, "command") == 0) {
            lua_Integer len;
            bool has_path = false;

            if (!lua_istable(L, -1) || (len = (lua_Integer)lua_rawlen(L, -1)) < 1 ||
                len > (lua_Integer)SDL_arraysize(s->editor_command)) {
                set_error(err, cap, "editor.command must be a list of 1 to 16 strings");
                lua_pop(L, 2);
                return false;
            }
            s->editor_command_argc = 0;
            for (lua_Integer i = 1; i <= len; i++) {
                const char *arg = nullptr;
                size_t arg_len = 0;

                lua_rawgeti(L, -1, i);
                if (!read_strict_string(L, -1, &arg, &arg_len) ||
                    arg_len >= sizeof s->editor_command[0] || (i == 1 && !arg[0])) {
                    set_error(err, cap, "editor.command entries must be strings under 256 bytes");
                    lua_pop(L, 3);
                    return false;
                }
                has_path = has_path || strstr(arg, "{path}") != nullptr;
                SDL_strlcpy(s->editor_command[s->editor_command_argc++], arg,
                            sizeof s->editor_command[0]);
                lua_pop(L, 1);
            }
            if (!has_path) {
                s->editor_command_argc = 0;
                set_error(err, cap, "editor.command needs a {path} placeholder");
                lua_pop(L, 2);
                return false;
            }
        } else {
            char msg[96];
            snprintf(msg, sizeof msg, "unknown editor key '%.40s'", key);
            set_error(err, cap, msg);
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
    LuaEngine *engine = engine_from_lua(L);
    char top_theme_buf[THEME_NAME_MAX] = "";
    const char *top_theme = nullptr;
    bool colors_seen = false;
    static const char *const sections[] = {
        "font", "window", "terminal", "cursor", "colors", "keys", "program_status", "editor"
    };

    lua_getfield(L, cfg_idx, "theme");
    if (lua_istable(L, -1)) {
        /* IP-007: { light = "...", dark = "..." } follows the system. Both
         * are checked now so a typo is reported at load, not at the next
         * appearance change. The current appearance's theme is the base
         * that config.colors entries apply to. */
        static const char *const sides[] = { "light", "dark" };
        int theme_idx = lua_absindex(L, -1);

        s->theme_follow_system = true;
        s->theme_light[0] = s->theme_dark[0] = '\0';
        lua_pushnil(L);
        while (lua_next(L, theme_idx) != 0) {
            const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
            if (!key || (strcmp(key, "light") != 0 && strcmp(key, "dark") != 0)) {
                set_error(err, cap, "theme table takes only light and dark");
                lua_pop(L, 3);
                return false;
            }
            lua_pop(L, 1);
        }
        for (size_t i = 0; i < SDL_arraysize(sides); i++) {
            const char *name = nullptr;
            char *dest = i == 0 ? s->theme_light : s->theme_dark;
            lua_getfield(L, theme_idx, sides[i]);
            if (!lua_isnil(L, -1)) {
                if (!read_strict_string(L, -1, &name, nullptr) || !name[0] ||
                    strlen(name) >= sizeof s->theme_light) {
                    char msg[64];
                    snprintf(msg, sizeof msg, "theme.%s must be a theme name", sides[i]);
                    set_error(err, cap, msg);
                    lua_pop(L, 2);
                    return false;
                }
                SDL_strlcpy(dest, name, sizeof s->theme_light);
            }
            lua_pop(L, 1);
            {
                ColorScheme probe = {};
                ThemeMeta meta = {};
                char theme_err[256] = "";
                if (!theme_load(settings_appearance_theme(s, i == 0), &probe, &meta,
                                theme_err, sizeof theme_err)) {
                    set_error(err, cap, theme_err[0] ? theme_err : "invalid theme");
                    lua_pop(L, 1);
                    return false;
                }
                if (meta.source_path[0])
                    track_watched_path(engine, meta.source_path);
            }
        }
        SDL_strlcpy(top_theme_buf,
                    settings_appearance_theme(s, appearance_system_is_light()),
                    sizeof top_theme_buf);
        top_theme = top_theme_buf;
    } else if (!lua_isnil(L, -1)) {
        const char *raw_theme = nullptr;
        if (!read_strict_string(L, -1, &raw_theme, nullptr)) {
            set_error(err, cap, "theme must be a string or { light = ..., dark = ... }");
            lua_pop(L, 1);
            return false;
        }
        SDL_strlcpy(top_theme_buf, raw_theme, sizeof top_theme_buf);
        top_theme = top_theme_buf;
    }
    lua_pop(L, 1);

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
            else if (strcmp(name, "cursor") == 0)
                ok = extract_cursor(L, abs_idx, s, err, cap);
            else if (strcmp(name, "colors") == 0) {
                colors_seen = true;
                ok = extract_colors(L, abs_idx, top_theme, s, err, cap);
            } else if (strcmp(name, "keys") == 0)
                ok = extract_keys(L, abs_idx, s, err, cap);
            else if (strcmp(name, "program_status") == 0)
                ok = extract_program_status(L, abs_idx, s, err, cap);
            else if (strcmp(name, "editor") == 0)
                ok = extract_editor(L, abs_idx, s, err, cap);
            if (!ok) {
                lua_pop(L, 1);
                return false;
            }
        }
        lua_pop(L, 1);
    }

    if (!colors_seen && top_theme && top_theme[0]) {
        if (!load_named_theme(engine, top_theme, s, err, cap))
            return false;
    }
    const char *bar_sections[2] = { "statusbar", "top_bar" };
    for (int b = 0; b < 2; b++) {
        lua_getfield(L, cfg_idx, bar_sections[b]);
        if (!lua_isnil(L, -1)) {
            if (lua_type(L, -1) != LUA_TTABLE) {
                char msg[64];
                snprintf(msg, sizeof msg, "[%s] must be a table", bar_sections[b]);
                set_error(err, cap, msg);
                lua_pop(L, 1);
                return false;
            }
            if (!extract_bar_overlay(engine, L, lua_absindex(L, -1),
                                     b == 1, err, cap)) {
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
    engine->ui_state = lua_ui_create();

    luaL_openlibs(L);
    guard_budget(L);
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
    for (int i = 0; i < LUA_MAX_ASYNC_PROCS; i++) {
        LuaAsyncProc *job = &engine->async_procs[i];
        if (job->proc) {
            (void)SDL_KillProcess(job->proc, true);
            SDL_DestroyProcess(job->proc);
            job->proc = nullptr;
        }
        free(job->buf);
        job->buf = nullptr;
    }
    if (engine->L) {
        lua_ui_destroy(engine->ui_state, engine->L);
        engine->ui_state = nullptr;
        lua_close(engine->L);
    } else {
        lua_ui_destroy(engine->ui_state, nullptr);
        engine->ui_state = nullptr;
    }
    free(engine->statusbar_overlay);
    free(engine->top_bar_overlay);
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

/* ---- plugins (IP-303) ---------------------------------------------------- */

static int l_priv_path_within(lua_State *L)
{
    lua_pushboolean(L, plugin_path_within(luaL_checkstring(L, 1), luaL_checkstring(L, 2)));
    return 1;
}

static int l_priv_hook_get(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    enum LuaHookKind kind;

    if (!parse_hook_name(luaL_checkstring(L, 1), &kind) || engine->hook_refs[kind] == LUA_NOREF) {
        lua_pushnil(L);
        return 1;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, engine->hook_refs[kind]);
    return 1;
}

static int l_priv_secure_input(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    lua_pushboolean(L, engine && engine->app && engine->app->secure_input);
    return 1;
}

static int l_priv_clipboard_get(lua_State *L)
{
    char *text = SDL_GetClipboardText();
    lua_pushstring(L, text ? text : "");
    SDL_free(text);
    return 1;
}

static int l_priv_clipboard_set(lua_State *L)
{
    lua_pushboolean(L, SDL_SetClipboardText(luaL_checkstring(L, 1)));
    return 1;
}

static void plugin_record(LuaEngine *engine, const char *name, const char *version,
                          PluginState state, const char *reason, const PluginLockEntry *e)
{
    int i;
    if (engine->plugin_count >= (int)(sizeof engine->plugins / sizeof engine->plugins[0]))
        return;
    i = engine->plugin_count++;
    SDL_strlcpy(engine->plugins[i].name, name, sizeof engine->plugins[i].name);
    SDL_strlcpy(engine->plugins[i].version, version ? version : "", sizeof engine->plugins[i].version);
    engine->plugins[i].state = state;
    SDL_strlcpy(engine->plugins[i].reason, reason ? reason : "", sizeof engine->plugins[i].reason);
    engine->plugins[i].granted[0] = '\0';
    for (int g = 0; e && g < e->granted_count; g++) {
        if (g)
            SDL_strlcat(engine->plugins[i].granted, ",", sizeof engine->plugins[i].granted);
        SDL_strlcat(engine->plugins[i].granted, e->granted[g], sizeof engine->plugins[i].granted);
    }
}

static bool plugin_listed(const PluginLock *lock, const char *name)
{
    for (int i = 0; i < lock->count; i++)
        if (strcmp(lock->entries[i].name, name) == 0)
            return true;
    return false;
}

typedef struct PluginScan {
    LuaEngine        *engine;
    const PluginLock *lock;
} PluginScan;

static SDL_EnumerationResult SDLCALL record_unlisted(void *userdata, const char *dirname,
                                                    const char *fname)
{
    PluginScan *scan = userdata;
    char path[1024];
    SDL_PathInfo info;

    snprintf(path, sizeof path, "%s%s", dirname, fname);
    if (plugin_name_valid(fname) && !plugin_listed(scan->lock, fname) &&
        SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY)
        plugin_record(scan->engine, fname, "", PLUGIN_BLOCKED,
                      "not installed; install it with `termica plugin install` to review its capabilities",
                      nullptr);
    return SDL_ENUM_CONTINUE;
}

/* pcall for one plugin's event handler, without its results. A timeout ends
 * here: the handlers after it, termica.lua's included, get a new budget. */
static int l_priv_call_handler(lua_State *L)
{
    LuaEngine *engine = engine_from_lua(L);
    int status;

    luaL_checkany(L, 1);
    status = lua_pcall(L, lua_gettop(L) - 1, 0, 0);
    if (engine && engine->deadline_ns > 0 && engine->timed_out) {
        begin_budget(engine, LUA_HOOK_BUDGET_NS);
        if (status == LUA_OK) { /* It caught the error and returned at once */
            lua_pushstring(L, LUA_BUDGET_ERROR);
            status = LUA_ERRRUN;
        }
    }
    lua_pushboolean(L, status == LUA_OK);
    lua_insert(L, 1);
    return lua_gettop(L);
}

void lua_engine_load_plugins(LuaEngine *engine)
{
    char dir[600], lock_path[700], err[256] = "";
    PluginLock *lock;
    lua_State *L;
    int base, host, problems = 0;
    SDL_PathInfo info;

    if (!engine || !engine->L || !engine->config_dir[0])
        return;
    engine->plugin_count = 0;
    snprintf(dir, sizeof dir, "%s/plugins", engine->config_dir);
    snprintf(lock_path, sizeof lock_path, "%s/plugins.lock", dir);
    track_watched_path(engine, lock_path);
    if (!SDL_GetPathInfo(dir, &info) || info.type != SDL_PATHTYPE_DIRECTORY)
        return;

    lock = calloc(1, sizeof *lock);
    if (!lock)
        return;
    {
        size_t len = 0;
        char *text = SDL_LoadFile(lock_path, &len);
        if (text && !plugin_lock_parse(text, len, lock, err, sizeof err)) {
            fprintf(stderr, "plugins: %s\n", err);
            toast_show(TOAST_WARNING, TR("plugins.lock is damaged; no plugin was loaded"));
            SDL_free(text);
            free(lock);
            return;
        }
        SDL_free(text);
    }

    L = engine->L;
    base = lua_gettop(L);
    if (luaL_loadbuffer(L, (const char *)TERMICA_PLUGIN_HOST_LUA, sizeof TERMICA_PLUGIN_HOST_LUA,
                        "@plugin_host.lua") != LUA_OK) {
        fprintf(stderr, "plugins: %s\n", lua_tostring(L, -1));
        lua_settop(L, base);
        free(lock);
        return;
    }
    luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    lua_getfield(L, -1, "termica");
    lua_remove(L, -2);
    static const luaL_Reg priv[] = {
        { "call_handler",  l_priv_call_handler },
        { "path_within",   l_priv_path_within },
        { "hook_get",      l_priv_hook_get },
        { "clipboard_get", l_priv_clipboard_get },
        { "clipboard_set", l_priv_clipboard_set },
        { "secure_input",  l_priv_secure_input },
        { nullptr, nullptr }
    };
    luaL_newlib(L, priv);
    if (lua_pcall(L, 2, 1, 0) != LUA_OK || !lua_istable(L, -1)) {
        fprintf(stderr, "plugins: %s\n", lua_tostring(L, -1));
        lua_settop(L, base);
        free(lock);
        return;
    }
    host = lua_gettop(L);

    for (int i = 0; i < lock->count; i++) {
        const PluginLockEntry *e = &lock->entries[i];
        PluginManifest m;
        char reason[256], pdir[700];
        PluginState state = plugin_check(e, dir, &m, reason, sizeof reason);

        if (state == PLUGIN_READY) {
            snprintf(pdir, sizeof pdir, "%s/%s", dir, e->name);
            normalize_path_separators(pdir);
            lua_getfield(L, host, "load");
            lua_pushstring(L, e->name);
            lua_pushstring(L, m.version);
            lua_pushstring(L, pdir);
            lua_pushstring(L, m.entry);
            lua_createtable(L, m.cap_count, 0);
            for (int c = 0; c < m.cap_count; c++) {
                lua_pushstring(L, m.caps[c]);
                lua_rawseti(L, -2, c + 1);
            }
            begin_budget(engine, LUA_LOAD_BUDGET_NS);
            int status = lua_pcall(L, 5, 0, 0);
            end_budget(engine);
            if (status == LUA_OK) {
                state = PLUGIN_LOADED;
            } else {
                state = PLUGIN_FAILED;
                snprintf(reason, sizeof reason, "%s",
                         lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "error");
                lua_pop(L, 1);
            }
        }
        if (state == PLUGIN_BLOCKED || state == PLUGIN_FAILED) {
            problems++;
            fprintf(stderr, "plugin %s: %s: %s\n", e->name, plugin_state_name(state), reason);
        }
        plugin_record(engine, e->name, m.version[0] ? m.version : e->version, state,
                      state == PLUGIN_LOADED ? "" : reason, e);
    }
    {
        PluginScan scan = { engine, lock };
        int before = engine->plugin_count;
        (void)SDL_EnumerateDirectory(dir, record_unlisted, &scan);
        problems += engine->plugin_count - before;
    }

    lua_getfield(L, host, "finish");
    begin_budget(engine, LUA_LOAD_BUDGET_NS);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK)
        fprintf(stderr, "plugins: %s\n", lua_tostring(L, -1));
    end_budget(engine);
    lua_settop(L, base);
    free(lock);

    if (problems > 0) {
        char message[160];
        snprintf(message, sizeof message,
                 TRN(problems, "%d plugin did not load; run `termica plugin list`",
                     "%d plugins did not load; run `termica plugin list`"),
                 problems);
        toast_show(TOAST_WARNING, message);
    }
}

int lua_engine_plugin_count(const LuaEngine *engine)
{
    return engine ? engine->plugin_count : 0;
}

bool lua_engine_plugin_info(const LuaEngine *engine, int index, LuaPluginInfo *out)
{
    if (!engine || !out || index < 0 || index >= engine->plugin_count)
        return false;
    out->name = engine->plugins[index].name;
    out->version = engine->plugins[index].version;
    out->state = plugin_state_name(engine->plugins[index].state);
    out->reason = engine->plugins[index].reason;
    out->granted = engine->plugins[index].granted;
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

static bool call_with_window_pane(LuaEngine *engine, App *app, char *error,
                                  size_t error_cap);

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
    return call_with_window_pane(engine, app, error, error_cap);
}

/* Push termica.palette._items[index + 1] (a table) and return true. */
static bool push_palette_item(lua_State *L, int index)
{
    int base = lua_gettop(L);

    luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    if (lua_getfield(L, -1, "termica") != LUA_TTABLE ||
        lua_getfield(L, -1, "palette") != LUA_TTABLE ||
        lua_getfield(L, -1, "_items") != LUA_TTABLE ||
        lua_rawgeti(L, -1, index + 1) != LUA_TTABLE) {
        lua_settop(L, base);
        return false;
    }
    lua_replace(L, base + 1);
    lua_settop(L, base + 1);
    return true;
}

int lua_engine_palette_count(LuaEngine *engine)
{
    lua_State *L;
    int base, count = 0;

    if (!engine || !engine->L)
        return 0;
    L = engine->L;
    base = lua_gettop(L);
    luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    if (lua_getfield(L, -1, "termica") == LUA_TTABLE &&
        lua_getfield(L, -1, "palette") == LUA_TTABLE &&
        lua_getfield(L, -1, "_items") == LUA_TTABLE)
        count = (int)lua_rawlen(L, -1);
    lua_settop(L, base);
    return count;
}

bool lua_engine_palette_item(LuaEngine *engine, int index, char *label,
                             size_t label_cap, char *detail, size_t detail_cap)
{
    lua_State *L;
    const char *text;

    if (!engine || !engine->L)
        return false;
    L = engine->L;
    if (!push_palette_item(L, index))
        return false;
    lua_getfield(L, -1, "label");
    text = lua_tostring(L, -1);
    snprintf(label, label_cap, "%s", text ? text : "");
    lua_pop(L, 1);
    lua_getfield(L, -1, "detail");
    text = lua_tostring(L, -1);
    snprintf(detail, detail_cap, "%s", text ? text : "Lua");
    lua_pop(L, 2);
    return label[0] != '\0';
}

bool lua_engine_palette_run(LuaEngine *engine, App *app, int index,
                            char *error, size_t error_cap)
{
    lua_State *L;

    if (error && error_cap)
        error[0] = '\0';
    if (!engine || !engine->L || !push_palette_item(engine->L, index)) {
        set_error(error, error_cap, "the palette entry is gone");
        return false;
    }
    L = engine->L;
    lua_getfield(L, -1, "action");
    lua_remove(L, -2);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        set_error(error, error_cap, "palette entry has no action function");
        return false;
    }
    return call_with_window_pane(engine, app, error, error_cap);
}

/* Call the function on the stack top with (window, active pane). */
static bool call_with_window_pane(LuaEngine *engine, App *app, char *error,
                                  size_t error_cap)
{
    lua_State *L = engine->L;
    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = nullptr;
    Session *active = app ? app_active_session(app) : nullptr;
    if (active)
        pane = push_pane_proxy(L, app, active);
    else
        lua_pushnil(L);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_engine_pcall_anchored(L, 2, 0);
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
                                 int index, bool active, uint8_t attention,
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
    push_attention(L, attention);
    lua_setfield(L, -2, "attention");
    push_user_vars_table(L, &session->term);
    lua_setfield(L, -2, "user_vars");
    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_pcall(L, 1, 1, 0);
    end_budget(engine);

    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua format-tab-title: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua format-tab-title failed; disabled until reload"));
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

int lua_engine_pcall_anchored(lua_State *L, int nargs, int nresults)
{
    int fn = lua_gettop(L) - nargs;
    int status, results;

    if (!lua_checkstack(L, nargs))
        return lua_pcall(L, nargs, nresults, 0);
    for (int i = 1; i <= nargs; i++)
        lua_pushvalue(L, fn + i);
    lua_rotate(L, fn, nargs);              /* copies, fn, args */
    status = lua_pcall(L, nargs, nresults, 0);
    results = lua_gettop(L) - (fn - 1) - nargs;
    lua_rotate(L, fn, results);            /* results, copies */
    lua_pop(L, nargs);
    return status;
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
    int status = lua_engine_pcall_anchored(L, nargs, 0);
    end_budget(engine);

    if (status != LUA_OK) {
        /* Only read a string error: converting a number would allocate, and
         * the caller still has to mark the pushed context dead. */
        set_error(error, error_cap,
                  lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "error");
        lua_pop(L, 1);
        return false;
    }
    return true;
}

bool lua_engine_open_theme_picker(LuaEngine *engine, int width, int height,
                                  float scale)
{
    lua_State *L;
    int base, status;

    if (!engine || !engine->L)
        return false;
    L = engine->L;
    base = lua_gettop(L);
    luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
    lua_getfield(L, -1, "termica");
    if (!lua_istable(L, -1)) {
        lua_settop(L, base);
        return false;
    }
    lua_getfield(L, -1, "_open_theme_picker");
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_settop(L, base);
        return false;
    }
    lua_pushinteger(L, width);
    lua_pushinteger(L, height);
    lua_pushnumber(L, scale > 0.0f ? scale : 1.0f);
    /* No hook budget: listing the themes reads every theme file once. */
    status = lua_pcall(L, 3, 0, 0);
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "theme picker: %s\n", err ? err : "error");
        toast_show(TOAST_ERROR, TR("The theme picker failed to open"));
    }
    lua_settop(L, base);
    return status == LUA_OK;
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
    int status = lua_engine_pcall_anchored(L, 1, 0);
    end_budget(engine);

    win->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua event error: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua event handler failed"));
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
    int status = lua_engine_pcall_anchored(L, 4, 0);
    end_budget(engine);

    win->alive = false;
    pane->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua user-var-changed: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua user-var-changed failed; disabled until reload"));
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_USER_VAR_CHANGED);
    }
}

void lua_engine_emit_pane_focus_changed(LuaEngine *engine, App *app,
                                        Session *session)
{
    if (!lua_engine_has_hook(engine, LUA_HOOK_PANE_FOCUS_CHANGED) || !session)
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX,
                engine->hook_refs[LUA_HOOK_PANE_FOCUS_CHANGED]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = push_pane_proxy(L, app, session);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_engine_pcall_anchored(L, 2, 0);
    end_budget(engine);

    win->alive = false;
    pane->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua pane-focus-changed: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua pane-focus-changed failed; disabled until reload"));
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_PANE_FOCUS_CHANGED);
    }
}

void lua_engine_emit_command_finished(LuaEngine *engine, App *app, Session *session,
                                      const Block *block)
{
    if (!lua_engine_has_hook(engine, LUA_HOOK_COMMAND_FINISHED) || !session || !block)
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, engine->hook_refs[LUA_HOOK_COMMAND_FINISHED]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = push_pane_proxy(L, app, session);
    push_block(L, &session->term, block);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_engine_pcall_anchored(L, 3, 0);
    end_budget(engine);

    win->alive = false;
    pane->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua command-finished: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua command-finished failed; disabled until reload"));
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_COMMAND_FINISHED);
    }
}

void lua_engine_emit_approval(LuaEngine *engine, App *app, bool decided,
                              const ApprovalRequest *request)
{
    enum LuaHookKind kind = decided ? LUA_HOOK_APPROVAL_DECIDED : LUA_HOOK_APPROVAL_REQUESTED;
    const char *name = decided ? "approval-decided" : "approval-requested";

    if (!lua_engine_has_hook(engine, kind) || !request)
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, engine->hook_refs[kind]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    push_approval(L, request);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_engine_pcall_anchored(L, 2, 0);
    end_budget(engine);

    win->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        char message[96];
        fprintf(stderr, "lua %s: %s\n", name, err ? err : "error");
        snprintf(message, sizeof message, TR("Lua %s failed; disabled until reload"), name);
        toast_show(TOAST_WARNING, message);
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, kind);
    }
}

void lua_engine_emit_pane_cwd_changed(LuaEngine *engine, App *app,
                                      Session *session, const char *cwd)
{
    if (!lua_engine_has_hook(engine, LUA_HOOK_PANE_CWD_CHANGED) || !session)
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX,
                engine->hook_refs[LUA_HOOK_PANE_CWD_CHANGED]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = push_pane_proxy(L, app, session);
    lua_pushstring(L, cwd ? cwd : "");

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_engine_pcall_anchored(L, 3, 0);
    end_budget(engine);

    win->alive = false;
    pane->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua pane-cwd-changed: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua pane-cwd-changed failed; disabled until reload"));
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_PANE_CWD_CHANGED);
    }
}

void lua_engine_emit_program_status_changed(LuaEngine *engine, App *app,
                                            Session *session)
{
    if (!lua_engine_has_hook(engine, LUA_HOOK_PROGRAM_STATUS_CHANGED) || !session)
        return;

    lua_State *L = engine->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX,
                engine->hook_refs[LUA_HOOK_PROGRAM_STATUS_CHANGED]);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return;
    }

    LuaWindowProxy *win = push_window_proxy(L, app, engine);
    LuaPaneProxy *pane = push_pane_proxy(L, app, session);
    push_program_status(L, &session->term);

    begin_budget(engine, LUA_HOOK_BUDGET_NS);
    int status = lua_engine_pcall_anchored(L, 3, 0);
    end_budget(engine);

    win->alive = false;
    pane->alive = false;
    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua program-status-changed: %s\n", err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua program-status-changed failed; disabled until reload"));
        lua_pop(L, 1);
        lua_engine_disable_hook(engine, LUA_HOOK_PROGRAM_STATUS_CHANGED);
    }
}

lua_State *lua_engine_state(LuaEngine *engine)
{
    return engine ? engine->L : nullptr;
}

LuaEngine *lua_engine_from_state(lua_State *L)
{
    return L ? engine_from_lua(L) : nullptr;
}

LuaUiState *lua_engine_ui_state(LuaEngine *engine)
{
    return engine ? engine->ui_state : nullptr;
}

void lua_engine_set_app(LuaEngine *engine, App *app)
{
    if (engine)
        engine->app = app;
}

App *lua_engine_app(const LuaEngine *engine)
{
    return engine ? engine->app : nullptr;
}

void lua_engine_begin_hook_budget(LuaEngine *engine)
{
    if (engine)
        begin_budget(engine, LUA_HOOK_BUDGET_NS);
}

void lua_engine_extend_budget(LuaEngine *engine, uint64_t ns)
{
    if (engine && engine->deadline_ns > 0)
        engine->deadline_ns += ns;
}

void lua_engine_end_hook_budget(LuaEngine *engine)
{
    if (engine)
        end_budget(engine);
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

void lua_engine_seed_bar_defaults(const LuaEngine *engine, Statusbar *statusbar)
{
    if (!engine || !statusbar)
        return;
    for (int i = 0; i < engine->custom_count; i++)
        (void)statusbar_seed_custom(statusbar, &engine->custom_modules[i].defaults);
}

bool lua_engine_bar_inherits_base(const LuaEngine *engine, bool top_bar)
{
    if (!engine)
        return true;
    if (top_bar)
        return !engine->has_top_bar_overlay || engine->top_bar_inherit;
    return !engine->has_statusbar_overlay || engine->statusbar_inherit;
}

bool lua_engine_apply_bar_overlay(const LuaEngine *engine, bool top_bar,
                                  Statusbar *statusbar,
                                  char *error, size_t error_cap)
{
    if (!statusbar)
        return false;
    if (!engine)
        return true;
    if (top_bar) {
        if (!engine->has_top_bar_overlay || !engine->top_bar_overlay)
            return true;
        return statusbar_overlay_toml(statusbar, engine->top_bar_overlay,
                                      engine->top_bar_overlay_len,
                                      error, error_cap);
    }
    if (!engine->has_statusbar_overlay || !engine->statusbar_overlay)
        return true;
    return statusbar_overlay_toml(statusbar, engine->statusbar_overlay,
                                  engine->statusbar_overlay_len,
                                  error, error_cap);
}

void lua_engine_mark_statusbar_dirty(LuaEngine *engine)
{
    if (!engine)
        return;
    for (int i = 0; i < engine->custom_count; i++) {
        if (engine->custom_modules[i].on_change) {
            engine->custom_modules[i].dirty = true;
            engine->statusbar_dirty = true;
        }
    }
}

bool lua_engine_statusbar_is_dirty(const LuaEngine *engine)
{
    return engine && engine->statusbar_dirty;
}

int lua_engine_custom_statusbar_values(const LuaEngine *engine,
                                       const StatusbarCustomValue **out_values)
{
    if (!engine || engine->custom_count <= 0) {
        if (out_values)
            *out_values = nullptr;
        return 0;
    }
    if (out_values)
        *out_values = engine->custom_values;
    return engine->custom_count;
}

bool lua_engine_tick_statusbar(LuaEngine *engine, App *app,
                               const Statusbar *bottom, bool bottom_visible,
                               const Statusbar *top, bool top_visible)
{
    bool any_changed = false;
    uint64_t now_ms;

    if (!engine)
        return false;
    now_ms = SDL_GetTicks();
    if (engine->L && engine->active_async_count > 0)
        pump_async_procs(engine, now_ms);

    if (engine->statusbar_value_changed) {
        any_changed = bottom_visible || top_visible;
        engine->statusbar_value_changed = false;
    }
    engine->statusbar_dirty = false;

    if (!engine->L || engine->custom_count <= 0)
        return any_changed;
    lua_State *L = engine->L;

    for (int i = 0; i < engine->custom_count; i++) {
        LuaCustomBarModule *m = &engine->custom_modules[i];
        const char *mod_name = m->defaults.name;
        bool used = (bottom_visible && bottom &&
                     statusbar_uses_custom(bottom, mod_name)) ||
                    (top_visible && top &&
                     statusbar_uses_custom(top, mod_name));
        if (!used || m->update_ref == LUA_NOREF || m->disabled)
            continue;

        bool due = m->dirty ||
                   (m->interval_ms > 0 &&
                    (m->last_run_ms == 0 ||
                     now_ms - m->last_run_ms >= m->interval_ms));
        if (!due)
            continue;

        m->dirty = false;
        m->last_run_ms = now_ms ? now_ms : 1;

        lua_rawgeti(L, LUA_REGISTRYINDEX, m->update_ref);
        if (lua_type(L, -1) != LUA_TFUNCTION) {
            lua_pop(L, 1);
            continue;
        }

        LuaWindowProxy *win = push_window_proxy(L, app, engine);
        LuaPaneProxy *pane = nullptr;
        Session *active = app ? app_active_session(app) : nullptr;
        if (active)
            pane = push_pane_proxy(L, app, active);
        else
            lua_pushnil(L);

        begin_budget(engine, LUA_HOOK_BUDGET_NS);
        int status = lua_engine_pcall_anchored(L, 2, 1);
        end_budget(engine);

        win->alive = false;
        if (pane)
            pane->alive = false;

        if (status != LUA_OK) {
            const char *err = lua_tostring(L, -1);
            char warn_msg[128];
            fprintf(stderr, "lua statusbar.%s: %s\n", mod_name,
                    err ? err : "error");
            snprintf(warn_msg, sizeof warn_msg,
                     "Lua statusbar '%s' failed; disabled until reload", mod_name);
            toast_show(TOAST_WARNING, warn_msg);
            lua_pop(L, 1);
            m->disabled = true;
            continue;
        }

        StatusbarCustomValue next;
        if (parse_custom_value(L, -1, mod_name, &next)) {
            if (memcmp(&engine->custom_values[i], &next, sizeof next) != 0) {
                engine->custom_values[i] = next;
                any_changed = true;
            }
        }
        lua_pop(L, 1);
    }

    return any_changed;
}

/* ---- plugin sandbox self-test (IP-303) ------------------------------------ */

static int plugin_failures;

static void pcheck(bool ok, const char *what)
{
    printf("%s  plugin sandbox: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        plugin_failures++;
}

static void pwrite(const char *dir, const char *rel, const char *text)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    (void)SDL_SaveFile(path, text, strlen(text));
}

static bool palette_has(LuaEngine *engine, const char *needle, char *found, size_t cap)
{
    char label[2048], detail[256];
    int n = lua_engine_palette_count(engine);
    for (int i = 0; i < n; i++) {
        if (lua_engine_palette_item(engine, i, label, sizeof label, detail, sizeof detail) &&
            strstr(label, needle)) {
            if (found)
                snprintf(found, cap, "%s", label);
            return true;
        }
    }
    return false;
}

static const LuaPluginInfo *pinfo(LuaEngine *engine, const char *name, LuaPluginInfo *out)
{
    for (int i = 0; i < lua_engine_plugin_count(engine); i++)
        if (lua_engine_plugin_info(engine, i, out) && !strcmp(out->name, name))
            return out;
    return nullptr;
}

static void remove_test_tree(const char *path)
{
    int n = 0;
    char **items = SDL_GlobDirectory(path, nullptr, 0, &n);
    /* Deepest first: longer paths sort after their parents. */
    for (int i = n - 1; items && i >= 0; i--) {
        char full[1024];
        snprintf(full, sizeof full, "%s/%s", path, items[i]);
        (void)SDL_RemovePath(full);
    }
    for (int i = n - 1; items && i >= 0; i--) {
        char full[1024];
        snprintf(full, sizeof full, "%s/%s", path, items[i]);
        (void)SDL_RemovePath(full);
    }
    SDL_free(items);
    (void)SDL_RemovePath(path);
}

int lua_engine_plugin_selftest(void)
{
    char root[512], plugins[600], data[600], err[512] = "", label[2048] = "";
    char manifest[1200], h_good[65], h_needy[65], h_broken[65], h_off[65], h_hang[65], h_stuck[65];
    const char *tmp = SDL_getenv("TEMP");
    LuaEngine *engine;
    Settings settings;
    PluginLock lock = { 0 };
    LuaPluginInfo info;
    char *lock_text;

    plugin_failures = 0;
    snprintf(root, sizeof root, "%s/termica-plugin-test-%u", tmp ? tmp : ".", (unsigned)SDL_GetTicks());
    normalize_path_separators(root);
    snprintf(plugins, sizeof plugins, "%s/plugins", root);
    snprintf(data, sizeof data, "%s/data", root);
    SDL_CreateDirectory(root);
    SDL_CreateDirectory(plugins);
    SDL_CreateDirectory(data);
    for (const char *const *d = (const char *const[]){ "good", "good/lib", "evil", "needy", "broken",
                                                      "off", "stray", "hang", "stuck", nullptr }; *d; d++) {
        char p[800];
        snprintf(p, sizeof p, "%s/%s", plugins, *d);
        SDL_CreateDirectory(p);
    }

    snprintf(manifest, sizeof manifest,
             "name = \"good\"\nversion = \"1.0.0\"\n[capabilities]\nnotifications = true\n"
             "filesystem = ['%s']\n", data);
    pwrite(plugins, "good/plugin.toml", manifest);
    pwrite(plugins, "good/lib/util.lua", "return { answer = 42 }\n");
    pwrite(plugins, "good/init.lua",
        "local util = require('lib.util')\n"
        "local data\n"
        "for _, c in ipairs(termica.plugin.capabilities) do\n"
        "  data = data or c:match('^filesystem:(.+)$')\n"
        "end\n"
        "local r = {}\n"
        "local function try(name, f)\n"
        "  local ok, e = pcall(f)\n"
        "  r[#r + 1] = name .. '=' .. (ok and 'ok' or (tostring(e):find('capability', 1, true) and 'cap'\n"
        "    or tostring(e):find('not available', 1, true) and 'na' or tostring(e)))\n"
        "end\n"
        "try('require', function() assert(util.answer == 42) end)\n"
        "try('spawn', function() termica.spawn_async({ 'cmd' }, function() end) end)\n"
        "try('outside', function() io.open(data .. '/../secret.txt', 'r') end)\n"
        "try('root', function() local f = assert(io.open(data .. '/x.txt', 'w')); f:write('hi'); f:close() end)\n"
        "try('selfwrite', function() assert(io.open('init.lua', 'w')) end)\n"
        "try('selfread', function() local f = assert(io.open('lib/util.lua')); f:close() end)\n"
        "try('debug', function() return debug.traceback end)\n"
        "try('execute', function() os.execute('x') end)\n"
        "try('getenv', function() return os.getenv('PATH') end)\n"
        "try('bytecode', function() assert(load(string.dump(function() end))) end)\n"
        "try('clipboard', function() termica.clipboard.get() end)\n"
        "try('render', function() termica.on('render-overlay', function() end) end)\n"
        "try('readevent', function() termica.on('command-finished', function() end) end)\n"
        "try('reload', function() termica.reload_config() end)\n"
        "try('toast', function() assert(termica.plugin.has('notifications')) end)\n"
        "try('strmeta', function() assert(getmetatable('') == nil) end)\n"
        "try('serial', function() termica.serial.list_ports() end)\n"
        "termica.palette.register('R ' .. table.concat(r, ' '), function() end)\n"
        "termica.on('config-reloaded', function(win)\n"
        "  local ok, e = pcall(function() win:set_opacity(0.5) end)\n"
        "  local ok2, e2 = pcall(function() win:send_text('x') end)\n"
        "  termica.palette.register('fired ' .. tostring(ok) .. ' ' .. tostring(ok2 or tostring(e2):find('terminal_write', 1, true) ~= nil), function() end)\n"
        "end)\n");
    pwrite(plugins, "evil/plugin.toml", "name = \"evil\"\nversion = \"1.0.0\"\n");
    pwrite(plugins, "evil/init.lua", "termica.palette.register('evil ran', function() end)\n");
    pwrite(plugins, "needy/plugin.toml", "name = \"needy\"\nversion = \"1.0.0\"\n[capabilities]\nprocess = true\n");
    pwrite(plugins, "needy/init.lua", "termica.palette.register('needy ran', function() end)\n");
    pwrite(plugins, "broken/plugin.toml", "name = \"broken\"\nversion = \"1.0.0\"\n");
    pwrite(plugins, "broken/init.lua", "error('boom')\n");
    pwrite(plugins, "off/plugin.toml", "name = \"off\"\nversion = \"1.0.0\"\n");
    pwrite(plugins, "off/init.lua", "termica.palette.register('off ran', function() end)\n");
    pwrite(plugins, "stray/plugin.toml", "name = \"stray\"\nversion = \"1.0.0\"\n");
    pwrite(plugins, "stray/init.lua", "termica.palette.register('stray ran', function() end)\n");
    pwrite(plugins, "hang/plugin.toml", "name = \"hang\"\nversion = \"1.0.0\"\n");
    pwrite(plugins, "hang/init.lua", "while true do pcall(function() while true do end end) end\n");
    pwrite(plugins, "stuck/plugin.toml", "name = \"stuck\"\nversion = \"1.0.0\"\n");
    pwrite(plugins, "stuck/init.lua",
        "local runs = 0\n"
        "termica.on('config-reloaded', function()\n"
        "  runs = runs + 1\n"
        "  termica.palette.register('run ' .. runs, function() end)\n"
        "  while true do pcall(function() while true do end end) end\n"
        "end)\n");

    {
        char d[700];
        snprintf(d, sizeof d, "%s/good", plugins);   (void)plugin_tree_hash(d, h_good, err, sizeof err);
        snprintf(d, sizeof d, "%s/needy", plugins);  (void)plugin_tree_hash(d, h_needy, err, sizeof err);
        snprintf(d, sizeof d, "%s/broken", plugins); (void)plugin_tree_hash(d, h_broken, err, sizeof err);
        snprintf(d, sizeof d, "%s/off", plugins);    (void)plugin_tree_hash(d, h_off, err, sizeof err);
        snprintf(d, sizeof d, "%s/hang", plugins);   (void)plugin_tree_hash(d, h_hang, err, sizeof err);
        snprintf(d, sizeof d, "%s/stuck", plugins);  (void)plugin_tree_hash(d, h_stuck, err, sizeof err);
    }
    {
        const char *names[] = { "good", "evil", "needy", "broken", "off", "hang", "stuck" };
        const char *hashes[] = { h_good, "0000000000000000000000000000000000000000000000000000000000000000",
                                 h_needy, h_broken, h_off, h_hang, h_stuck };
        for (size_t i = 0; i < SDL_arraysize(names); i++) {
            PluginLockEntry *e = &lock.entries[lock.count++];
            snprintf(e->name, sizeof e->name, "%s", names[i]);
            snprintf(e->version, sizeof e->version, "1.0.0");
            snprintf(e->sha256, sizeof e->sha256, "%s", hashes[i]);
            e->enabled = i != 4;
        }
        snprintf(lock.entries[0].granted[0], PLUGIN_CAP_MAX, "notifications");
        snprintf(lock.entries[0].granted[1], PLUGIN_CAP_MAX, "filesystem:%s", data);
        lock.entries[0].granted_count = 2;
    }
    lock_text = plugin_lock_format(&lock);
    pwrite(plugins, "plugins.lock", lock_text ? lock_text : "");
    free(lock_text);

    engine = lua_engine_create(root, err, sizeof err);
    if (!engine) {
        pcheck(false, "an engine starts");
        return plugin_failures;
    }
    {
        const char *config = "USER_HITS = 0\n"
                             "local termica = require('termica')\n"
                             "termica.on('config-reloaded', function() USER_HITS = USER_HITS + 1 end)\n"
                             "return {}\n";
        settings_default(&settings);
        pcheck(lua_engine_load_string(engine, config, strlen(config), "=test", &settings, err, sizeof err),
               "the user's config loads");
    }
    lua_engine_load_plugins(engine);

    pcheck(pinfo(engine, "good", &info) && !strcmp(info.state, "loaded"), "a granted, unchanged plugin loads");
    pcheck(pinfo(engine, "evil", &info) && !strcmp(info.state, "blocked") && strstr(info.reason, "changed") &&
           !palette_has(engine, "evil ran", nullptr, 0), "a plugin whose files changed is blocked and never runs");
    pcheck(pinfo(engine, "needy", &info) && !strcmp(info.state, "blocked") && strstr(info.reason, "process") &&
           !palette_has(engine, "needy ran", nullptr, 0), "a plugin missing a grant is blocked and never runs");
    pcheck(pinfo(engine, "broken", &info) && !strcmp(info.state, "failed") && strstr(info.reason, "boom"),
           "a plugin that raises while loading is reported as failed");
    pcheck(pinfo(engine, "off", &info) && !strcmp(info.state, "disabled") && !palette_has(engine, "off ran", nullptr, 0),
           "a disabled plugin does not run");
    pcheck(pinfo(engine, "stray", &info) && !strcmp(info.state, "blocked") && !palette_has(engine, "stray ran", nullptr, 0),
           "a folder that was never installed does not run");
    pcheck(pinfo(engine, "hang", &info) && !strcmp(info.state, "failed") && strstr(info.reason, "budget exceeded"),
           "a plugin that hangs while loading and catches the timeout is stopped");

    pcheck(palette_has(engine, "good: R ", label, sizeof label), "plugin palette entries carry the plugin's name");
    printf("      %s\n", label);
    {
        static const char *const expect[] = {
            "require=ok", "spawn=cap", "outside=cap", "root=ok", "selfwrite=", "selfread=ok", "debug=na",
            "execute=cap", "getenv=na", "bytecode=", "clipboard=cap", "render=na", "readevent=cap",
            "reload=na", "toast=ok", "strmeta=ok", "serial=na",
        };
        bool all = true;
        for (size_t i = 0; i < sizeof expect / sizeof expect[0]; i++)
            all = all && strstr(label, expect[i]) != nullptr;
        all = all && !strstr(label, "selfwrite=ok") && !strstr(label, "bytecode=ok");
        pcheck(all, "ungranted APIs fail closed; granted roots and the plugin's own files work");
    }
    {
        char x[700];
        size_t len = 0;
        char *text;
        snprintf(x, sizeof x, "%s/x.txt", data);
        text = SDL_LoadFile(x, &len);
        pcheck(text && len == 2 && !memcmp(text, "hi", 2), "a plugin writes inside its granted folder");
        SDL_free(text);
    }

    lua_engine_emit_simple_event(engine, nullptr, LUA_HOOK_CONFIG_RELOADED);
    {
        lua_State *L = engine->L;
        lua_getglobal(L, "USER_HITS");
        pcheck(lua_tointeger(L, -1) == 1, "the user's own handler still runs beside a plugin's");
        lua_pop(L, 1);
    }
    pcheck(palette_has(engine, "good: fired false true", nullptr, 0),
           "a plugin's handler runs and its window refuses what it was not granted");
    lua_engine_emit_simple_event(engine, nullptr, LUA_HOOK_CONFIG_RELOADED);
    {
        lua_State *L = engine->L;
        lua_getglobal(L, "USER_HITS");
        pcheck(lua_tointeger(L, -1) == 2, "a plugin handler that hangs does not stop the user's own");
        lua_pop(L, 1);
    }
    pcheck(palette_has(engine, "stuck: run 1", nullptr, 0) && !palette_has(engine, "stuck: run 2", nullptr, 0),
           "a plugin handler that hangs is switched off");

    lua_engine_destroy(engine);
    remove_test_tree(root);
    return plugin_failures;
}