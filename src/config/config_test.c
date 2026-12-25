/* Self-test coverage for Lua configuration, transactional reload, UI overrides,
 * 2D render draw-list recording, and statusbar/top_bar TOML configuration. */
#include "appearance.h"
#include "cava.h"
#include "geometry.h"
#include "lua_engine.h"
#include "lua_render.h"
#include "settings.h"
#include "statusbar.h"
#include "theme.h"
#include "theme_gogh.h"
#include "ui_settings.h"

#include <SDL3/SDL.h>
#include <lua.h>
#include <lauxlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void config_check(bool condition, const char *description, int *failures)
{
    if (!condition) {
        printf("FAIL: %s\n", description);
        (*failures)++;
    }
}

static bool reload_lua_string(Settings *settings, LuaEngine **engine_io,
                              const char *code, unsigned *diff,
                              char *error, size_t error_cap)
{
    LuaEngine *cand = lua_engine_create("", error, error_cap);
    Settings next = {};

    if (diff) *diff = 0;
    if (!cand)
        return false;
    settings_default(&next);
    if (!lua_engine_load_string(cand, code, strlen(code), "=test", &next,
                                error, error_cap)) {
        lua_engine_destroy(cand);
        return false;
    }
    if (diff)
        *diff = settings_diff(settings, &next);
    lua_engine_destroy(*engine_io);
    *engine_io = cand;
    *settings = next;
    return true;
}

static bool write_text_file(const char *path, const char *text)
{
    SDL_IOStream *s = SDL_IOFromFile(path, "wb");
    size_t len = strlen(text);
    bool ok;

    if (!s)
        return false;
    ok = SDL_WriteIO(s, text, len) == len;
    if (!SDL_CloseIO(s))
        ok = false;
    return ok;
}

typedef struct TestCtxPack {
    LuaDrawList *list;
    void       **guard;
} TestCtxPack;

static void test_push_draw_ctx(lua_State *L, void *ud)
{
    TestCtxPack *p = (TestCtxPack *)ud;
    lua_render_push_context(L, p->list, 800, 600, 1.0f, 12, 12,
                            776, 576, 8, 16, 1234, true, 1, 2,
                            "mica", 0.9f, p->guard);
}

