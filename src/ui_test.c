#include "ui_layout.h"
#include "ui_internal.h"
#include "ui_render.h"
#include "fs_worker.h"
#include "lua_engine.h"
#include "lua_ui.h"
#include "app.h"

#include <lua.h>
#include <lauxlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static int ui_failures = 0;

static void check_ui(bool cond, const char *desc)
{
    if (!cond) {
        fprintf(stderr, "FAIL [ui_selftest]: %s\n", desc);
        ui_failures++;
    }
}

static const char long_row_id[] =
    "row:/workspace/a-directory-with-a-long-name/another-long-directory/the-row";

static bool build_scrolled_rows(App *app, UiLayoutState *state,
                               const UiPanelConfig *panel, void *user_data)
{
    (void)app;
    (void)panel;
    (void)user_data;
    UiElementSpec row = {
        .id = "outer_scroll",
        .dir = UI_DIR_COLUMN,
        .width = { .kind = UI_SIZE_GROW },
        .height = { .kind = UI_SIZE_FIXED, .value = 40 },
        .clip_y = true,
    };
    if (!ui_builder_open(state, &row))
        return false;
    row.id = "inner_scroll";
    row.height.value = 20;
    if (ui_builder_open(state, &row))
        ui_builder_close(state);

    row.id = long_row_id;
    row.height.value = 180;
    row.clip_y = false;
    row.interactive = true;
    row.has_bg = true;
    row.bg = (SDL_Color){ 255, 0, 0, 255 };
    if (ui_builder_open(state, &row))
        ui_builder_close(state);
    ui_builder_close(state);
    return true;
}

static bool capture_scrolled_row_click(App *app, const UiEvent *event, void *user_data)
{
    (void)app;
    bool *clicked = user_data;
    if (strcmp(event->type, "click") == 0 && event->element_id)
        *clicked = strcmp(event->element_id, long_row_id) == 0;
    return true;
}

