/*
 * termica - embedded Lua 5.4 runtime for termica.lua configuration, key
 * callbacks, tab-title formatting, and render hooks.
 *
 * Strict C23.
 */
#ifndef TERMICA_LUA_ENGINE_H
#define TERMICA_LUA_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct App App;
typedef struct Session Session;
typedef struct Block Block;
typedef struct Settings Settings;
typedef struct Statusbar Statusbar;
typedef struct StatusbarCustomValue StatusbarCustomValue;
typedef struct lua_State lua_State;

enum LuaHookKind : uint8_t {
    LUA_HOOK_RENDER_BACKGROUND = 0,
    LUA_HOOK_RENDER_OVERLAY,
    LUA_HOOK_FORMAT_TAB_TITLE,
    LUA_HOOK_CONFIG_RELOADED,
    LUA_HOOK_WINDOW_CONFIG_CHANGED,
    LUA_HOOK_USER_VAR_CHANGED,
    LUA_HOOK_PANE_FOCUS_CHANGED,
    LUA_HOOK_PANE_CWD_CHANGED,
    LUA_HOOK_PROGRAM_STATUS_CHANGED,
    LUA_HOOK_COMMAND_FINISHED,
    LUA_HOOK_APPROVAL_REQUESTED,   /* IP-306 */
    LUA_HOOK_APPROVAL_DECIDED,
    LUA_HOOK_COUNT
};

constexpr size_t   LUA_ENGINE_MEMORY_LIMIT = 32u * 1024u * 1024u;
constexpr uint64_t LUA_LOAD_BUDGET_NS      = 100'000'000ULL;
constexpr uint64_t LUA_HOOK_BUDGET_NS      = 4'000'000ULL;
constexpr int      LUA_MAX_WATCHED_FILES   = 128;

typedef struct LuaEngine LuaEngine;

typedef void (*LuaPushArgFn)(lua_State *L, void *userdata);

/* Create a fresh Lua 5.4 state with full io/os libs, generational GC,
 * memory limit, package.path pointing at config_dir, and the preloaded
 * `termica` module. Returns nullptr on failure. */
[[nodiscard]] LuaEngine *lua_engine_create(const char *config_dir,
                                           char *error, size_t error_cap);

/* Destroy the Lua state and free all tracked paths. Safe on nullptr. */
void lua_engine_destroy(LuaEngine *engine);

/* Evaluate a Lua file (e.g. termica.lua) and extract its returned config table
 * into out_settings (which is reset to settings_default first). Enforces the
 * load execution budget and memory cap. */
[[nodiscard]] bool lua_engine_load_file(LuaEngine *engine, const char *path,
                                        Settings *out_settings,
                                        char *error, size_t error_cap);

/* Evaluate an in-memory Lua chunk and extract its returned config table into
 * out_settings. Primarily used by headless tests. */
[[nodiscard]] bool lua_engine_load_string(LuaEngine *engine, const char *code,
                                          size_t length, const char *chunk_name,
                                          Settings *out_settings,
                                          char *error, size_t error_cap);

/* Inspect or disable registered event hooks. */
bool lua_engine_has_hook(const LuaEngine *engine, enum LuaHookKind kind);
void lua_engine_disable_hook(LuaEngine *engine, enum LuaHookKind kind);

/* Return the list of watched Lua file paths (required modules and explicit
 * add_to_config_reload_watch_list entries). Lifetime is tied to engine. */
int lua_engine_watched_paths(const LuaEngine *engine,
                             const char *const **out_paths);

/* Return and clear the deferred reload flag requested by Lua code. */
bool lua_engine_take_reload_request(LuaEngine *engine);

/* IP-303: loads the plugins in <config_dir>/plugins that plugins.lock lets
 * run, each in its own sandbox, after termica.lua. Shows one toast when
 * some did not load. */
void lua_engine_load_plugins(LuaEngine *engine);

typedef struct LuaPluginInfo {
    const char *name;
    const char *version;
    const char *state;       /* loaded, disabled, blocked, failed */
    const char *reason;      /* why it did not load, or "" */
    const char *granted;     /* comma-separated grants, or "" */
} LuaPluginInfo;

int  lua_engine_plugin_count(const LuaEngine *engine);
bool lua_engine_plugin_info(const LuaEngine *engine, int index, LuaPluginInfo *out);
int  lua_engine_plugin_selftest(void);

/* Invoke a Lua keybinding callback (registry ref from KeyBinding.lua_ref)
 * with (window, pane) proxies under the hook execution budget. */
[[nodiscard]] bool lua_engine_call_key_action(LuaEngine *engine, App *app,
                                              int lua_ref,
                                              char *error, size_t error_cap);

/* Invoke the `format-tab-title` hook if registered. Returns true if Lua
 * produced a non-empty string into `out`. */
bool lua_engine_format_tab_title(LuaEngine *engine, const Session *session,
                                 int index, bool active, uint8_t attention,
                                 char *out, size_t capacity);