int config_test(void)
{
    Settings settings = {};
    Settings ligatures = {};
    LuaEngine *engine = nullptr;
    LuaEngine *lig_engine = nullptr;
    Statusbar statusbar;
    unsigned diff;
    bool changed;
    int failures = 0;
    char error[256];
    const char *text;

    settings_default(&settings);
    config_check(settings.statusbar && !settings.top_bar,
                 "bottom visible and top hidden by default", &failures);
    config_check(settings.osc52 == SETTINGS_OSC52_DENY &&
                 settings.notifications == SETTINGS_OSC52_DENY &&
                 settings.scrollback_lines == SETTINGS_SCROLLBACK_DEFAULT &&
                 settings.ligatures,
                 "secure policies, ligatures and scrollback default", &failures);

    /* config_builder() defaults */
    text = "local termica = require('termica')\n"
           "local cfg = termica.config_builder()\n"
           "return cfg\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 settings.point_size == 11.0f &&
                 settings.cell_height == 1.0f &&
                 settings.cell_width == 1.0f &&
                 settings.ligatures &&
                 settings.statusbar && !settings.top_bar,
                 "termica.config_builder() matches defaults", &failures);

    /* Font cell_height / cell_width multipliers */
    {
        Settings cell_s = {};
        LuaEngine *cell_eng = nullptr;
        settings_default(&cell_s);
        text = "return { font = { cell_height = 1.4, cell_width = 1.1 } }\n";
        config_check(reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                       error, sizeof error) &&
                     (diff & SETTINGS_DIFF_FONT) != 0 &&
                     cell_s.cell_height > 1.39f && cell_s.cell_height < 1.41f &&
                     cell_s.cell_width > 1.09f && cell_s.cell_width < 1.11f,
                     "font.cell_height and font.cell_width parse and trigger FONT diff",
                     &failures);
        text = "return { font = { cell_height = 0.2 } }\n";
        config_check(!reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                        error, sizeof error) &&
                     cell_s.cell_height > 1.39f,
                     "font.cell_height below 0.5 is rejected", &failures);
        text = "return { font = { cell_height = 3.5 } }\n";
        config_check(!reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                        error, sizeof error) &&
                     cell_s.cell_height > 1.39f,
                     "font.cell_height above 3.0 is rejected", &failures);
        text = "return { font = { cell_width = '1.0' } }\n";
        config_check(!reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                        error, sizeof error) &&
                     cell_s.cell_width > 1.09f,
                     "non-numeric font.cell_width is rejected", &failures);
        text = "return { font = { rendering = 'standard' } }\n";
        config_check(reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                       error, sizeof error) &&
                     (diff & SETTINGS_DIFF_FONT) != 0 &&
                     cell_s.font_rendering == SETTINGS_FONT_RENDERING_STANDARD,
                     "font.rendering = 'standard' parses and triggers FONT diff",
                     &failures);
        text = "return { font = { rendering = 'hidpi' } }\n";
        config_check(reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                       error, sizeof error) &&
                     (diff & SETTINGS_DIFF_FONT) != 0 &&
                     cell_s.font_rendering == SETTINGS_FONT_RENDERING_HIDPI,
                     "font.rendering = 'hidpi' parses and triggers FONT diff",
                     &failures);
        text = "return { font = { rendering = 'oled' } }\n";
        config_check(reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                       error, sizeof error) &&
                     cell_s.font_rendering == SETTINGS_FONT_RENDERING_STANDARD,
                     "font.rendering = 'oled' aliases standard", &failures);
        text = "return { font = { rendering = 'subpixel_magic' } }\n";
        config_check(!reload_lua_string(&cell_s, &cell_eng, text, &diff,
                                        error, sizeof error) &&
                     cell_s.font_rendering == SETTINGS_FONT_RENDERING_STANDARD,
                     "unknown font.rendering is rejected", &failures);
        lua_engine_destroy(cell_eng);
    }

    /* Font ligatures */
    settings_default(&ligatures);
    text = "return { font = { ligatures = false } }\n";
    config_check(reload_lua_string(&ligatures, &lig_engine, text, &diff,
                                   error, sizeof error) &&
                 diff == SETTINGS_DIFF_LIGATURES && !ligatures.ligatures,
                 "font ligatures can be disabled in Lua", &failures);
    text = "return { font = { ligatures = 'yes' } }\n";
    config_check(!reload_lua_string(&ligatures, &lig_engine, text, &diff,
                                    error, sizeof error) &&
                 !ligatures.ligatures,
                 "ligatures require a boolean in Lua", &failures);
    lua_engine_destroy(lig_engine);
    lig_engine = nullptr;

    /* Nested settings & diff calculation */
    text = "return {\n"
           "  font = { size = 15 },\n"
           "  colors = { scheme = 'light' },\n"
           "  terminal = { scrollback_lines = 42 },\n"
           "}\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & (SETTINGS_DIFF_FONT | SETTINGS_DIFF_COLORS |
                          SETTINGS_DIFF_TERMINAL)) ==
                     (SETTINGS_DIFF_FONT | SETTINGS_DIFF_COLORS |
                      SETTINGS_DIFF_TERMINAL) &&
                 settings.point_size == 15.0f && settings.scrollback_lines == 42,
                 "Lua reload reports font, color and terminal changes", &failures);

    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) && diff == 0,
                 "unchanged Lua reload has empty diff", &failures);

    /* Transactional rejection on invalid values, syntax, runtime error, non-table */
    text = "return { font = { size = 18 }, terminal = { scrollback_lines = -1 } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.point_size == 15.0f && settings.scrollback_lines == 42 &&
                 error[0] != '\0',
                 "invalid scrollback rejects whole Lua reload", &failures);

    text = "return { font = { size = 12 }, terminal = { osc52 = 'bad' } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.point_size == 15.0f,
                 "invalid policy leaves old Lua settings intact", &failures);

    text = "return { font = { size = 12 ";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.point_size == 15.0f,
                 "Lua syntax error leaves old settings intact", &failures);

    text = "error('boom')\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.point_size == 15.0f,
                 "Lua runtime error leaves old settings intact", &failures);

    text = "return 42\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.point_size == 15.0f,
                 "non-table Lua return is refused", &failures);

    text = "return { future = { foo = 1 } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 settings.point_size == 11.0f &&
                 settings.scrollback_lines == SETTINGS_SCROLLBACK_DEFAULT,
                 "unknown-only Lua config restores defaults", &failures);

    text = "return { terminal = { scrollback_lines = 1000001 } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error),
                 "scrollback upper bound enforced in Lua", &failures);

    text = "return { terminal = { cursor_shape = 'underscore' } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_TERMINAL) != 0 &&
                 settings.cursor_shape == SETTINGS_CURSOR_UNDERLINE,
                 "underscore cursor shape reloads in Lua", &failures);

    text = "return { terminal = { cursor_shape = 'triangle' } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.cursor_shape == SETTINGS_CURSOR_UNDERLINE,
                 "unknown cursor shape refused transactionally", &failures);

    text = "return { terminal = { agent_approval = 'off', agent_approval_timeout = 30,"
           " agent_ledger = false } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 !settings.agent_approval && settings.agent_approval_timeout == 30 &&
                 !settings.agent_ledger,
                 "IP-306 agent approval keys load in Lua", &failures);

    text = "return { terminal = { agent_approval = 'allow' } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) && !settings.agent_approval,
                 "agent_approval accepts only ask or off", &failures);

    text = "return { terminal = { agent_approval_timeout = 5 } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error),
                 "agent_approval_timeout lower bound enforced", &failures);

    text = "return { terminal = { scrollback_lines = 42 } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 settings.agent_approval && settings.agent_approval_timeout == 120 &&
                 settings.agent_ledger,
                 "agent approvals are on, with the ledger, by default", &failures);

    text = "return { window = { backdrop = 'glass' } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 && settings.backdrop == 4,
                 "glass backdrop reloads in Lua", &failures);

    text = "return { window = { backdrop = 'glass_dark' } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 && settings.backdrop == 5,
                 "glass_dark backdrop reloads in Lua", &failures);

    text = "return { window = { statusbar = false, top_bar = true, tab_bar = false } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 !settings.statusbar && settings.top_bar && !settings.tab_bar,
                 "bar and tab visibility reload cleanly in Lua", &failures);

    text = "return { window = { top_bar = 'yes' } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) && settings.top_bar,
                 "nonboolean top_bar refused in Lua", &failures);

    text = "return { window = { tab_shape = 'squircle' } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 settings.tab_shape == SETTINGS_TAB_SHAPE_SQUIRCLE,
                 "tab_shape = 'squircle' reloads cleanly in Lua", &failures);

    text = "return { window = { tab_shape = 'hexagon' } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.tab_shape == SETTINGS_TAB_SHAPE_SQUIRCLE,
                 "invalid tab_shape refused in Lua", &failures);

    text = "return { window = { padding = { left = 16, right = 20, top = 6, bottom = 8 } } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 settings.padding_left == 16 && settings.padding_right == 20 &&
                 settings.padding_top == 6 && settings.padding_bottom == 8,
                 "window.padding table reloads cleanly in Lua", &failures);

    text = "return { window = { background_image = 'wallpaper.png' } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 strcmp(settings.background_image, "wallpaper.png") == 0 &&
                 settings.background_image_opacity > 0.24f &&
                 settings.background_image_opacity < 0.26f &&
                 settings.background_image_fit == SETTINGS_BG_FIT_COVER &&
                 settings.background_image_align_x == 0.5f &&
                 settings.background_image_align_y == 0.5f,
                 "window.background_image string shorthand reloads with defaults", &failures);

    text = "return { window = { background_image = { path = 'bg.svg', opacity = 0.6, "
           "fit = 'contain', align_x = 'left', align_y = 'bottom' } } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 strcmp(settings.background_image, "bg.svg") == 0 &&
                 settings.background_image_opacity > 0.59f &&
                 settings.background_image_opacity < 0.61f &&
                 settings.background_image_fit == SETTINGS_BG_FIT_CONTAIN &&
                 settings.background_image_align_x == 0.0f &&
                 settings.background_image_align_y == 1.0f,
                 "window.background_image table with named alignments loads", &failures);

    text = "return { window = { background_image = { path = 'tile.png', fit = 'repeat', "
           "align_x = 0.25, align_y = 0.75 } } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 settings.background_image_fit == SETTINGS_BG_FIT_TILE &&
                 settings.background_image_align_x == 0.25f &&
                 settings.background_image_align_y == 0.75f,
                 "window.background_image fit alias and numeric alignment load", &failures);

    text = "return { window = { background_image = { path = 'bad.png', opacity = 1.5 } } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 strcmp(settings.background_image, "tile.png") == 0,
                 "invalid window.background_image.opacity refused", &failures);

    text = "return { window = { background_image = { path = 'bad.png', fit = 'zoom' } } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.background_image_fit == SETTINGS_BG_FIT_TILE,
                 "invalid window.background_image.fit refused", &failures);

    text = "return { window = { background_image = { path = 'bad.png', align_x = 'middle' } } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error),
                 "invalid window.background_image.align_x refused", &failures);

    text = "return { window = { background_image = 123 } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error),
                 "non-string/table window.background_image refused", &failures);

    text = "return { window = { background_image = false } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 settings.background_image[0] == '\0',
                 "window.background_image = false disables image backdrop", &failures);

    text = "return { window = { padding = 10 } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 settings.padding_left == 10 && settings.padding_right == 10 &&
                 settings.padding_top == 10 && settings.padding_bottom == 10,
                 "window.padding number sets all four insets", &failures);

    text = "return { window = { padding = { down = 14 } } }\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff,
                                   error, sizeof error) &&
                 settings.padding_bottom == 14 && settings.padding_left == -1,
                 "window.padding.down alias sets bottom inset", &failures);

    text = "return { window = { padding = { left = 99 } } }\n";
    config_check(!reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error) &&
                 settings.padding_bottom == 14,
                 "out-of-range window.padding refused in Lua", &failures);

    /* Watchdog timeout test (< 250 ms) */
    {
        uint64_t t0 = SDL_GetTicks();
        text = "while true do end\n";
        bool ok = reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error);
        uint64_t elapsed = SDL_GetTicks() - t0;
        config_check(!ok && elapsed < 250,
                     "infinite Lua loop aborted by watchdog within 250ms",
                     &failures);
    }

    /* Catching the watchdog's error must not lift the limit. Unwinding the
     * nested calls takes about 0.4 s with sanitizers. */
    {
        static const char *const loops[] = {
            "while true do pcall(function() while true do end end) end\n",
            "local function f() while true do pcall(f) end end\nf()\n",
            "while true do pcall(coroutine.wrap(function() while true do end end)) end\n",
            "while true do coroutine.resume(coroutine.create(function()\n"
            "  while true do pcall(function() while true do end end) end\n"
            "end)) end\n",
            /* Lua turns hooks off while it calls these two after the error */
            "local function loop() while true do end end\n"
            "while true do xpcall(loop, loop) end\n",
            "coroutine.wrap(function()\n"
            "  local x <close> = setmetatable({}, { __close = function() while true do end end })\n"
            "  while true do end\n"
            "end)()\n",
            "local function nest(n) while true do pcall(function()\n"
            "  if n == 0 then while true do end end\n"
            "  coroutine.wrap(nest)(n - 1)\n"
            "end) end end\nnest(4)\n",
        };
        for (size_t i = 0; i < SDL_arraysize(loops); i++) {
            uint64_t t0 = SDL_GetTicks();
            bool ok = reload_lua_string(&settings, &engine, loops[i], &diff,
                                        error, sizeof error);
            uint64_t elapsed = SDL_GetTicks() - t0;
            config_check(!ok && elapsed < 1000 && strstr(error, "budget exceeded"),
                         "a Lua loop that catches the watchdog's error is aborted within 1s",
                         &failures);
        }
    }

    /* termica replaces these functions; they must behave as Lua's own */
    text = "local ok, why = xpcall(error, function(e) return e .. '!' end, 'x')\n"
           "assert(not ok and why == 'x!')\n"
           "assert(select('#', xpcall(function(...) return ... end, print, 1, nil, 3)) == 4)\n"
           "assert(not pcall(xpcall, print))\n"
           "local co = coroutine.wrap(function()\n"
           "  return xpcall(function() return coroutine.yield(1) end, print) end)\n"
           "assert(co() == 1)\n"
           "local ok, v = co(7) assert(ok and v == 7)\n"
           "local c = coroutine.create(function(a, b)\n"
           "  local x = coroutine.yield(a + b) error('e' .. x, 0) end)\n"
           "local ok, sum = coroutine.resume(c, 1, 2) assert(ok and sum == 3)\n"
           "local ok, why = coroutine.resume(c, 'x') assert(not ok and why == 'ex')\n"
           "assert(not coroutine.resume(c) and coroutine.status(c) == 'dead')\n"
           "local closed\n"
           "local ok, why = pcall(coroutine.wrap(function()\n"
           "  local x <close> = setmetatable({}, { __close = function() closed = true end })\n"
           "  error('w', 0) end))\n"
           "assert(not ok and why:find('w$') and closed)\n"
           "assert(not pcall(coroutine.resume, 1) and not pcall(coroutine.wrap, 1))\n"
           "return {}\n";
    config_check(reload_lua_string(&settings, &engine, text, &diff, error, sizeof error),
                 "xpcall, coroutine.wrap and coroutine.resume work as in Lua", &failures);

    /* Memory cap test */
    {
        text = "local t = {}\n"
               "while true do t[#t + 1] = string.rep('x', 1024 * 1024) end\n";
        bool ok = reload_lua_string(&settings, &engine, text, &diff,
                                    error, sizeof error);
        config_check(!ok, "runaway Lua memory allocation hits 32 MiB cap",
                     &failures);
    }

    /* require() module import and watched path recording */
    {
        char tmp_dir[256];
        char mod_path[300];
        char cfg_path[300];
        const char *const *watched = nullptr;
        int wcount = 0;

        snprintf(tmp_dir, sizeof tmp_dir, "termica-lua-test-%llu",
                 (unsigned long long)SDL_GetTicksNS());
        SDL_CreateDirectory(tmp_dir);
        snprintf(mod_path, sizeof mod_path, "%s/helper_mod.lua", tmp_dir);
        snprintf(cfg_path, sizeof cfg_path, "%s/termica.lua", tmp_dir);

        if (write_text_file(mod_path, "return { size = 16.5 }\n") &&
            write_text_file(cfg_path,
                            "local h = require('helper_mod')\n"
                            "return { font = { size = h.size } }\n")) {
            LuaEngine *mod_eng = lua_engine_create(tmp_dir, error, sizeof error);
            Settings mod_s = {};
            settings_default(&mod_s);
            config_check(mod_eng != nullptr &&
                         lua_engine_load_file(mod_eng, cfg_path, &mod_s,
                                              error, sizeof error) &&
                         mod_s.point_size == 16.5f,
                         "require() loads module relative to config_dir",
                         &failures);
            wcount = lua_engine_watched_paths(mod_eng, &watched);
            bool saw_helper = false;
            for (int i = 0; i < wcount; i++) {
                if (strstr(watched[i], "helper_mod.lua") != nullptr)
                    saw_helper = true;
            }
            config_check(saw_helper,
                         "require() records module path in watched list",
                         &failures);
            lua_engine_destroy(mod_eng);
        } else {
            config_check(false, "created temporary Lua module test files",
                         &failures);
        }
        SDL_RemovePath(cfg_path);
        SDL_RemovePath(mod_path);
        SDL_RemovePath(tmp_dir);
    }

    /* Key callbacks & proxy invalidation after return */
    {
        text = "local termica = require('termica')\n"
               "_G.saved_win = nil\n"
               "return {\n"
               "  keys = {\n"
               "    ['Ctrl+Alt+K'] = function(win, pane)\n"
               "      _G.saved_win = win\n"
               "      _G.callback_ran = true\n"
               "    end,\n"
               "    { key = 'J', mods = 'CTRL|SHIFT', action = termica.action.Copy },\n"
               "    ['Ctrl+Alt+L'] = termica.action_callback(function(win, pane)\n"
               "      _G.saved_win:request_redraw()\n"
               "    end),\n"
               "  }\n"
               "}\n";
        config_check(reload_lua_string(&settings, &engine, text, &diff,
                                       error, sizeof error),
                     "map + array keys with Lua callbacks load", &failures);
        KeyBinding kb = {};
        config_check(keys_lookup_binding(&settings.keys, SDL_SCANCODE_J,
                                         SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT, &kb) &&
                     kb.action == KEY_ACTION_COPY,
                     "array-form key entry binds Copy", &failures);
        config_check(keys_lookup_binding(&settings.keys, SDL_SCANCODE_K,
                                         SDL_KMOD_LCTRL | SDL_KMOD_LALT, &kb) &&
                     kb.action == KEY_ACTION_LUA_CALLBACK &&
                     lua_engine_call_key_action(engine, nullptr, kb.lua_ref,
                                                error, sizeof error),
                     "Lua key callback runs", &failures);
        config_check(keys_lookup_binding(&settings.keys, SDL_SCANCODE_L,
                                         SDL_KMOD_LCTRL | SDL_KMOD_LALT, &kb) &&
                     kb.action == KEY_ACTION_LUA_CALLBACK &&
                     !lua_engine_call_key_action(engine, nullptr, kb.lua_ref,
                                                 error, sizeof error),
                     "stashed window proxy is invalidated after callback return",
                     &failures);
    }

    /* DrawContext recording + command cap */
    {
        LuaEngine *draw_eng = lua_engine_create("", error, sizeof error);
        LuaDrawList list = {};
        void *guard = nullptr;
        const char *draw_script =
            "local termica = require('termica')\n"
            "local frame = 0\n"
            "termica.on('render-overlay', function(ctx)\n"
            "  frame = frame + 1\n"
            "  if frame == 2 then\n"
            "    ctx:text(string.rep('x', 16383), 0, 0, '#ffffff')\n"
            "    ctx:text('overflow', 0, 0, '#ffffff')\n"
            "    return\n"
            "  elseif frame == 3 then\n"
            "    ctx:text('reused', 0, 0, '#ffffff')\n"
            "    return\n"
            "  end\n"
            "  ctx:fill_rect(0, 0, ctx.width, 4, '#88c0d0ff')\n"
            "  ctx:stroke_rect(2, 2, 20, 10, { 255, 0, 128, 200 }, 2)\n"
            "  ctx:rounded_rect(4, 4, 30, 12, 4, '#112233', '#ffffff')\n"
            "  ctx:line(0, 0, 10, 10, '#abcdef')\n"
            "  ctx:text('hi', 8, 8, '#ffffff', { bold = true, bar_font = true })\n"
            "  ctx:image('logo.png', 1, 2, 16, 16, 0.5)\n"
            "  ctx:request_redraw(33)\n"
            "end)\n"
            "return {}\n";
        Settings draw_s = {};
        settings_default(&draw_s);
        config_check(draw_eng &&
                     lua_engine_load_string(draw_eng, draw_script,
                                            strlen(draw_script), "=draw",
                                            &draw_s, error, sizeof error) &&
                     lua_engine_has_hook(draw_eng, LUA_HOOK_RENDER_OVERLAY),
                     "render-overlay Lua hook registers", &failures);

        TestCtxPack pack = { &list, &guard };
        bool hook_ok = lua_engine_call_hook(draw_eng, LUA_HOOK_RENDER_OVERLAY,
                                            test_push_draw_ctx, &pack,
                                            error, sizeof error);
        lua_render_release_context(guard);
        config_check(hook_ok && list.count == 6 && list.redraw_delay_ms == 33 &&
                     list.cmds[0].op == LUA_DRAW_FILL_RECT &&
                     list.cmds[2].op == LUA_DRAW_ROUNDED_RECT &&
                     list.cmds[2].has_border &&
                     list.cmds[4].op == LUA_DRAW_TEXT &&
                     list.cmds[4].bold && list.cmds[4].bar_font &&
                     strcmp(list.arena + list.cmds[4].text_offset, "hi") == 0 &&
                     list.cmds[5].op == LUA_DRAW_IMAGE,
                     "DrawContext records 2D primitives and redraw delay",
                     &failures);
        guard = nullptr;
        hook_ok = lua_engine_call_hook(draw_eng, LUA_HOOK_RENDER_OVERLAY,
                                       test_push_draw_ctx, &pack,
                                       error, sizeof error);
        lua_render_release_context(guard);
        config_check(hook_ok && list.redraw_delay_ms == 0 && list.count == 1 &&
                     list.cmds[0].op == LUA_DRAW_TEXT &&
                     strlen(list.arena + list.cmds[0].text_offset) ==
                         LUA_RENDER_TEXT_ARENA - 1,
                     "DrawContext accepts the exact arena limit and drops overflow",
                     &failures);

        guard = nullptr;
        hook_ok = lua_engine_call_hook(draw_eng, LUA_HOOK_RENDER_OVERLAY,
                                       test_push_draw_ctx, &pack,
                                       error, sizeof error);
        lua_render_release_context(guard);
        config_check(hook_ok && list.count == 1 && list.cmds[0].op == LUA_DRAW_TEXT &&
                     strcmp(list.arena + list.cmds[0].text_offset, "reused") == 0,
                     "DrawContext reuses a full arena on the next frame", &failures);
        lua_engine_destroy(draw_eng);
    }

    /* ui_overrides.toml save, load, apply, and reconciliation */
    {
        char ov_path[128];
        snprintf(ov_path, sizeof ov_path, "termica-ov-test-%llu.toml",
                 (unsigned long long)SDL_GetTicksNS());
        UiOverrides ov = {
            .has_opacity   = true,
            .opacity       = 0.65f,
            .has_backdrop  = true,
            .backdrop      = 4,
            .has_tab_bar   = true,
            .tab_bar       = false,
        };
        UiOverrides loaded = {};
        Settings base1 = {}, base2 = {}, eff = {};

        config_check(ui_overrides_save_path(ov_path, &ov) &&
                     ui_overrides_load_path(ov_path, &loaded) &&
                     loaded.has_opacity && loaded.opacity > 0.64f &&
                     loaded.opacity < 0.66f &&
                     loaded.has_backdrop && loaded.backdrop == 4 &&
                     loaded.has_tab_bar && !loaded.tab_bar,
                     "ui_overrides.toml saves and reloads atomically",
                     &failures);

        settings_default(&base1);
        eff = base1;
        ui_overrides_apply(&loaded, &eff);
        config_check(eff.panel_opacity > 0.64f && eff.backdrop == 4 &&
                     !eff.tab_bar,
                     "ui_overrides_apply overlays onto base settings",
                     &failures);

        base2 = base1;
        base2.panel_opacity = 0.80f; /* user changed opacity in termica.lua */
        config_check(ui_overrides_reconcile(&loaded, &base1, &base2) &&
                     !loaded.has_opacity && loaded.has_backdrop,
                     "ui_overrides_reconcile clears override when termica.lua changes key",
                     &failures);
        SDL_RemovePath(ov_path);
    }

    lua_engine_destroy(engine);

    /* Unchanged statusbar.toml & cava coverage */
    statusbar_default(&statusbar);
    text = "[font]\nsize = 16\n[directory]\ntruncation_length = 2\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) && changed &&
                 statusbar.point_size == 16.0f,
                 "statusbar reload reports changes", &failures);
    text = "[font]\nsize = 12\n[directory]\ntruncation_length = -1\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error) &&
                 statusbar.point_size == 16.0f,
                 "invalid statusbar reload is transactional", &failures);
    text = "# blank\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) && changed &&
                 statusbar.point_size == 11.0f,
                 "empty statusbar reload restores defaults", &failures);

    text = "height = 999\n"
           "format = \"$image.logo $directory\"\n"
           "right_format = \"$image.banner $time\"\n"
           "[image.logo]\n"
           "path = 'assets/icons/termica-16.png'\n"
           "height = 16\n"
           "scale_mode = \"nearest\"\n"
           "[image.banner]\n"
           "path = 'banner.svg'\n"
           "height = 200\n"
           "width = 9999\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) && changed &&
                 statusbar.height == STATUSBAR_HEIGHT_MAX &&
                 statusbar.image_count == 2 &&
                 strcmp(statusbar.images[0].name, "logo") == 0 &&
                 statusbar.images[0].height == 16 &&
                 statusbar.images[0].scale_mode == STATUSBAR_SCALE_NEAREST &&
                 strcmp(statusbar.images[1].name, "banner") == 0 &&
                 statusbar.images[1].height == STATUSBAR_HEIGHT_MAX &&
                 statusbar.images[1].width == STATUSBAR_IMAGE_WIDTH_MAX,
                 "statusbar height and named image modules parse and clamp to max",
                 &failures);
    {
        StatusbarState st;
        StatusbarRun runs[16];
        char line[256];
        int count;

        memset(&st, 0, sizeof st);
        st.directory.value = "termica";
        count = statusbar_render(&statusbar, &st, statusbar.format,
                                 line, sizeof line, runs, 16);
        config_check(count >= 2 && runs[0].image_index == 0 &&
                     runs[1].image_index == -1,
                     "$image.<name> emits an inline image run before text",
                     &failures);
    }
    text = "height = -5\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "negative statusbar height is refused", &failures);

    statusbar_default(&statusbar);
    config_check(!statusbar_uses_module(&statusbar, STATUSBAR_CAVA),
                 "default statusbar does not activate cava", &failures);
    text = "center_format = \"$cava\"\n"
           "[cava]\n"
           "bars = 16\n"
           "framerate = 60\n"
           "hide_when_silent = true\n"
           "bar_chars = \"_.oO\"\n"
           "cava_path = \"/usr/bin/cava\"\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) &&
                 statusbar_uses_module(&statusbar, STATUSBAR_CAVA) &&
                 statusbar.modules[STATUSBAR_CAVA].bars == 16 &&
                 statusbar.modules[STATUSBAR_CAVA].framerate == 60 &&
                 statusbar.modules[STATUSBAR_CAVA].hide_when_silent &&
                 statusbar_cava_glyph_count(&statusbar) == 4 &&
                 strcmp(statusbar.modules[STATUSBAR_CAVA].cava_path, "/usr/bin/cava") == 0,
                 "[cava] module parses and activates on $cava", &failures);
    {
        uint8_t levels[8];
        char bars_out[64];
        StatusbarState st;
        StatusbarRun runs[8];
        char line[128];
        int n = cava_parse_frame("0;1;2;3;9;", 10, 3, levels, 8);
        int run_count;

        config_check(n == 5 && levels[0] == 0 && levels[1] == 1 &&
                     levels[2] == 2 && levels[3] == 3 && levels[4] == 3,
                     "cava_parse_frame parses and clamps raw ASCII frames",
                     &failures);
        statusbar_cava_format_bars(&statusbar, levels, n, bars_out, sizeof bars_out);
        config_check(strcmp(bars_out, "_.oOO") == 0,
                     "statusbar_cava_format_bars maps levels to bar_chars",
                     &failures);
        memset(&st, 0, sizeof st);
        st.cava.value = bars_out;
        run_count = statusbar_render(&statusbar, &st, "$cava", line, sizeof line,
                                     runs, 8);
        config_check(run_count == 1 && strcmp(line, "_.oOO") == 0,
                     "$cava renders formatted equalizer bars", &failures);
    }
    text = "[cava]\nbars = 999\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "out-of-range [cava] bars is refused on reload", &failures);
    text = "center_format = \"$cava\"\n"
           "[cava]\n"
           "bars = 6\n"
           "bar_style = \"centered\"\n"
           "bar_width = 2\n"
           "bar_gap = 4\n"
           "bar_height = 24\n"
           "style = \"fg:#8b95ff\"\n"
           "symbol = \"♪ \"\n"
           "format = \"[$symbol$value]($style)\"\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) &&
                 statusbar.modules[STATUSBAR_CAVA].bar_style == STATUSBAR_CAVA_CENTERED &&
                 statusbar.modules[STATUSBAR_CAVA].bar_width == 2 &&
                 statusbar.modules[STATUSBAR_CAVA].bar_gap == 4 &&
                 statusbar.modules[STATUSBAR_CAVA].bar_height == 24 &&
                 statusbar_cava_max_level(&statusbar) == 100,
                 "[cava] native centered bar options parse and set high-res max_level",
                 &failures);
    {
        uint8_t levels[6] = { 0, 25, 50, 100, 50, 0 };
        StatusbarState st;
        StatusbarRun runs[8];
        char line[128];
        char formatted[4096];
        Statusbar roundtrip;
        int run_count;

        memset(&st, 0, sizeof st);
        run_count = statusbar_render(&statusbar, &st, "$cava", line, sizeof line,
                                     runs, 8);
        config_check(run_count == 0,
                     "native $cava collapses when no levels are present",
                     &failures);

        st.cava_levels = levels;
        st.cava_level_count = 6;
        st.cava_max_level = 100;
        run_count = statusbar_render(&statusbar, &st, "$cava", line, sizeof line,
                                     runs, 8);
        config_check(run_count == 2 &&
                     !runs[0].cava_bars &&
                     strcmp(line, "♪ ") == 0 &&
                     runs[1].cava_bars &&
                     runs[1].style.has_fg &&
                     runs[1].style.fg.r == 0x8b &&
                     runs[1].style.fg.g == 0x95 &&
                     runs[1].style.fg.b == 0xff,
                     "native $cava emits symbol text run and styled cava_bars run",
                     &failures);

        statusbar_format(&statusbar, formatted, sizeof formatted);
        statusbar_default(&roundtrip);
        config_check(statusbar_reload_text(&roundtrip, formatted, strlen(formatted),
                                           &changed, error, sizeof error) &&
                     roundtrip.modules[STATUSBAR_CAVA].bar_style == STATUSBAR_CAVA_CENTERED &&
                     roundtrip.modules[STATUSBAR_CAVA].bar_width == 2 &&
                     roundtrip.modules[STATUSBAR_CAVA].bar_gap == 4 &&
                     roundtrip.modules[STATUSBAR_CAVA].bar_height == 24,
                     "[cava] native bar options round-trip through statusbar_format",
                     &failures);
    }
    text = "[cava]\nbar_style = \"wave\"\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "invalid [cava] bar_style is refused on reload", &failures);
    text = "[cava]\nbar_width = 0\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "out-of-range [cava] bar_width is refused on reload", &failures);
    text = "[cava]\nbar_gap = 99\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "out-of-range [cava] bar_gap is refused on reload", &failures);
    text = "[cava]\nbar_height = 999\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "out-of-range [cava] bar_height is refused on reload", &failures);

    /* Hybrid TOML loader (`termica.parse_toml` / `termica.load_toml`),
     * `config.statusbar` / `config.top_bar` overlays, and `$custom.<name>`. */
    {
        char base_dir[256];
        char toml_file[512];
        LuaEngine *hb_eng = nullptr;
        Settings hb_settings = {};
        Statusbar base_sb, eff_sb, top_sb;
        const char *const *watched = nullptr;
        int watched_count;

        snprintf(base_dir, sizeof base_dir, "termica-hybrid-test-%llu",
                 (unsigned long long)SDL_GetTicksNS());
        if (SDL_CreateDirectory(base_dir) &&
            snprintf(toml_file, sizeof toml_file, "%s/dev_preset.toml", base_dir) <
                (int)sizeof toml_file) {
            const char *preset_toml =
                "right_format = \"$custom.k8s $custom.quota $custom.empty $time\"\n"
                "[directory]\n"
                "truncation_length = 4\n"
                "[custom.k8s]\n"
                "format = \"[$symbol$value]($style)\"\n"
                "symbol = \"K8S:\"\n"
                "style = \"fg:#7dcfff bold\"\n"
                "style_warning = \"fg:#e0af68 bold\"\n"
                "style_critical = \"fg:#f7768e bold\"\n"
                "[custom.quota]\n"
                "format = \"[$symbol$value]($style)\"\n"
                "symbol = \"Q:\"\n"
                "display = \"percent\"\n";
            config_check(write_text_file(toml_file, preset_toml),
                         "wrote temporary dev_preset.toml", &failures);

            hb_eng = lua_engine_create(base_dir, error, sizeof error);
            config_check(hb_eng != nullptr, "created LuaEngine for hybrid bar tests",
                         &failures);
            if (hb_eng) {
                const char *hb_lua =
                    "local termica = require('termica')\n"
                    "local cfg = termica.config_builder()\n"
                    "local parsed = termica.parse_toml('arr = [1, 2, 3]\\nflag = true\\ndt = 2026-12-08\\n[sub]\\npi = 3.5\\n')\n"
                    "assert(parsed.arr[2] == 2 and parsed.flag == true and parsed.sub.pi == 3.5)\n"
                    "assert(parsed.dt == '2026-12-08')\n"
                    "local preset = termica.load_toml('dev_preset.toml')\n"
                    "cfg.statusbar = termica.statusbar.merge(preset, {\n"
                    "  center_format = '$git_branch',\n"
                    "})\n"
                    "cfg.top_bar = {\n"
                    "  inherit = false,\n"
                    "  format = '$custom.k8s',\n"
                    "  height = 28,\n"
                    "}\n"
                    "_G.unused_calls = 0\n"
                    "termica.statusbar.register('unused_mod', function()\n"
                    "  _G.unused_calls = _G.unused_calls + 1\n"
                    "  return 'should-not-run'\n"
                    "end)\n"
                    "termica.statusbar.register('k8s', {\n"
                    "  interval_ms = 50,\n" /* clamped to >= 250ms */
                    "  on_change = true,\n"
                    "  update = function()\n"
                    "    return { value = 'prod-eu', severity = 'warn' }\n"
                    "  end,\n"
                    "})\n"
                    "termica.statusbar.register('quota', {\n"
                    "  interval_ms = 0,\n"
                    "  value = { remaining = 45, total = 300 },\n"
                    "})\n"
                    "termica.statusbar.register('empty', function()\n"
                    "  return nil\n"
                    "end)\n"
                    "return cfg\n";
                settings_default(&hb_settings);
                config_check(lua_engine_load_string(hb_eng, hb_lua, strlen(hb_lua),
                                                    "=hybrid", &hb_settings,
                                                    error, sizeof error),
                             "loaded hybrid TOML + custom bar Lua config",
                             &failures);

                watched_count = lua_engine_watched_paths(hb_eng, &watched);
                config_check(watched_count == 1 && watched &&
                             strstr(watched[0], "dev_preset.toml") != NULL,
                             "termica.load_toml registers TOML path with file watcher",
                             &failures);

                /* Base statusbar.toml is preserved in memory while Lua overlays it. */
                statusbar_default(&base_sb);
                snprintf(base_sb.format, sizeof base_sb.format, "%s", "BASE_LEFT");
                eff_sb = base_sb;
                config_check(lua_engine_bar_inherits_base(hb_eng, false),
                             "config.statusbar inherits base by default", &failures);
                lua_engine_seed_bar_defaults(hb_eng, &eff_sb);
                config_check(lua_engine_apply_bar_overlay(hb_eng, false, &eff_sb,
                                                          error, sizeof error) &&
                             strcmp(eff_sb.format, "BASE_LEFT") == 0 &&
                             strcmp(eff_sb.center_format, "$git_branch") == 0 &&
                             eff_sb.modules[STATUSBAR_DIRECTORY].truncation_length == 4,
                             "Lua statusbar overlay preserves base fields and merges TOML preset",
                             &failures);

                statusbar_default(&top_sb);
                snprintf(top_sb.right_format, sizeof top_sb.right_format, "%s", "$disk");
                config_check(!lua_engine_bar_inherits_base(hb_eng, true),
                             "config.top_bar inherit=false disables base inheritance",
                             &failures);
                statusbar_default(&top_sb);
                lua_engine_seed_bar_defaults(hb_eng, &top_sb);
                config_check(lua_engine_apply_bar_overlay(hb_eng, true, &top_sb,
                                                          error, sizeof error) &&
                             strcmp(top_sb.format, "$custom.k8s") == 0 &&
                             top_sb.height == 28,
                             "config.top_bar overlay applies cleanly", &failures);

                /* Tick custom modules and render `$custom.*` segments. */
                config_check(lua_engine_statusbar_is_dirty(hb_eng),
                             "initial custom modules mark statusbar dirty", &failures);
                config_check(lua_engine_tick_statusbar(hb_eng, nullptr,
                                                       &eff_sb, true,
                                                       &top_sb, false),
                             "lua_engine_tick_statusbar evaluates visible custom modules",
                             &failures);
                /* Immediate second tick with no changes must do zero work and return false. */
                config_check(!lua_engine_tick_statusbar(hb_eng, nullptr,
                                                        &eff_sb, true,
                                                        &top_sb, false),
                             "unchanged throttled custom modules do not trigger redraws",
                             &failures);

                {
                    StatusbarState st = {};
                    StatusbarRun runs[16];
                    char line[256];
                    int rc;

                    st.custom_count =
                        lua_engine_custom_statusbar_values(hb_eng, &st.custom);
                    st.time.value = "12:00";
                    rc = statusbar_render(&eff_sb, &st, eff_sb.right_format,
                                          line, sizeof line, runs, 16);
                    /* `$custom.empty ` collapses its trailing space cleanly! */
                    config_check(rc >= 3 &&
                                 strcmp(line, "K8S:prod-eu Q:15% \U000F0954 12:00") == 0 &&
                                 runs[0].style.fg.r == 0xe0 &&
                                 runs[0].style.fg.g == 0xaf &&
                                 runs[0].style.fg.b == 0x68,
                                 "$custom modules render warning style, percent display, and collapse nil",
                                 &failures);
                }

                lua_engine_destroy(hb_eng);
            }

            /* Reject invalid TOML syntax, invalid bar overlay types, and ensure
             * TomlDocGuard frees C allocations even when Lua raises / hits OOM. */
            {
                LuaEngine *bad_eng = nullptr;
                Settings tmp = {};
                settings_default(&tmp);
                config_check(!reload_lua_string(
                                 &tmp, &bad_eng,
                                 "local t = require('termica'); t.parse_toml('bad = [1,')\nreturn {}",
                                 nullptr, error, sizeof error),
                             "invalid inline TOML is rejected cleanly", &failures);
                config_check(!reload_lua_string(
                                 &tmp, &bad_eng,
                                 "return { statusbar = { height = -10 } }",
                                 nullptr, error, sizeof error),
                             "negative config.statusbar.height is rejected", &failures);
                config_check(!reload_lua_string(
                                 &tmp, &bad_eng,
                                 "return { statusbar = { directory = { style = 'fg:notacolor' } } }",
                                 nullptr, error, sizeof error),
                             "invalid config.statusbar style is rejected", &failures);

                /* Watchdog isolation on infinite-looping custom module update. */
                if (reload_lua_string(
                        &tmp, &bad_eng,
                        "local t = require('termica')\n"
                        "t.statusbar.register('hang', function() while true do end end)\n"
                        "return { statusbar = { format = '$custom.hang' } }\n",
                        nullptr, error, sizeof error)) {
                    Statusbar hang_sb;
                    statusbar_default(&hang_sb);
                    lua_engine_seed_bar_defaults(bad_eng, &hang_sb);
                    (void)lua_engine_apply_bar_overlay(bad_eng, false, &hang_sb,
                                                       error, sizeof error);
                    config_check(!lua_engine_tick_statusbar(bad_eng, nullptr,
                                                            &hang_sb, true,
                                                            nullptr, false),
                                 "4ms watchdog aborts infinite-loop custom statusbar module",
                                 &failures);
                    lua_engine_destroy(bad_eng);
                } else {
                    config_check(false, "loaded watchdog custom module test", &failures);
                }
            }

                /* OOM safety + steady-state GC memory stability + micro-benchmark. */
                {
                    LuaEngine *oom_eng = lua_engine_create(base_dir, error, sizeof error);
                    if (oom_eng) {
                        Settings oom_s = {};
                        settings_default(&oom_s);
                        /* Exhaust nearly all of the 32 MiB Lua cap, then trigger parse_toml
                         * so push_toml_datum hits LUA_ERRMEM while TomlDocGuard holds a live
                         * toml_result_t; ASan/lua_close verifies __gc frees it cleanly. */
                        const char *oom_lua =
                            "local t = require('termica')\n"
                            "local sink = {}\n"
                            "local chunk = string.rep('x', 65536)\n"
                            "pcall(function()\n"
                            "  for i = 1, 600 do sink[i] = chunk .. tostring(i) end\n"
                            "end)\n"
                            "local big_toml = {}\n"
                            "for i = 1, 800 do big_toml[i] = string.format('[t%d]\\nk = \"val_%d\"\\n', i, i) end\n"
                            "local src = table.concat(big_toml)\n"
                            "pcall(t.parse_toml, src)\n"
                            "sink = nil\n"
                            "collectgarbage('collect')\n"
                            "return {}\n";
                        (void)lua_engine_load_string(oom_eng, oom_lua, strlen(oom_lua),
                                                     "=oom", &oom_s, error, sizeof error);
                        lua_engine_destroy(oom_eng);
                        config_check(true,
                                     "TomlDocGuard survives LUA_ERRMEM without leaking or crashing",
                                     &failures);
                    }

                    /* Steady-state memory & latency check across 500 ticks + 10,000 renders. */
                    LuaEngine *perf_eng = lua_engine_create(base_dir, error, sizeof error);
                    if (perf_eng) {
                        Settings ps = {};
                        Statusbar psb;
                        const char *perf_lua =
                            "local t = require('termica')\n"
                            "local cfg = t.config_builder()\n"
                            "local p = t.load_toml('dev_preset.toml')\n"
                            "cfg.statusbar = p\n"
                            "local n = 0\n"
                            "t.statusbar.register('k8s', {\n"
                            "  interval_ms = 0, on_change = true,\n"
                            "  update = function()\n"
                            "    n = n + 1\n"
                            "    return { value = 'ctx-' .. (n % 8), severity = (n % 2 == 0) and 'warn' or 'ok' }\n"
                            "  end,\n"
                            "})\n"
                            "t.statusbar.register('quota', { interval_ms = 0, value = { remaining = 210, total = 300 } })\n"
                            "return cfg\n";
                        settings_default(&ps);
                        statusbar_default(&psb);
                        if (lua_engine_load_string(perf_eng, perf_lua, strlen(perf_lua),
                                                   "=perf", &ps, error, sizeof error)) {
                            lua_engine_seed_bar_defaults(perf_eng, &psb);
                            (void)lua_engine_apply_bar_overlay(perf_eng, false, &psb,
                                                               error, sizeof error);
                            /* Warm up and record baseline memory. */
                            for (int w = 0; w < 20; w++) {
                                lua_engine_mark_statusbar_dirty(perf_eng);
                                (void)lua_engine_tick_statusbar(perf_eng, nullptr,
                                                                &psb, true, nullptr, false);
                                lua_engine_gc_step(perf_eng);
                            }
                            size_t mem_before = lua_engine_memory_used(perf_eng);
                            uint64_t t0 = SDL_GetTicksNS();
                            for (int it = 0; it < 500; it++) {
                                lua_engine_mark_statusbar_dirty(perf_eng);
                                (void)lua_engine_tick_statusbar(perf_eng, nullptr,
                                                                &psb, true, nullptr, false);
                                lua_engine_gc_step(perf_eng);
                            }
                            uint64_t t1 = SDL_GetTicksNS();
                            size_t mem_after = lua_engine_memory_used(perf_eng);

                            uint64_t t_skip0 = SDL_GetTicksNS();
                            for (int it = 0; it < 10000; it++) {
                                (void)lua_engine_tick_statusbar(perf_eng, nullptr,
                                                                &psb, true, nullptr, false);
                            }
                            uint64_t t_skip1 = SDL_GetTicksNS();

                            StatusbarState pst = {};
                            StatusbarRun pruns[16];
                            char pline[256];
                            pst.custom_count =
                                lua_engine_custom_statusbar_values(perf_eng, &pst.custom);
                            pst.time.value = "12:34";
                            uint64_t t_ren0 = SDL_GetTicksNS();
                            for (int it = 0; it < 10000; it++) {
                                (void)statusbar_render(&psb, &pst, psb.right_format,
                                                       pline, sizeof pline, pruns, 16);
                            }
                            uint64_t t_ren1 = SDL_GetTicksNS();

                            double update_us = (double)(t1 - t0) / 500.0 / 1000.0;
                            double skip_ns   = (double)(t_skip1 - t_skip0) / 10000.0;
                            double render_us = (double)(t_ren1 - t_ren0) / 10000.0 / 1000.0;
                            printf("  [perf] custom bar update=%.2f us, idle-tick=%.1f ns, render=%.2f us, lua_mem=%zu->%zu B\n",
                                   update_us, skip_ns, render_us, mem_before, mem_after);

                            config_check(mem_after <= mem_before + 16384 &&
                                         mem_after < 512 * 1024,
                                         "steady-state custom statusbar updates keep Lua heap bounded",
                                         &failures);
                        }
                        lua_engine_destroy(perf_eng);
                    }

                    /* A callback that declares no parameters lets Lua reuse
                     * the argument slots; a collection inside it must not
                     * free the window proxy the caller marks dead after the
                     * call (the sanitizer run reports the use after free). */
                    LuaEngine *gc_eng = lua_engine_create(base_dir, error, sizeof error);
                    if (gc_eng) {
                        Settings gs = {};
                        Statusbar gsb;
                        const char *gc_lua =
                            "local t = require('termica')\n"
                            "local cfg = t.config_builder()\n"
                            "cfg.statusbar = t.load_toml('dev_preset.toml')\n"
                            "t.statusbar.register('k8s', { interval_ms = 0, on_change = true,\n"
                            "  update = function()\n"
                            "    local junk = {}\n"
                            "    for i = 1, 64 do junk[i] = { i } end\n"
                            "    junk = nil\n"
                            "    collectgarbage('collect')\n"
                            "    return { value = 'ok' }\n"
                            "  end })\n"
                            "return cfg\n";
                        bool gc_ok;
                        settings_default(&gs);
                        statusbar_default(&gsb);
                        gc_ok = lua_engine_load_string(gc_eng, gc_lua, strlen(gc_lua),
                                                       "=gc", &gs, error, sizeof error);
                        if (gc_ok) {
                            lua_engine_seed_bar_defaults(gc_eng, &gsb);
                            (void)lua_engine_apply_bar_overlay(gc_eng, false, &gsb,
                                                               error, sizeof error);
                            for (int g = 0; g < 4; g++) {
                                lua_engine_mark_statusbar_dirty(gc_eng);
                                (void)lua_engine_tick_statusbar(gc_eng, nullptr, &gsb,
                                                                true, nullptr, false);
                            }
                        }
                        config_check(gc_ok,
                                     "a collection inside a callback keeps its proxies alive",
                                     &failures);
                        lua_engine_destroy(gc_eng);
                    }
                }

            /* Non-blocking `termica.spawn_async` pushes `$custom.weather` updates
             * without blocking config evaluation or leaking on destroy. */
            {
                LuaEngine *async_eng = lua_engine_create(base_dir, error, sizeof error);
                Settings async_s = {};
                Statusbar async_sb;
                const char *async_lua =
                    "local termica = require('termica')\n"
                    "local cmd = termica.platform == 'windows'\n"
                    "  and { 'cmd.exe', '/c', 'echo o^|Sunny^|+21C^|+20C^|40%^|5km/h' }\n"
                    "  or  { 'sh', '-c', 'printf \"o|Sunny|+21C|+20C|40%|5km/h\\n\"' }\n"
                    "termica.statusbar.register('weather', { interval_ms = 0 })\n"
                    "local ok = termica.spawn_async(cmd, { timeout_ms = 5000 }, function(code, out, timed_out)\n"
                    "  if not timed_out and code == 0 and out:find('Sunny', 1, true) then\n"
                    "    termica.statusbar.set('weather', { symbol = 'W:', value = '21C' })\n"
                    "  end\n"
                    "end)\n"
                    "assert(ok == true)\n"
                    "return { statusbar = { inherit = false, right_format = '$custom.weather' } }\n";
                settings_default(&async_s);
                statusbar_default(&async_sb);
                if (async_eng &&
                    lua_engine_load_string(async_eng, async_lua, strlen(async_lua),
                                           "=async_weather", &async_s, error, sizeof error) &&
                    lua_engine_apply_bar_overlay(async_eng, false, &async_sb, error, sizeof error)) {
                    bool updated = false;
                    for (int attempt = 0; attempt < 100 && !updated; attempt++) {
                        SDL_Delay(20);
                        updated = lua_engine_tick_statusbar(async_eng, nullptr,
                                                            &async_sb, true, nullptr, false);
                    }
                    StatusbarState ast = {};
                    StatusbarRun aruns[8];
                    char aline[128];
                    ast.custom_count = lua_engine_custom_statusbar_values(async_eng, &ast.custom);
                    int arc = statusbar_render(&async_sb, &ast, async_sb.right_format,
                                               aline, sizeof aline, aruns, 8);
                    config_check(updated && arc >= 1 && strcmp(aline, "W:21C") == 0,
                                 "termica.spawn_async updates $custom.weather asynchronously",
                                 &failures);
                } else {
                    config_check(false, "loaded async_weather Lua config", &failures);
                }
                lua_engine_destroy(async_eng);
            }

            SDL_RemovePath(toml_file);
        } else {
            config_check(false, "created temporary hybrid-bar test directory",
                         &failures);
        }
        SDL_RemovePath(base_dir);
    }

    /* TOML Theme Engine: search dirs, fallback priority, parsing, listing,
     * Lua API, and ui_overrides persistence/reconciliation */
    {
        char dirs[THEME_MAX_DIRS][512];
        int dcount = theme_search_dirs(dirs, THEME_MAX_DIRS);
        config_check(dcount >= 1,
                     "theme_search_dirs returns at least one directory",
                     &failures);
#ifdef _WIN32
        {
            const char *appdata = SDL_getenv("APPDATA");
            if (appdata && appdata[0]) {
                config_check(strstr(dirs[0], "termica\\themes") != nullptr,
                             "Windows primary theme dir is under APPDATA\\termica\\themes",
                             &failures);
            }
            const char *home = SDL_getenv("USERPROFILE");
            if (!home || !home[0]) home = SDL_getenv("HOME");
            if (home && home[0] && dcount >= 2) {
                bool has_dot_config = false;
                for (int di = 1; di < dcount; di++) {
                    if (strstr(dirs[di], ".config\\termica\\themes") != nullptr)
                        has_dot_config = true;
                }
                config_check(has_dot_config,
                             "Windows theme search dirs include ~/.config/termica/themes fallback",
                             &failures);
            }
        }
#endif

        /* Path traversal and invalid name rejection */
        {
            char stem[THEME_NAME_MAX];
            config_check(theme_normalize_name("tokyo-night", stem, sizeof stem) &&
                         strcmp(stem, "tokyo-night") == 0,
                         "theme_normalize_name accepts valid theme name", &failures);
            config_check(theme_normalize_name("tokyo-night.toml", stem, sizeof stem) &&
                         strcmp(stem, "tokyo-night") == 0,
                         "theme_normalize_name strips .toml suffix", &failures);
            config_check(!theme_normalize_name("../secret", stem, sizeof stem) &&
                         !theme_normalize_name("a/b", stem, sizeof stem) &&
                         !theme_normalize_name("a\\b", stem, sizeof stem) &&
                         !theme_normalize_name("", stem, sizeof stem),
                         "theme_normalize_name rejects path traversal and separators",
                         &failures);
        }

        /* Direct TOML parsing: [colors], [colors.normal], [colors.bright],
         * [colors.selection], accent, metadata, light variant inheritance */
        {
            const char *doc =
                "name = 'Midnight Test'\n"
                "author = 'termica'\n"
                "variant = 'light'\n"
                "[colors]\n"
                "foreground = '#102030'\n"
                "background = '#fafbfc'\n"
                "cursor = '#ff5500'\n"
                "accent = '#7aa2f7'\n"
                "[colors.selection]\n"
                "foreground = '#ffffff'\n"
                "background = '#334455'\n"
                "[colors.normal]\n"
                "red = '#e01122'\n"
                "[colors.bright]\n"
                "blue = '#4488ff'\n";
            ColorScheme sc = {};
            ThemeMeta meta = {};
            config_check(theme_parse_toml(doc, strlen(doc), "midnight-test",
                                          &sc, &meta, error, sizeof error),
                         "theme_parse_toml parses full TOML theme", &failures);
            config_check(strcmp(sc.scheme_name, "midnight-test") == 0 &&
                         strcmp(meta.name, "Midnight Test") == 0 &&
                         strcmp(meta.author, "termica") == 0 &&
                         strcmp(meta.variant, "light") == 0 &&
                         sc.foreground.r == 0x10 && sc.background.r == 0xfa &&
                         sc.cursor.r == 0xff && sc.has_accent &&
                         sc.accent.r == 0x7a && sc.accent.g == 0xa2 &&
                         sc.accent.b == 0xf7 &&
                         sc.has_selection_fg && sc.selection_fg.r == 0xff &&
                         sc.has_selection_bg && sc.selection_bg.r == 0x33 &&
                         sc.palette[1].r == 0xe0 && sc.palette[12].r == 0x44,
                         "theme_parse_toml populates colors, accent, selection, palette, meta",
                         &failures);

            /* Flat top-level keys without [colors] */
            const char *flat =
                "foreground = '#aabbcc'\n"
                "palette = ['#010203', '#112233']\n"
                "red = '#cc0000'\n";
            ColorScheme flat_sc = {};
            config_check(theme_parse_toml(flat, strlen(flat), "flat",
                                          &flat_sc, nullptr, error, sizeof error) &&
                         flat_sc.foreground.r == 0xaa &&
                         flat_sc.palette[0].r == 0x01 &&
                         flat_sc.palette[1].r == 0xcc,
                         "theme_parse_toml accepts flat keys and named override over palette",
                         &failures);

            /* Invalid hex rejected */
            const char *bad = "[colors]\nforeground = 'not-a-color'\n";
            config_check(!theme_parse_toml(bad, strlen(bad), "bad",
                                           &flat_sc, nullptr, error, sizeof error) &&
                         error[0] != '\0',
                         "theme_parse_toml rejects invalid hex color", &failures);
        }

        /* Primary vs fallback directory resolution & listing */
        {
            char troot[512], primary_dir[512], fallback_dir[512];
            char p_shared[512], f_shared[512], f_only[512];
            unsigned long long stamp = (unsigned long long)SDL_GetTicks();
            snprintf(troot, sizeof troot, "termica-theme-test-%llu", stamp);
            snprintf(primary_dir, sizeof primary_dir, "%s/primary", troot);
            snprintf(fallback_dir, sizeof fallback_dir, "%s/fallback", troot);
            snprintf(p_shared, sizeof p_shared, "%s/shared.toml", primary_dir);
            snprintf(f_shared, sizeof f_shared, "%s/shared.toml", fallback_dir);
            snprintf(f_only, sizeof f_only, "%s/fallback-only.toml", fallback_dir);

            if (SDL_CreateDirectory(troot) &&
                SDL_CreateDirectory(primary_dir) &&
                SDL_CreateDirectory(fallback_dir) &&
                write_text_file(p_shared,
                                "name = 'Primary Shared'\n[colors]\nbackground = '#111111'\n") &&
                write_text_file(f_shared,
                                "name = 'Fallback Shared'\n[colors]\nbackground = '#222222'\n") &&
                write_text_file(f_only,
                                "name = 'Fallback Only'\n[colors]\nbackground = '#333333'\n")) {
                const char *search[2] = { primary_dir, fallback_dir };
                ColorScheme sc = {};
                ThemeMeta meta = {};

                config_check(theme_load_from_dirs("shared", search, 2, &sc, &meta,
                                                  error, sizeof error) &&
                             sc.background.r == 0x11 &&
                             strcmp(meta.name, "Primary Shared") == 0,
                             "primary theme dir overrides fallback dir on collision",
                             &failures);
                config_check(theme_load_from_dirs("fallback-only", search, 2, &sc, &meta,
                                                  error, sizeof error) &&
                             sc.background.r == 0x33 &&
                             strcmp(meta.name, "Fallback Only") == 0,
                             "theme engine falls back to secondary dir when absent in primary",
                             &failures);
                config_check(theme_load_from_dirs("light", search, 2, &sc, &meta,
                                                  error, sizeof error) &&
                             strcmp(sc.scheme_name, "light") == 0,
                             "theme engine falls back to built-in light preset",
                             &failures);
                config_check(!theme_load_from_dirs("does-not-exist", search, 2, &sc, &meta,
                                                   error, sizeof error) &&
                             error[0] != '\0',
                             "theme engine reports error for unknown theme",
                             &failures);

                ThemeMeta list[16];
                int listed = theme_list_from_dirs(search, 2, list, 16);
                bool saw_dark = false, saw_light = false, saw_shared = false,
                     saw_fallback = false, shared_is_primary = false;
                for (int li = 0; li < listed; li++) {
                    if (strcmp(list[li].id, "dark") == 0) saw_dark = true;
                    if (strcmp(list[li].id, "light") == 0) saw_light = true;
                    if (strcmp(list[li].id, "fallback-only") == 0) saw_fallback = true;
                    if (strcmp(list[li].id, "shared") == 0) {
                        saw_shared = true;
                        shared_is_primary = strcmp(list[li].name, "Primary Shared") == 0;
                    }
                }
                config_check(listed == 4 && saw_dark && saw_light &&
                             saw_shared && saw_fallback && shared_is_primary,
                             "theme_list_from_dirs merges, deduplicates, and includes built-ins",
                             &failures);
            } else {
                config_check(false, "created temporary theme test directories", &failures);
            }
            SDL_RemovePath(p_shared);
            SDL_RemovePath(f_shared);
            SDL_RemovePath(f_only);
            SDL_RemovePath(primary_dir);
            SDL_RemovePath(fallback_dir);
            SDL_RemovePath(troot);
        }

        /* Lua API: config.theme, config.colors.accent, termica.themes.* */
        {
            Settings ts = {};
            LuaEngine *teng = nullptr;
            const char *lua_code =
                "local termica = require('termica')\n"
                "local dirs = termica.themes.dirs()\n"
                "assert(type(dirs) == 'table' and #dirs >= 1)\n"
                "local list = termica.themes.list()\n"
                "assert(type(list) == 'table' and #list >= 2)\n"
                "local loaded = termica.themes.load('light')\n"
                "assert(loaded and loaded.scheme == 'light' and #loaded.palette == 16)\n"
                "local missing, merr = termica.themes.load('__no_such_theme__')\n"
                "assert(missing == nil and type(merr) == 'string')\n"
                "local cfg = termica.config_builder()\n"
                "cfg.theme = 'light'\n"
                "cfg.colors.accent = '#ffaa22'\n"
                "return cfg\n";
            settings_default(&ts);
            config_check(reload_lua_string(&ts, &teng, lua_code, &diff,
                                           error, sizeof error) &&
                         strcmp(ts.colors.scheme_name, "light") == 0 &&
                         ts.colors.has_accent &&
                         ts.colors.accent.r == 0xff &&
                         ts.colors.accent.g == 0xaa &&
                         ts.colors.accent.b == 0x22,
                         "Lua config.theme, colors.accent, and termica.themes.* work",
                         &failures);
            lua_engine_destroy(teng);
        }

        /* ui_overrides.toml theme persistence & reconciliation */
        {
            char ov_path[128];
            UiOverrides ov = {}, loaded_ov = {};
            Settings base1 = {}, base2 = {}, eff = {};
            snprintf(ov_path, sizeof ov_path, "termica-theme-ov-%llu.toml",
                     (unsigned long long)SDL_GetTicks());
            ov.has_theme = true;
            SDL_strlcpy(ov.theme, "light", sizeof ov.theme);
            config_check(ui_overrides_save_path(ov_path, &ov) &&
                         ui_overrides_load_path(ov_path, &loaded_ov) &&
                         loaded_ov.has_theme &&
                         strcmp(loaded_ov.theme, "light") == 0,
                         "ui_overrides.toml saves and reloads theme override",
                         &failures);
            settings_default(&eff);
            ui_overrides_apply(&loaded_ov, &eff);
            config_check(strcmp(eff.colors.scheme_name, "light") == 0,
                         "ui_overrides_apply applies persisted theme", &failures);
            settings_default(&base1);
            settings_default(&base2);
            colors_preset(&base2.colors, "light");
            config_check(ui_overrides_reconcile(&loaded_ov, &base1, &base2) &&
                         !loaded_ov.has_theme,
                         "ui_overrides_reconcile clears theme override when termica.lua changes it",
                         &failures);
            SDL_RemovePath(ov_path);
        }

        /* IP-007: config.theme = { light, dark } follows the system. */
        {
            Settings ps = {};
            LuaEngine *peng = nullptr;
            UiOverrides pov = {};
            const char *pair =
                "local termica = require('termica')\n"
                "assert(termica.get_appearance() == 'light')\n"
                "local seen\n"
                "for _, t in ipairs(termica.list_themes()) do\n"
                "  if t.id == 'light' then seen = t end\n"
                "end\n"
                "assert(seen and seen.variant == 'light' and #seen.colors == 16 and\n"
                "       seen.background:match('^#%x%x%x%x%x%x$') and seen.name ~= '')\n"
                "local cfg = termica.config_builder()\n"
                "cfg.theme = { light = 'light', dark = 'dark' }\n"
                "cfg.colors.accent = '#123456'\n"
                "return cfg\n";
            const char *dark_pair =
                "local cfg = require('termica').config_builder()\n"
                "cfg.theme = { light = 'light', dark = 'dark' }\n"
                "return cfg\n";
            const char *half =
                "local cfg = require('termica').config_builder()\n"
                "cfg.theme = { light = 'light' }\n"
                "return cfg\n";
            const char *unknown =
                "local cfg = require('termica').config_builder()\n"
                "cfg.theme = { light = '__no_such_theme__', dark = 'dark' }\n"
                "return cfg\n";
            const char *bad_key =
                "local cfg = require('termica').config_builder()\n"
                "cfg.theme = { lite = 'light' }\n"
                "return cfg\n";
            Settings dark_settings = {};

            appearance_set_test_override(1);
            settings_default(&ps);
            config_check(reload_lua_string(&ps, &peng, pair, &diff, error, sizeof error) &&
                             ps.theme_follow_system &&
                             strcmp(ps.colors.scheme_name, "light") == 0 &&
                             ps.colors.has_accent && ps.colors.accent.r == 0x12 &&
                             strcmp(ps.theme_dark, "dark") == 0,
                         "theme pair in light mode: light theme, config.colors on top, "
                         "list_themes and get_appearance work", &failures);
            appearance_set_test_override(0);
            settings_default(&dark_settings);
            config_check(reload_lua_string(&dark_settings, &peng, dark_pair, &diff,
                                           error, sizeof error) &&
                             strcmp(dark_settings.colors.scheme_name, "dark") == 0,
                         "theme pair in dark mode: dark theme", &failures);
            appearance_set_test_override(1);
            config_check(reload_lua_string(&ps, &peng, half, &diff, error, sizeof error) &&
                             ps.theme_dark[0] == '\0' &&
                             strcmp(settings_appearance_theme(&ps, false), "dark") == 0 &&
                             strcmp(settings_appearance_theme(&ps, true), "light") == 0,
                         "a side left out of the theme pair uses the built-in theme",
                         &failures);
            config_check(!reload_lua_string(&ps, &peng, unknown, &diff, error, sizeof error),
                         "an unknown theme in the pair is an error at load", &failures);
            config_check(!reload_lua_string(&ps, &peng, bad_key, &diff, error, sizeof error) &&
                             strstr(error, "light and dark") != nullptr,
                         "the theme pair takes only light and dark", &failures);
            pov.has_theme = true;
            SDL_strlcpy(pov.theme, "light", sizeof pov.theme);
            ui_overrides_apply(&pov, &dark_settings);
            config_check(strcmp(dark_settings.colors.scheme_name, "dark") == 0,
                         "following the system ignores a saved theme override", &failures);
            appearance_set_test_override(-1);
            lua_engine_destroy(peng);
        }

        /* IP-007: the bundled theme picker, driven through fakes for the
         * panel and theme functions it calls. */
        {
            Settings ks = {};
            LuaEngine *keng = nullptr;
            const char *picker =
                "local termica = require('termica')\n"
                "local log, spec, hidden = {}, nil, 0\n"
                "termica.panel = { register = function(s) spec = s end,\n"
                "  show = function() end, focus = function() end,\n"
                "  hide = function() hidden = hidden + 1 end, mark_dirty = function() end }\n"
                "local function theme(id, name)\n"
                "  local c = {} for i = 1, 16 do c[i] = '#102030' end\n"
                "  return { id = id, name = name, variant = 'dark', background = '#000000',\n"
                "           foreground = '#ffffff', colors = c }\n"
                "end\n"
                "termica.list_themes = function()\n"
                "  return { theme('alpha', 'Alpha'), theme('beta', 'Beta'), theme('gamma', 'Gamma') }\n"
                "end\n"
                "termica.get_theme = function() return 'beta' end\n"
                "termica.preview_theme = function(id) log[#log + 1] = 'preview:' .. id return true end\n"
                "termica.set_theme = function(id) log[#log + 1] = 'set:' .. id return true end\n"
                "termica.toast = function() end\n"
                "local function last() return log[#log] end\n"
                "local open = function() termica._open_theme_picker(1000, 800, 1) end\n"
                "open()\n"
                "assert(spec and spec.dock == 'floating' and spec.focusable, 'registered')\n"
                "assert(spec.x == (1000 - spec.width) // 2, 'centred')\n"
                "local texts = {}\n"
                "local ui = setmetatable({}, { __index = function(_, k)\n"
                "  return function(_, a, b, c)\n"
                "    if k == 'text' then texts[#texts + 1] = a end\n"
                "    local fn = type(b) == 'function' and b or (type(c) == 'function' and c)\n"
                "    if fn then fn() end\n"
                "  end end })\n"
                "spec.on_build(ui, {})\n"
                "assert(table.concat(texts, '|'):find('* Beta', 1, true), 'current marked')\n"
                "spec.on_event({ type = 'key', key = 'Down' })\n"
                "assert(last() == 'preview:gamma', 'down previews')\n"
                "spec.on_event({ type = 'key', key = 'Escape' })\n"
                "assert(last() == 'preview:beta' and hidden == 1, 'escape restores')\n"
                "open()\n"
                "spec.on_event({ type = 'key', key = 'A' })\n"
                "spec.on_event({ type = 'key', key = 'L', mods = 0 })\n"
                "spec.on_event({ type = 'key', key = 'Return' })\n"
                "assert(last() == 'set:alpha', 'filter then enter keeps')\n"
                "open()\n"
                "spec.on_event({ type = 'key', key = 'Up' })\n"
                "spec.on_event({ type = 'blur' })\n"
                "assert(last() == 'preview:beta', 'blur restores')\n"
                "open()\n"
                "spec.on_event({ type = 'key', key = 'B', mods = 0x40 })\n"
                "spec.on_event({ type = 'click', id = 'row3', clicks = 2 })\n"
                "assert(last() == 'set:gamma', 'ctrl+letter does not filter; double-click keeps')\n"
                "open()\n"
                "open()\n"
                "assert(last() == 'preview:beta' and hidden == 5, 'second press closes')\n"
                "return termica.config_builder()\n";

            settings_default(&ks);
            bool picker_ok = reload_lua_string(&ks, &keng, picker, &diff, error, sizeof error);
            if (!picker_ok)
                printf("theme picker test: %s\n", error);
            config_check(picker_ok,
                         "theme picker: preview, filter, keep, restore and toggle", &failures);
            lua_engine_destroy(keng);
        }

        /* Gogh catalog parser, slugify, TOML export round-trip, and install */
        {
            char slug[THEME_NAME_MAX];
            config_check(gogh_slugify("Tokyo Night Storm", slug, sizeof slug) &&
                         strcmp(slug, "tokyo-night-storm") == 0,
                         "gogh_slugify normalizes display names", &failures);
            config_check(gogh_slugify("0x96f", slug, sizeof slug) &&
                         strcmp(slug, "0x96f") == 0,
                         "gogh_slugify preserves alphanumeric ids", &failures);

            const char *sample_json =
                "[{\"name\":\"Test Gogh Dark\",\"author_name\":\"Jane \\\"Dev\\\"\",\"variant\":\"dark\","
                "\"color_01\":\"#111111\",\"color_02\":\"#aa1111\",\"color_03\":\"#11aa11\","
                "\"color_04\":\"#aaaa11\",\"color_05\":\"#1111aa\",\"color_06\":\"#aa11aa\","
                "\"color_07\":\"#11aaaa\",\"color_08\":\"#cccccc\",\"color_09\":\"#555555\","
                "\"color_10\":\"#ff2222\",\"color_11\":\"#22ff22\",\"color_12\":\"#ffff22\","
                "\"color_13\":\"#2222ff\",\"color_14\":\"#ff22ff\",\"color_15\":\"#22ffff\","
                "\"color_16\":\"#ffffff\",\"background\":\"#101214\",\"foreground\":\"#e0e2e4\","
                "\"cursor\":\"#ff8800\",\"extra\":{\"nested\":[1,2,3]}}]\n";
            GoghTheme *gthemes = nullptr;
            int gcount = 0;
            config_check(gogh_parse_catalog(sample_json, strlen(sample_json),
                                            &gthemes, &gcount, error, sizeof error) &&
                         gcount == 1 &&
                         strcmp(gthemes[0].slug, "test-gogh-dark") == 0 &&
                         gthemes[0].background.r == 0x10 &&
                         gthemes[0].foreground.r == 0xe0 &&
                         gthemes[0].cursor.r == 0xff &&
                         gthemes[0].palette[1].r == 0xaa &&
                         gthemes[0].palette[15].r == 0xff,
                         "gogh_parse_catalog parses Gogh themes.json entries", &failures);

            if (gthemes && gcount == 1) {
                char gtoml[2048];
                ColorScheme rt = {};
                ThemeMeta rt_meta = {};
                config_check(gogh_format_toml(&gthemes[0], gtoml, sizeof gtoml) &&
                             theme_parse_toml(gtoml, strlen(gtoml), gthemes[0].slug,
                                              &rt, &rt_meta, error, sizeof error) &&
                             rt.background.r == 0x10 && rt.foreground.r == 0xe0 &&
                             rt.cursor.r == 0xff && rt.has_accent &&
                             rt.accent.b == 0xaa && rt.palette[9].r == 0xff,
                             "gogh_format_toml round-trips cleanly through theme_parse_toml",
                             &failures);

                char gdir[256], gpath[512];
                bool skipped = false;
                snprintf(gdir, sizeof gdir, "termica-gogh-test-%llu",
                         (unsigned long long)SDL_GetTicks());
                config_check(gogh_install_theme(&gthemes[0], gdir, false,
                                                gpath, sizeof gpath, &skipped,
                                                error, sizeof error) &&
                             !skipped,
                             "gogh_install_theme writes new theme file", &failures);
                config_check(gogh_install_theme(&gthemes[0], gdir, false,
                                                gpath, sizeof gpath, &skipped,
                                                error, sizeof error) &&
                             skipped,
                             "gogh_install_theme skips existing file when overwrite is false",
                             &failures);
                config_check(gogh_install_theme(&gthemes[0], gdir, true,
                                                gpath, sizeof gpath, &skipped,
                                                error, sizeof error) &&
                             !skipped,
                             "gogh_install_theme overwrites when overwrite is true",
                             &failures);
                SDL_RemovePath(gpath);
                SDL_RemovePath(gdir);
            }
            free(gthemes);
        }
    }

    /* macOS squircle corner geometry and config.window.corner_radius */
    {
        int r1x = geometry_corner_radius(1.0f);
        int r2x = geometry_corner_radius(2.0f);
        config_check(r1x == 24 && r2x == 48,
                     "default macOS corner radius is 18pt (24px @ 1x, 48px @ 2x)",
                     &failures);
        config_check(geometry_corner_radius_pt(0.0f, 1.0f) == 0 &&
                     geometry_corner_radius_pt(24.0f, 1.0f) == 32,
                     "geometry_corner_radius_pt converts custom point radii",
                     &failures);
        /* Pronounced p=2.6 curve cuts deeper at 45deg than the old L4 box
         * (at 0.80*r, 0.80*r: L4 was inside (0.82 <= 1), p=2.6 is outside (~1.12 > 1)). */
        config_check(!geometry_inside_squircle(0.80f * 24.0f, 0.80f * 24.0f, 24.0f) &&
                     geometry_inside_squircle(0.74f * 24.0f, 0.74f * 24.0f, 24.0f),
                     "p=2.6 macOS squircle has pronounced corner curvature",
                     &failures);

        Settings cs = {};
        LuaEngine *ceng = nullptr;
        settings_default(&cs);
        config_check(cs.corner_radius == 18.0f,
                     "settings_default sets corner_radius to 18pt", &failures);
        config_check(reload_lua_string(&cs, &ceng,
                                       "return { window = { corner_radius = 24 } }\n",
                                       &diff, error, sizeof error) &&
                     (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                     cs.corner_radius == 24.0f,
                     "window.corner_radius parses and triggers SETTINGS_DIFF_WINDOW",
                     &failures);
        config_check(!reload_lua_string(&cs, &ceng,
                                        "return { window = { corner_radius = 99 } }\n",
                                        &diff, error, sizeof error) &&
                     cs.corner_radius == 24.0f,
                     "window.corner_radius rejects values > 48", &failures);
        config_check(!reload_lua_string(&cs, &ceng,
                                        "return { window = { corner_radius = -2 } }\n",
                                        &diff, error, sizeof error) &&
                     cs.corner_radius == 24.0f,
                     "window.corner_radius rejects negative values", &failures);

        Settings ps = {};
        settings_default(&ps);
        config_check(ps.pane_cards && ps.pane_gap == 10 && ps.pane_padding == 6 &&
                     ps.pane_radius == 10,
                     "settings_default enables card panes with 10/6/10 metrics",
                     &failures);
        config_check(reload_lua_string(&ps, &ceng,
                                       "return { window = { pane_cards = false, pane_gap = 4, "
                                       "pane_padding = 3, pane_radius = 6 } }\n",
                                       &diff, error, sizeof error) &&
                     (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                     !ps.pane_cards && ps.pane_gap == 4 &&
                     ps.pane_padding == 3 && ps.pane_radius == 6,
                     "window pane card settings parse and trigger SETTINGS_DIFF_WINDOW",
                     &failures);
        config_check(!reload_lua_string(&ps, &ceng,
                                        "return { window = { pane_gap = 33 } }\n",
                                        &diff, error, sizeof error) &&
                     ps.pane_gap == 4,
                     "window.pane_gap rejects values > 32", &failures);
        config_check(ps.panel_radius == 10 &&
                     reload_lua_string(&ps, &ceng,
                                       "return { window = { panel_radius = 0 } }\n",
                                       &diff, error, sizeof error) &&
                     (diff & SETTINGS_DIFF_WINDOW) != 0 && ps.panel_radius == 0,
                     "window.panel_radius defaults to 10 and accepts square corners", &failures);
        config_check(!reload_lua_string(&ps, &ceng,
                                        "return { window = { panel_radius = 25 } }\n",
                                        &diff, error, sizeof error) && ps.panel_radius == 0,
                     "window.panel_radius rejects values above 24", &failures);

        lua_engine_destroy(ceng);
    }

    /* Neovide-style cursor animation & VFX settings in config.cursor. */
    {
        Settings cs = {};
        LuaEngine *ceng = nullptr;
        settings_default(&cs);
        config_check(cs.cursor_fx && cs.cursor_antialiasing &&
                     cs.cursor_animation_length == 0.15f &&
                     cs.cursor_short_animation_length == 0.04f &&
                     cs.cursor_trail_size == 1.0f &&
                     cs.cursor_animate_in_insert_mode &&
                     cs.cursor_unfocused_outline_width == 0.125f &&
                     !cs.cursor_smooth_blink &&
                     cs.cursor_vfx_mode == SETTINGS_CURSOR_VFX_NONE &&
                     cs.cursor_vfx_opacity == 0.78f,
                     "settings_default initializes cursor FX fields", &failures);

        config_check(reload_lua_string(&cs, &ceng,
                         "return { cursor = {\n"
                         "  enabled = true,\n"
                         "  shape = 'beam',\n"
                         "  antialiasing = false,\n"
                         "  animation_length = 0.25,\n"
                         "  short_animation_length = 0.06,\n"
                         "  trail_size = 0.8,\n"
                         "  animate_in_insert_mode = false,\n"
                         "  unfocused_outline_width = 0.2,\n"
                         "  smooth_blink = true,\n"
                         "  vfx_mode = 'railgun',\n"
                         "  vfx_opacity = 0.9,\n"
                         "  vfx_particle_lifetime = 1.2,\n"
                         "  vfx_highlight_lifetime = 0.35,\n"
                         "  vfx_particle_density = 8.5,\n"
                         "  vfx_particle_speed = 25.0,\n"
                         "  vfx_particle_phase = 2.5,\n"
                         "  vfx_particle_curl = 1.75,\n"
                         "} }\n",
                         &diff, error, sizeof error) &&
                     (diff & SETTINGS_DIFF_CURSOR) != 0 &&
                     (diff & SETTINGS_DIFF_TERMINAL) != 0 &&
                     cs.cursor_shape == SETTINGS_CURSOR_BAR &&
                     !cs.cursor_antialiasing &&
                     cs.cursor_animation_length == 0.25f &&
                     cs.cursor_short_animation_length == 0.06f &&
                     cs.cursor_trail_size == 0.8f &&
                     !cs.cursor_animate_in_insert_mode &&
                     cs.cursor_unfocused_outline_width == 0.2f &&
                     cs.cursor_smooth_blink &&
                     cs.cursor_vfx_mode == SETTINGS_CURSOR_VFX_RAILGUN &&
                     cs.cursor_vfx_opacity == 0.9f &&
                     cs.cursor_vfx_particle_lifetime == 1.2f &&
                     cs.cursor_vfx_highlight_lifetime == 0.35f &&
                     cs.cursor_vfx_particle_density == 8.5f &&
                     cs.cursor_vfx_particle_speed == 25.0f &&
                     cs.cursor_vfx_particle_phase == 2.5f &&
                     cs.cursor_vfx_particle_curl == 1.75f,
                     "config.cursor parses all animation and VFX fields", &failures);

        config_check(reload_lua_string(&cs, &ceng,
                         "return { cursor = { vfx_mode = { 'torpedo', 'sonicboom', 'wireframe' } } }\n",
                         &diff, error, sizeof error) &&
                     cs.cursor_vfx_mode == (SETTINGS_CURSOR_VFX_TORPEDO |
                                            SETTINGS_CURSOR_VFX_SONIC_BOOM |
                                            SETTINGS_CURSOR_VFX_WIREFRAME),
                     "config.cursor.vfx_mode accepts an array of combined VFX modes", &failures);

        config_check(!reload_lua_string(&cs, &ceng,
                         "return { cursor = { vfx_mode = 'confetti' } }\n",
                         &diff, error, sizeof error) &&
                     cs.cursor_vfx_mode == (SETTINGS_CURSOR_VFX_TORPEDO |
                                            SETTINGS_CURSOR_VFX_SONIC_BOOM |
                                            SETTINGS_CURSOR_VFX_WIREFRAME),
                     "config.cursor.vfx_mode rejects unknown VFX names", &failures);

        config_check(!reload_lua_string(&cs, &ceng,
                         "return { cursor = { trail_size = 1.5 } }\n",
                         &diff, error, sizeof error),
                     "config.cursor.trail_size rejects values > 1.0", &failures);

        lua_engine_destroy(ceng);
    }

    if (failures) printf("config tests: %d failure(s)\n", failures);
    return failures;
}
