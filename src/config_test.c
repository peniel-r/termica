/* Self-test coverage for Lua configuration, transactional reload, UI overrides,
 * 2D render draw-list recording, and statusbar/top_bar TOML configuration. */
#include "cava.h"
#include "lua_engine.h"
#include "lua_render.h"
#include "settings.h"
#include "statusbar.h"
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
                 settings.point_size == 11.0f && settings.ligatures &&
                 settings.statusbar && !settings.top_bar,
                 "termica.config_builder() matches defaults", &failures);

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
            "termica.on('render-overlay', function(ctx)\n"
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

    if (failures) printf("config tests: %d failure(s)\n", failures);
    return failures;
}