/* Invoke a registered hook passing a single argument pushed by `push_arg`. */
[[nodiscard]] bool lua_engine_call_hook(LuaEngine *engine,
                                        enum LuaHookKind kind,
                                        LuaPushArgFn push_arg,
                                        void *userdata,
                                        char *error, size_t error_cap);

/* Invoke a simple event (`config-reloaded`, `window-config-changed`) with a
 * live window proxy under the hook execution budget. */
/* lua_pcall that keeps its arguments reachable for the whole call. A Lua
 * callback with fewer parameters than arguments lets the VM reuse their
 * stack slots, and a collection mid-call would then free a proxy the caller
 * marks dead (alive = false) after the call. The copies are dropped when the
 * call returns: mark proxies dead before the next Lua allocation. */
int lua_engine_pcall_anchored(lua_State *L, int nargs, int nresults);

/* IP-007: open the bundled theme picker centred in a window of this pixel
 * size. False when it could not open (a toast says so). */
/* IP-103: entries registered with termica.palette.register. */
int  lua_engine_palette_count(LuaEngine *engine);
bool lua_engine_palette_item(LuaEngine *engine, int index, char *label,
                             size_t label_cap, char *detail, size_t detail_cap);
bool lua_engine_palette_run(LuaEngine *engine, App *app, int index,
                            char *error, size_t error_cap);

bool lua_engine_open_theme_picker(LuaEngine *engine, int width, int height,
                                  float scale);

void lua_engine_emit_simple_event(LuaEngine *engine, App *app,
                                  enum LuaHookKind kind);
/* Invoke the `user-var-changed` hook with (window, pane, name, value). */
void lua_engine_emit_user_var_changed(LuaEngine *engine, App *app,
                                      Session *session, const char *name,
                                      const char *value);
/* Invoke `pane-focus-changed` hook with (window, pane). */
void lua_engine_emit_pane_focus_changed(LuaEngine *engine, App *app,
                                        Session *session);
/* IP-102: invoke `command-finished` with (window, pane, block). */
void lua_engine_emit_command_finished(LuaEngine *engine, App *app, Session *session,
                                      const Block *block);
/* IP-306: `approval-requested` (decided false) or `approval-decided` with
 * (window, request). */
struct ApprovalRequest;
void lua_engine_emit_approval(LuaEngine *engine, App *app, bool decided,
                              const struct ApprovalRequest *request);

/* Invoke `pane-cwd-changed` hook with (window, pane, cwd). */
/* IP-101: once per pane per output batch when its OSC 7501 records changed;
 * the handler gets (window, pane, records). */
void lua_engine_emit_program_status_changed(LuaEngine *engine, App *app,
                                            Session *session);
void lua_engine_emit_pane_cwd_changed(LuaEngine *engine, App *app,
                                      Session *session, const char *cwd);

/* Bridges used by lua_ui.c for panel/fs registration and budget control. */
typedef struct lua_State lua_State;
typedef struct LuaUiState LuaUiState;
lua_State  *lua_engine_state(LuaEngine *engine);
LuaEngine  *lua_engine_from_state(lua_State *L);
LuaUiState *lua_engine_ui_state(LuaEngine *engine);
void        lua_engine_set_app(LuaEngine *engine, App *app);
App        *lua_engine_app(const LuaEngine *engine);
void        lua_engine_begin_hook_budget(LuaEngine *engine);
/* Give a running hook back the time a slow OS or driver call took: the
 * budget is there to stop runaway scripts. */
void        lua_engine_extend_budget(LuaEngine *engine, uint64_t ns);
void        lua_engine_end_hook_budget(LuaEngine *engine);

/* Statusbar / top_bar composition and throttled custom Lua bar modules. */
void lua_engine_seed_bar_defaults(const LuaEngine *engine, Statusbar *statusbar);
bool lua_engine_bar_inherits_base(const LuaEngine *engine, bool top_bar);
bool lua_engine_apply_bar_overlay(const LuaEngine *engine, bool top_bar,
                                  Statusbar *statusbar,
                                  char *error, size_t error_cap);
bool lua_engine_tick_statusbar(LuaEngine *engine, App *app,
                               const Statusbar *bottom, bool bottom_visible,
                               const Statusbar *top, bool top_visible);
void lua_engine_mark_statusbar_dirty(LuaEngine *engine);
bool lua_engine_statusbar_is_dirty(const LuaEngine *engine);
int  lua_engine_custom_statusbar_values(const LuaEngine *engine,
                                        const StatusbarCustomValue **out_values);

/* Run a small incremental GC step during idle ticks. */
void lua_engine_gc_step(LuaEngine *engine);

/* Diagnostic helper for tests. */
size_t lua_engine_memory_used(const LuaEngine *engine);
const char *lua_engine_config_dir(const LuaEngine *engine);

#endif /* TERMICA_LUA_ENGINE_H */