static void test_nested_scissor_and_long_row(void)
{
    App app = {0};
    UiLayoutState *state = ui_layout_create();
    SDL_Surface *surface = SDL_CreateSurface(256, 128, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer *renderer = surface ? SDL_CreateSoftwareRenderer(surface) : NULL;
    check_ui(state && renderer, "create nested scissor fixture");
    if (state && renderer) {
        UiPanelConfig panel = { .id = "scroll_test", .width = 100, .visible = true };
        ui_layout_set_build_callback(state, build_scrolled_rows, NULL);
        ui_layout_upsert_panel(state, &panel);
        ui_layout_solve(&app, state, 256, 128, 0, 0, 0, 8, 16, 1.0f, 8.0f, 16.0f);

        /* The inner scissor is now entirely above the window, while its next
         * sibling spans both the inside and outside of the outer scissor. */
        check_ui(ui_layout_set_scroll(state, "outer_scroll", 0, -80), "scroll the outer clip");
        ui_layout_solve(&app, state, 256, 128, 0, 0, 0, 8, 16, 1.0f, 8.0f, 16.0f);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        ui_render_frame(&app, state, renderer);
        SDL_RenderPresent(renderer);
        Uint8 in_red, outside_red;
        check_ui(SDL_ReadSurfacePixel(surface, 30, 20, &in_red, NULL, NULL, NULL) && in_red == 255 &&
                 SDL_ReadSurfacePixel(surface, 30, 60, &outside_red, NULL, NULL, NULL) && outside_red != 255,
                 "offscreen inner scissor does not unclip its sibling");

        bool clicked = false;
        ui_layout_set_event_callback(state, capture_scrolled_row_click, &clicked);
        ui_layout_handle_mouse_button(&app, state, 30, 20, true, SDL_BUTTON_LEFT, 1, 0);
        check_ui(clicked, "click event carries the complete long row ID");
    }
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (surface)
        SDL_DestroySurface(surface);
    ui_layout_destroy(state);
}

static bool sample_panel_build(App *app, UiLayoutState *state,
                               const UiPanelConfig *panel, void *user_data)
{
    (void)app;
    (void)user_data;
    UiElementSpec box = {
        .id = "sample_root",
        .panel_id = panel->id,
        .dir = UI_DIR_COLUMN,
        .width = { .kind = UI_SIZE_GROW },
        .height = { .kind = UI_SIZE_GROW },
        .pad_left = 8,
        .pad_right = 8,
        .pad_top = 8,
        .pad_bottom = 8,
        .gap = 6,
    };
    if (!ui_builder_open(state, &box))
        return false;

    UiElementSpec row = {
        .id = "sample_btn",
        .panel_id = panel->id,
        .dir = UI_DIR_ROW,
        .width = { .kind = UI_SIZE_GROW },
        .height = { .kind = UI_SIZE_FIT },
        .pad_left = 6,
        .pad_right = 6,
        .pad_top = 4,
        .pad_bottom = 4,
        .bg = { 80, 120, 210, 120 },
        .has_bg = true,
        .corner_radius = 6.0f,
        .border_color = { 255, 255, 255, 40 },
        .border_left = 1,
        .border_right = 1,
        .border_top = 1,
        .border_bottom = 1,
        .clip_y = true,
        .interactive = true,
    };
    if (ui_builder_open(state, &row)) {
        UiTextSpec ts = { .color = { 230, 235, 245, 255 } };
        ui_builder_text(state, "src/main.c", 10, &ts);
        ui_builder_close(state);
    }
    ui_builder_close(state);
    return true;
}

static void test_zero_panel_fast_path(void)
{
    UiLayoutState *st = ui_layout_create();
    check_ui(st != NULL, "ui_layout_create returns valid state");
    UiMetrics m0 = ui_layout_metrics(st);
    check_ui(m0.clay_arena_bytes == 0, "zero-panel create allocates 0 Clay arena bytes");

    UiViewport vp = ui_layout_solve(NULL, st, 1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
    check_ui(vp.valid && vp.x == 8 && vp.y == 36 && vp.width == 1264 && vp.height == 648,
             "zero-panel solve returns exact unreduced viewport");

    UiMetrics m1 = ui_layout_metrics(st);
    check_ui(m1.clay_arena_bytes == 0 && m1.layout_solves == 0,
             "zero-panel solve keeps Clay unallocated");
    ui_layout_destroy(st);
}

static void test_dock_floating_and_retained_skip(void)
{
    UiLayoutState *st = ui_layout_create();
    ui_layout_set_build_callback(st, sample_panel_build, NULL);

    UiPanelConfig left = {
        .id = "sidebar",
        .title = "Sidebar",
        .dock = UI_DOCK_LEFT,
        .width = 240.0f,
        .min_width = 120.0f,
        .max_width = 500.0f,
        .visible = true,
        .focusable = true,
        .resizable = true,
    };
    UiPanelConfig flt = {
        .id = "overlay",
        .title = "Float",
        .dock = UI_DOCK_FLOATING,
        .x = 400.0f,
        .y = 100.0f,
        .width = 300.0f,
        .height = 180.0f,
        .visible = true,
    };
    check_ui(ui_layout_upsert_panel(st, &left), "upsert docked left panel");
    check_ui(ui_layout_upsert_panel(st, &flt), "upsert floating panel");

    UiViewport vp = ui_layout_solve(NULL, st, 1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
    /* Left dock (240px) + 6px sash should shrink viewport width by 246px. */
    check_ui(vp.valid && vp.width == 1264 - 246 && vp.height == 648,
             "dock shrinks terminal viewport cleanly while floating overlay does not");

    UiMetrics m1 = ui_layout_metrics(st);
    check_ui(m1.clay_arena_bytes > 0 && m1.layout_solves == 1,
             "visible panel triggers lazy Clay arena allocation and solve");

    /* Unchanged solve must skip re-layout cleanly. */
    UiViewport vp2 = ui_layout_solve(NULL, st, 1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
    UiMetrics m2 = ui_layout_metrics(st);
    check_ui(vp2.width == vp.width && m2.layout_skips == 1 && m2.layout_solves == 1,
             "retained mode skips identical solve without re-running Clay");

    /* Exercise both rounded surfaces on a known black background. */
    SDL_Surface *surf = SDL_CreateSurface(1280, 720, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer *sw = surf ? SDL_CreateSoftwareRenderer(surf) : NULL;
    if (sw) {
        App dummy = {0};
        dummy.ui_layout = st;
        SDL_SetRenderDrawColor(sw, 0, 0, 0, 255);
        SDL_RenderClear(sw);
        ui_render_frame(&dummy, st, sw);
        SDL_RenderPresent(sw);
        const char *ids[] = { "sidebar", "overlay" };
        for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) {
            SDL_FRect rect;
            Uint8 corner = 255, edge = 0;
            check_ui(ui_layout_get_rect(st, ids[i], &rect) &&
                     SDL_ReadSurfacePixel(surf, (int)rect.x, (int)rect.y,
                                          &corner, NULL, NULL, NULL) && corner == 0 &&
                     SDL_ReadSurfacePixel(surf, (int)(rect.x + rect.w / 2), (int)rect.y,
                                          &edge, NULL, NULL, NULL) && edge > 0,
                     "panel outline rounds the corner but preserves the top edge");
        }
        dummy.settings.panel_radius = 0;
        ui_layout_solve(&dummy, st, 1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
        SDL_SetRenderDrawColor(sw, 0, 0, 0, 255);
        SDL_RenderClear(sw);
        ui_render_frame(&dummy, st, sw);
        SDL_RenderPresent(sw);
        for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) {
            SDL_FRect rect;
            Uint8 corner = 0;
            check_ui(ui_layout_get_rect(st, ids[i], &rect) &&
                     SDL_ReadSurfacePixel(surf, (int)rect.x, (int)rect.y,
                                          &corner, NULL, NULL, NULL) && corner > 0,
                     "radius zero makes existing panel corners square");
        }
        SDL_DestroyRenderer(sw);
    }
    if (surf)
        SDL_DestroySurface(surf);
    check_ui(sw != NULL, "software renderer executes ui_render_frame cleanly");

    /* Sash drag resize & clamping check. */
    SDL_FRect sr = {0};
    check_ui(ui_layout_get_rect(st, "sidebar", &sr), "get sidebar rect succeeds");
    float sash_x = sr.x + sr.w + 2.0f;
    float sash_y = sr.y + 40.0f;
    check_ui(ui_layout_handle_mouse_button(NULL, st, sash_x, sash_y, true,
                                           SDL_BUTTON_LEFT, 1, 0),
             "sash mouse down captured");
    bool need_refit = false;
    check_ui(ui_layout_handle_mouse_motion(NULL, st, sash_x + 80.0f, sash_y, true, &need_refit),
             "sash drag motion handled");
    check_ui(ui_layout_handle_mouse_button(NULL, st, sash_x + 80.0f, sash_y, false,
                                           SDL_BUTTON_LEFT, 1, 0),
             "sash mouse up releases drag");
    UiViewport vp3 = ui_layout_solve(NULL, st, 1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
    check_ui(vp3.width < vp.width, "dragging left sash wider shrinks terminal viewport");

    ui_layout_destroy(st);
}

static void test_lua_builder_unwind_and_folder_tree(void)
{
    char err[256] = "";
    App dummy = {0};
    dummy.ui_layout = ui_layout_create();
    dummy.fs_worker = fs_worker_create(0);
    dummy.lua = lua_engine_create(NULL, err, sizeof err);
    check_ui(dummy.lua != NULL, "create LuaEngine for UI tests");
    if (!dummy.lua) {
        fs_worker_destroy(dummy.fs_worker);
        ui_layout_destroy(dummy.ui_layout);
        return;
    }
    lua_ui_attach(&dummy);
    lua_State *L = lua_engine_state(dummy.lua);

    /* Faulty panel throws an error after opening nested boxes, plus healthy panel. */
    const char *script =
        "local t = require('termica')\n"
        "t.panel.register({\n"
        "  id = 'bad_panel',\n"
        "  dock = 'left',\n"
        "  width = 180,\n"
        "  on_build = function(ui)\n"
        "    ui:begin_box({ width = 'grow' })\n"
        "    ui:begin_box({ width = 'grow' })\n"
        "    error('boom inside on_build')\n"
        "  end\n"
        "})\n"
        "t.panel.register({\n"
        "  id = 'good_panel',\n"
        "  dock = 'right',\n"
        "  width = 200,\n"
        "  on_build = function(ui)\n"
        "    ui:column({ width = 'grow' }, function()\n"
        "      ui:text('Healthy panel')\n"
        "    end)\n"
        "  end\n"
        "})\n"
        "t.panel.register({\n"
        "  id = 'spin_panel',\n"
        "  dock = 'floating',\n"
        "  width = 150, height = 100,\n"
        "  on_build = function(ui)\n"
        "    ui:begin_box({})\n"
        "    while true do end\n"
        "  end\n"
        "})\n";

    check_ui(luaL_dostring(L, script) == LUA_OK, "register faulty, watchdog, and healthy panels");
    lua_ui_sync_after_reload(&dummy);

    UiViewport vp = ui_layout_solve(&dummy, dummy.ui_layout,
                                    1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
    check_ui(vp.valid && ui_builder_depth(dummy.ui_layout) == 0,
             "Clay element stack unwinds to 0 after Lua error and 4ms watchdog timeout");

    /* Second solve continues serving healthy panel while broken ones stay disabled. */
    ui_layout_mark_dirty(dummy.ui_layout, NULL);
    vp = ui_layout_solve(&dummy, dummy.ui_layout,
                         1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
    check_ui(vp.valid && ui_builder_depth(dummy.ui_layout) == 0,
             "disabled faulty panels do not affect subsequent healthy solves");

    /* Load examples/modules/folder_tree.lua if present in workspace. */
    const char *candidates[] = {
        "examples/modules/folder_tree.lua",
        "../../examples/modules/folder_tree.lua",
    };
    const char *ft_path = NULL;
    for (size_t i = 0; i < SDL_arraysize(candidates); i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (f) {
            fclose(f);
            ft_path = candidates[i];
            break;
        }
    }
    if (ft_path) {
        check_ui(luaL_dofile(L, ft_path) == LUA_OK && lua_istable(L, -1),
                 "examples/modules/folder_tree.lua loads cleanly");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "setup");
            lua_createtable(L, 0, 2);
            lua_pushnumber(L, 250);
            lua_setfield(L, -2, "width");
            lua_pushboolean(L, true);
            lua_setfield(L, -2, "visible");
            check_ui(lua_pcall(L, 1, 1, 0) == LUA_OK, "folder_tree.setup executes cleanly");
            lua_pop(L, 1); /* return value */
            lua_ui_sync_after_reload(&dummy);
            vp = ui_layout_solve(&dummy, dummy.ui_layout,
                                 1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
            check_ui(ui_layout_is_visible(dummy.ui_layout, "folder_tree") &&
                     ui_builder_depth(dummy.ui_layout) == 0,
                     "folder_tree renders on_build without errors");
        }
        lua_settop(L, 0);
    }

    lua_ui_detach(&dummy);
    fs_worker_destroy(dummy.fs_worker);
    lua_engine_destroy(dummy.lua);
    ui_layout_destroy(dummy.ui_layout);
}

static void test_lua_deferred_dock_refit(void)
{
    char err[256] = "";
    App app = {0};
    app.ui_layout = ui_layout_create();
    app.lua = lua_engine_create(NULL, err, sizeof err);
    check_ui(app.lua != NULL, "create LuaEngine for runtime dock test");
    if (!app.lua) {
        ui_layout_destroy(app.ui_layout);
        return;
    }
    lua_ui_attach(&app);

    lua_State *L = lua_engine_state(app.lua);
    const char *script =
        "local t = require('termica')\n"
        "local added = { id = 'added', dock = 'right', width = 180, resizable = false }\n"
        "assert(t.panel.register({ id = 'runtime', dock = 'left', width = 160,\n"
        "  resizable = false, on_build = function(ui)\n"
        "    assert(t.panel.set_size('runtime', 240))\n"
        "    assert(t.panel.register(added))\n"
        "    assert(t.workspace.apply_layout({ panels = { added } }))\n"
        "    ui:text('Runtime dock')\n"
        "  end }))\n";
    bool registered = luaL_dostring(L, script) == LUA_OK;
    check_ui(registered, "register a Lua dock after attaching the UI");
    if (registered) {
        check_ui(ui_layout_consume_pending_pty_refit(app.ui_layout),
                 "runtime registration schedules a grid refit before painting");
        UiViewport before = ui_layout_solve(&app, app.ui_layout,
                                            1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
        check_ui(before.valid && before.x == 168 && before.width == 1104,
                 "build-time mutations do not change the viewport mid-solve");
        check_ui(ui_layout_consume_pending_pty_refit(app.ui_layout),
                 "the current build queues a subsequent grid refit");
        UiViewport after = ui_layout_solve(&app, app.ui_layout,
                                           1280, 720, 8, 36, 28, 8, 16, 1.0f, 8.0f, 16.0f);
        check_ui(after.valid && after.x == 248 && after.width == 844,
                 "the next viewport uses the resized and newly registered docks");
        check_ui(!ui_layout_needs_frame(app.ui_layout),
                 "repeating identical build-time mutations does not schedule another frame");
    }

    lua_ui_detach(&app);
    lua_engine_destroy(app.lua);
    ui_layout_destroy(app.ui_layout);
}

static bool create_temp_tree(char *out_dir, size_t cap)
{
#ifdef _WIN32
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH)
        return false;
    wchar_t wdir[MAX_PATH];
    _snwprintf(wdir, MAX_PATH, L"%stermica_ui_test_%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryW(wdir, NULL);

    wchar_t sub[MAX_PATH];
    _snwprintf(sub, MAX_PATH, L"%s\\alpha_dir", wdir);
    CreateDirectoryW(sub, NULL);

    const wchar_t *files[] = { L"zeta.txt", L"beta.txt", L".hidden_file", L"caf\u00e9.txt" };
    for (size_t i = 0; i < 4; i++) {
        wchar_t fp[MAX_PATH];
        _snwprintf(fp, MAX_PATH, L"%s\\%s", wdir, files[i]);
        HANDLE h = CreateFileW(fp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, wdir, -1, out_dir, (int)cap, NULL, NULL);
    return len > 0;
#else
    snprintf(out_dir, cap, "/tmp/termica_ui_test_%d", (int)getpid());
    mkdir(out_dir, 0700);
    char p[1200];
    snprintf(p, sizeof p, "%s/alpha_dir", out_dir);
    mkdir(p, 0700);
    const char *files[] = { "zeta.txt", "beta.txt", ".hidden_file", "caf\xc3\xa9.txt" };
    for (size_t i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s/%s", out_dir, files[i]);
        FILE *f = fopen(p, "wb");
        if (f) fclose(f);
    }
    return true;
#endif
}

static void remove_temp_tree(const char *dir)
{
#ifdef _WIN32
    wchar_t wdir[MAX_PATH];
    if (MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, MAX_PATH) <= 0)
        return;
    wchar_t sub[MAX_PATH];
    _snwprintf(sub, MAX_PATH, L"%s\\alpha_dir", wdir);
    RemoveDirectoryW(sub);
    const wchar_t *files[] = { L"zeta.txt", L"beta.txt", L".hidden_file", L"caf\u00e9.txt" };
    for (size_t i = 0; i < 4; i++) {
        wchar_t fp[MAX_PATH];
        _snwprintf(fp, MAX_PATH, L"%s\\%s", wdir, files[i]);
        DeleteFileW(fp);
    }
    RemoveDirectoryW(wdir);
#else
    char p[1200];
    snprintf(p, sizeof p, "%s/alpha_dir", dir);
    rmdir(p);
    const char *files[] = { "zeta.txt", "beta.txt", ".hidden_file", "caf\xc3\xa9.txt" };
    for (size_t i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, files[i]);
        unlink(p);
    }
    rmdir(dir);
#endif
}

static void test_fs_worker_async(void)
{
    char dir[1024] = "";
    check_ui(create_temp_tree(dir, sizeof dir), "create temp directory tree");
    if (!dir[0])
        return;

    FsWorker *fw = fs_worker_create(0);
    check_ui(fw != NULL, "fs_worker_create succeeds");
    if (!fw) {
        remove_temp_tree(dir);
        return;
    }

    uint64_t r1 = fs_worker_list_dir_async(fw, dir, false, true, 16, 42);
    check_ui(r1 > 0, "fs_worker_list_dir_async enqueues scan");

    FsListResult res = {0};
    bool got = false;
    for (int i = 0; i < 200; i++) {
        if (fs_worker_poll_result(fw, &res)) {
            got = true;
            break;
        }
        SDL_Delay(10);
    }
    check_ui(got && res.req_id == r1 && res.gen == 42 && res.error_code == 0,
             "fs_worker returns scanned result with matching generation");
    if (got) {
        check_ui(res.count == 4 && res.entries[0].is_dir &&
                 strcmp(res.entries[0].name, "alpha_dir") == 0,
                 "fs_worker excludes dotfile and sorts directories first");
        bool saw_utf8 = false;
        for (size_t i = 0; i < res.count; i++) {
            if (strcmp(res.entries[i].name, "caf\xc3\xa9.txt") == 0)
                saw_utf8 = true;
        }
        check_ui(saw_utf8, "fs_worker preserves UTF-8 filenames");
        fs_list_result_free(&res);
    }

    /* Truncation check (max_entries = 2 out of 4 visible items). */
    uint64_t r2 = fs_worker_list_dir_async(fw, dir, false, true, 2, 43);
    got = false;
    for (int i = 0; i < 200; i++) {
        if (fs_worker_poll_result(fw, &res)) {
            got = true;
            break;
        }
        SDL_Delay(10);
    }
    check_ui(got && res.req_id == r2 && res.count == 2 && res.truncated,
             "fs_worker caps results at max_entries and reports truncated=true");
    if (got)
        fs_list_result_free(&res);

    /* Don't drain completions while submitting: exercise the worker's total
     * outstanding capacity regardless of how quickly the thread scans. */
    uint64_t accepted[FS_QUEUE_CAP * 3];
    size_t count = 0;
    for (size_t i = 0; i < sizeof accepted / sizeof *accepted; i++) {
        uint64_t id = fs_worker_list_dir_async(fw, dir, false, true, 1, 44);
        if (id)
            accepted[count++] = id;
    }
    check_ui(count > 0 && count < sizeof accepted / sizeof *accepted,
             "a saturated worker rejects new requests explicitly");
    size_t received = 0;
    for (int i = 0; i < 250 && received < count; i++) {
        if (fs_worker_poll_result(fw, &res)) {
            check_ui(res.req_id == accepted[received] && res.gen == 44,
                     "each accepted scan completes in submission order");
            received++;
            fs_list_result_free(&res);
        } else {
            SDL_Delay(4);
        }
    }
    check_ui(received == count, "queue pressure never drops an accepted scan");

    /* Cancel queued/active scan check + clean thread join. */
    uint64_t r3 = fs_worker_list_dir_async(fw, dir, true, true, 16, 44);
    fs_worker_cancel(fw, r3);
    fs_worker_destroy(fw);
    remove_temp_tree(dir);
}

int ui_selftest(void)
{
    ui_failures = 0;
    test_zero_panel_fast_path();
    test_dock_floating_and_retained_skip();
    test_nested_scissor_and_long_row();
    test_lua_builder_unwind_and_folder_tree();
    test_lua_deferred_dock_refit();
    test_fs_worker_async();
    return ui_failures;
}
