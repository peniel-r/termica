#include "lua_ui.h"
#include "lua_engine.h"
#include "ui_internal.h"
#include "fs_worker.h"
#include "app.h"
#include "session.h"
#include "toast.h"
#include "i18n.h"

#include <lauxlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LUA_UI_BUILDER_MT "termica.UiBuilder"

typedef struct LuaUiPanel {
    UiPanelConfig cfg;
    int           on_build_ref;
    int           on_event_ref;
    bool          disabled;
} LuaUiPanel;

typedef struct LuaFsPending {
    uint64_t req_id;
    int      cb_ref;
    bool     active;
} LuaFsPending;

struct LuaUiState {
    LuaUiPanel   panels[UI_MAX_PANELS];
    int          panel_count;
    LuaFsPending fs_pending[FS_QUEUE_CAP * 2];
};

typedef struct LuaUiBuilderProxy {
    UiLayoutState *layout;
    App           *app;
    char           panel_id[UI_MAX_ID_LEN];
    bool           alive;
} LuaUiBuilderProxy;

LuaUiState *lua_ui_create(void)
{
    LuaUiState *ui = calloc(1, sizeof *ui);
    if (!ui)
        return NULL;
    for (int i = 0; i < (int)(FS_QUEUE_CAP * 2); i++)
        ui->fs_pending[i].cb_ref = LUA_NOREF;
    return ui;
}

void lua_ui_destroy(LuaUiState *ui, lua_State *L)
{
    if (!ui)
        return;
    if (L) {
        for (int i = 0; i < ui->panel_count; i++) {
            if (ui->panels[i].on_build_ref != LUA_NOREF)
                luaL_unref(L, LUA_REGISTRYINDEX, ui->panels[i].on_build_ref);
            if (ui->panels[i].on_event_ref != LUA_NOREF)
                luaL_unref(L, LUA_REGISTRYINDEX, ui->panels[i].on_event_ref);
        }
        for (int i = 0; i < (int)(FS_QUEUE_CAP * 2); i++) {
            if (ui->fs_pending[i].cb_ref != LUA_NOREF)
                luaL_unref(L, LUA_REGISTRYINDEX, ui->fs_pending[i].cb_ref);
        }
    }
    free(ui);
}

static LuaUiState *ui_from_engine(LuaEngine *engine)
{
    return engine ? lua_engine_ui_state(engine) : NULL;
}

static int find_lua_panel(const LuaUiState *ui, const char *id)
{
    if (!ui || !id || !id[0])
        return -1;
    for (int i = 0; i < ui->panel_count; i++) {
        if (strcmp(ui->panels[i].cfg.id, id) == 0)
            return i;
    }
    return -1;
}

static UiDock parse_dock(const char *s)
{
    if (!s)
        return UI_DOCK_LEFT;
    if (strcmp(s, "right") == 0)
        return UI_DOCK_RIGHT;
    if (strcmp(s, "top") == 0)
        return UI_DOCK_TOP;
    if (strcmp(s, "bottom") == 0)
        return UI_DOCK_BOTTOM;
    if (strcmp(s, "floating") == 0)
        return UI_DOCK_FLOATING;
    return UI_DOCK_LEFT;
}

static bool parse_color_arg(lua_State *L, int idx, SDL_Color *out)
{
    if (idx == 0 || lua_isnoneornil(L, idx))
        return false;
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) == LUA_TSTRING) {
        const char *s = lua_tostring(L, idx);
        if (!s || s[0] != '#')
            return false;
        size_t len = strlen(s + 1);
        if (len != 6 && len != 8)
            return false;
        unsigned long val = strtoul(s + 1, NULL, 16);
        if (len == 6) {
            out->r = (Uint8)((val >> 16) & 0xff);
            out->g = (Uint8)((val >> 8) & 0xff);
            out->b = (Uint8)(val & 0xff);
            out->a = 255;
        } else {
            out->r = (Uint8)((val >> 24) & 0xff);
            out->g = (Uint8)((val >> 16) & 0xff);
            out->b = (Uint8)((val >> 8) & 0xff);
            out->a = (Uint8)(val & 0xff);
        }
        return true;
    }
    if (lua_istable(L, idx)) {
        lua_rawgeti(L, idx, 1);
        lua_rawgeti(L, idx, 2);
        lua_rawgeti(L, idx, 3);
        lua_rawgeti(L, idx, 4);
        int r = (int)luaL_optinteger(L, -4, -1);
        int g = (int)luaL_optinteger(L, -3, -1);
        int b = (int)luaL_optinteger(L, -2, -1);
        int a = (int)luaL_optinteger(L, -1, 255);
        lua_pop(L, 4);
        if (r >= 0 && g >= 0 && b >= 0) {
            out->r = (Uint8)SDL_clamp(r, 0, 255);
            out->g = (Uint8)SDL_clamp(g, 0, 255);
            out->b = (Uint8)SDL_clamp(b, 0, 255);
            out->a = (Uint8)SDL_clamp(a, 0, 255);
            return true;
        }
        lua_getfield(L, idx, "r");
        lua_getfield(L, idx, "g");
        lua_getfield(L, idx, "b");
        lua_getfield(L, idx, "a");
        r = (int)luaL_optinteger(L, -4, 0);
        g = (int)luaL_optinteger(L, -3, 0);
        b = (int)luaL_optinteger(L, -2, 0);
        a = (int)luaL_optinteger(L, -1, 255);
        lua_pop(L, 4);
        out->r = (Uint8)SDL_clamp(r, 0, 255);
        out->g = (Uint8)SDL_clamp(g, 0, 255);
        out->b = (Uint8)SDL_clamp(b, 0, 255);
        out->a = (Uint8)SDL_clamp(a, 0, 255);
        return true;
    }
    return false;
}

static UiAxisSpec parse_axis(lua_State *L, int tbl, const char *key, UiSizeKind def_kind)
{
    UiAxisSpec ax = { .kind = def_kind };
    lua_getfield(L, tbl, key);
    if (lua_isnumber(L, -1)) {
        ax.kind = UI_SIZE_FIXED;
        ax.value = (float)lua_tonumber(L, -1);
    } else if (lua_type(L, -1) == LUA_TSTRING) {
        const char *s = lua_tostring(L, -1);
        if (s && strcmp(s, "grow") == 0)
            ax.kind = UI_SIZE_GROW;
        else if (s && strcmp(s, "fit") == 0)
            ax.kind = UI_SIZE_FIT;
    } else if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "grow");
        if (lua_toboolean(L, -1))
            ax.kind = UI_SIZE_GROW;
        lua_pop(L, 1);

        lua_getfield(L, -1, "percent");
        if (lua_isnumber(L, -1)) {
            ax.kind = UI_SIZE_PERCENT;
            ax.value = (float)lua_tonumber(L, -1);
        }
        lua_pop(L, 1);

        lua_getfield(L, -1, "fixed");
        if (lua_isnumber(L, -1)) {
            ax.kind = UI_SIZE_FIXED;
            ax.value = (float)lua_tonumber(L, -1);
        }
        lua_pop(L, 1);

        lua_getfield(L, -1, "min");
        if (lua_isnumber(L, -1))
            ax.min_px = (float)lua_tonumber(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, -1, "max");
        if (lua_isnumber(L, -1))
            ax.max_px = (float)lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return ax;
}

static void parse_padding(lua_State *L, int tbl, UiElementSpec *spec)
{
    lua_getfield(L, tbl, "padding");
    if (lua_isnumber(L, -1)) {
        uint16_t p = (uint16_t)SDL_max(0, (int)lua_tointeger(L, -1));
        spec->pad_left = spec->pad_right = spec->pad_top = spec->pad_bottom = p;
    } else if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "left");
        lua_getfield(L, -2, "right");
        lua_getfield(L, -3, "top");
        lua_getfield(L, -4, "bottom");
        spec->pad_left = (uint16_t)SDL_max(0, (int)luaL_optinteger(L, -4, 0));
        spec->pad_right = (uint16_t)SDL_max(0, (int)luaL_optinteger(L, -3, 0));
        spec->pad_top = (uint16_t)SDL_max(0, (int)luaL_optinteger(L, -2, 0));
        spec->pad_bottom = (uint16_t)SDL_max(0, (int)luaL_optinteger(L, -1, 0));
        lua_pop(L, 4);
    }
    lua_pop(L, 1);
}

static void parse_element_spec(lua_State *L, int tbl, UiDir def_dir,
                               const char *id_override, bool interactive_def,
                               UiElementSpec *spec)
{
    memset(spec, 0, sizeof *spec);
    spec->dir = def_dir;
    spec->width.kind = UI_SIZE_GROW;
    spec->height.kind = UI_SIZE_FIT;
    spec->interactive = interactive_def;

    if (tbl == 0 || !lua_istable(L, tbl)) {
        spec->id = id_override;
        return;
    }
    tbl = lua_absindex(L, tbl);

    lua_getfield(L, tbl, "id");
    const char *id = lua_tostring(L, -1);
    spec->id = (id_override && id_override[0]) ? id_override : id;
    lua_pop(L, 1);

    lua_getfield(L, tbl, "dir");
    const char *dir_s = lua_tostring(L, -1);
    if (dir_s && strcmp(dir_s, "column") == 0)
        spec->dir = UI_DIR_COLUMN;
    else if (dir_s && strcmp(dir_s, "row") == 0)
        spec->dir = UI_DIR_ROW;
    lua_pop(L, 1);

    spec->width = parse_axis(L, tbl, "width", def_dir == UI_DIR_COLUMN ? UI_SIZE_GROW : UI_SIZE_GROW);
    spec->height = parse_axis(L, tbl, "height", UI_SIZE_FIT);
    parse_padding(L, tbl, spec);

    lua_getfield(L, tbl, "gap");
    spec->gap = (uint16_t)SDL_max(0, (int)luaL_optinteger(L, -1, 0));
    lua_pop(L, 1);

    lua_getfield(L, tbl, "align_x");
    const char *ax = lua_tostring(L, -1);
    if (ax && strcmp(ax, "center") == 0)
        spec->align_x = UI_ALIGN_X_CENTER;
    else if (ax && strcmp(ax, "right") == 0)
        spec->align_x = UI_ALIGN_X_RIGHT;
    lua_pop(L, 1);

    lua_getfield(L, tbl, "align_y");
    const char *ay = lua_tostring(L, -1);
    if (ay && strcmp(ay, "center") == 0)
        spec->align_y = UI_ALIGN_Y_CENTER;
    else if (ay && strcmp(ay, "bottom") == 0)
        spec->align_y = UI_ALIGN_Y_BOTTOM;
    lua_pop(L, 1);

    lua_getfield(L, tbl, "bg");
    if (parse_color_arg(L, -1, &spec->bg))
        spec->has_bg = true;
    lua_pop(L, 1);

    lua_getfield(L, tbl, "corner_radius");
    spec->corner_radius = (float)luaL_optnumber(L, -1, 0.0);
    lua_pop(L, 1);

    lua_getfield(L, tbl, "border_color");
    (void)parse_color_arg(L, -1, &spec->border_color);
    lua_pop(L, 1);

    lua_getfield(L, tbl, "border");
    if (lua_isnumber(L, -1)) {
        uint16_t b = (uint16_t)SDL_max(0, (int)lua_tointeger(L, -1));
        spec->border_left = spec->border_right = spec->border_top = spec->border_bottom = b;
    }
    lua_pop(L, 1);

    lua_getfield(L, tbl, "interactive");
    if (!lua_isnil(L, -1))
        spec->interactive = lua_toboolean(L, -1);
    lua_pop(L, 1);
}

static LuaUiBuilderProxy *check_builder(lua_State *L)
{
    LuaUiBuilderProxy *b = (LuaUiBuilderProxy *)luaL_checkudata(L, 1, LUA_UI_BUILDER_MT);
    if (!b || !b->alive || !b->layout)
        luaL_error(L, "UiBuilder can only be used inside panel.on_build");
    return b;
}

static int builder_container_common(lua_State *L, UiDir dir, bool scroll, bool button)
{
    LuaUiBuilderProxy *b = check_builder(L);
    int arg = 2;
    const char *id_arg = NULL;
    int opts_idx = 0;
    int fn_idx = 0;

    if (scroll || button) {
        id_arg = luaL_checkstring(L, arg++);
    }
    if (lua_isfunction(L, arg)) {
        fn_idx = arg;
    } else if (lua_istable(L, arg)) {
        opts_idx = arg++;
        if (lua_isfunction(L, arg))
            fn_idx = arg;
    }

    UiElementSpec spec;
    parse_element_spec(L, opts_idx, dir, id_arg, button, &spec);
    if (scroll) {
        spec.clip_y = true;
        if (opts_idx) {
            lua_getfield(L, opts_idx, "horizontal");
            spec.clip_x = lua_toboolean(L, -1);
            lua_pop(L, 1);
        }
        if (spec.height.kind == UI_SIZE_FIT)
            spec.height.kind = UI_SIZE_GROW;
    }
    if (button) {
        if (!opts_idx || spec.pad_left == 0) {
            spec.pad_left = 8;
            spec.pad_right = 8;
            spec.pad_top = 4;
            spec.pad_bottom = 4;
        }
        if (spec.corner_radius <= 0.0f)
            spec.corner_radius = 6.0f;
    }

    int base = ui_builder_depth(b->layout);
    if (!ui_builder_open(b->layout, &spec))
        return 0;

    if (fn_idx) {
        lua_pushvalue(L, fn_idx);
        int status = lua_pcall(L, 0, 0, 0);
        ui_builder_unwind_to(b->layout, base);
        if (status != LUA_OK)
            return lua_error(L);
    } else {
        /* If no callback passed for container helper, leave open only via begin_box. */
        ui_builder_unwind_to(b->layout, base);
    }
    return 0;
}

static int l_ui_box(lua_State *L)    { return builder_container_common(L, UI_DIR_COLUMN, false, false); }
static int l_ui_row(lua_State *L)    { return builder_container_common(L, UI_DIR_ROW,    false, false); }
static int l_ui_column(lua_State *L) { return builder_container_common(L, UI_DIR_COLUMN, false, false); }
static int l_ui_scroll(lua_State *L) { return builder_container_common(L, UI_DIR_COLUMN, true,  false); }
static int l_ui_button(lua_State *L) { return builder_container_common(L, UI_DIR_ROW,    false, true);  }

static int l_ui_begin_box(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    UiElementSpec spec;
    parse_element_spec(L, lua_istable(L, 2) ? 2 : 0, UI_DIR_COLUMN, NULL, false, &spec);
    lua_pushboolean(L, ui_builder_open(b->layout, &spec));
    return 1;
}

static int l_ui_end_box(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    ui_builder_close(b->layout);
    return 0;
}

static int l_ui_text(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    UiTextSpec ts = {
        .color = { 222, 226, 236, 255 },
        .font_id = 0,
        .wrap_words = false,
        .align = UI_ALIGN_X_LEFT,
    };

    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "color");
        (void)parse_color_arg(L, -1, &ts.color);
        lua_pop(L, 1);

        lua_getfield(L, 3, "font");
        const char *f = lua_tostring(L, -1);
        if (f && strcmp(f, "primary") == 0)
            ts.font_id |= 1u;
        lua_pop(L, 1);

        lua_getfield(L, 3, "bold");
        if (lua_toboolean(L, -1))
            ts.font_id |= 2u;
        lua_pop(L, 1);

        lua_getfield(L, 3, "italic");
        if (lua_toboolean(L, -1))
            ts.font_id |= 4u;
        lua_pop(L, 1);

        lua_getfield(L, 3, "wrap");
        ts.wrap_words = lua_toboolean(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, 3, "align");
        const char *al = lua_tostring(L, -1);
        if (al && strcmp(al, "center") == 0)
            ts.align = UI_ALIGN_X_CENTER;
        else if (al && strcmp(al, "right") == 0)
            ts.align = UI_ALIGN_X_RIGHT;
        lua_pop(L, 1);
    }

    ui_builder_text(b->layout, text, len, &ts);
    return 0;
}

static int l_ui_spacer(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    float px = (float)luaL_optnumber(L, 2, 0.0);
    UiElementSpec spec = {
        .width = { .kind = px > 0.0f ? UI_SIZE_FIXED : UI_SIZE_GROW, .value = px },
        .height = { .kind = px > 0.0f ? UI_SIZE_FIXED : UI_SIZE_GROW, .value = px },
    };
    if (ui_builder_open(b->layout, &spec))
        ui_builder_close(b->layout);
    return 0;
}

static int l_ui_divider(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    UiElementSpec spec = {
        .width = { .kind = UI_SIZE_GROW },
        .height = { .kind = UI_SIZE_FIXED, .value = 1.0f },
        .bg = { 255, 255, 255, 28 },
        .has_bg = true,
    };
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "color");
        (void)parse_color_arg(L, -1, &spec.bg);
        lua_pop(L, 1);
        lua_getfield(L, 2, "thickness");
        if (lua_isnumber(L, -1))
            spec.height.value = (float)lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    if (ui_builder_open(b->layout, &spec))
        ui_builder_close(b->layout);
    return 0;
}

static int l_ui_get_scroll(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    const char *id = luaL_checkstring(L, 2);
    float x = 0, y = 0, cw = 0, ch = 0, vw = 0, vh = 0;
    if (!ui_layout_get_scroll(b->layout, id, &x, &y, &cw, &ch, &vw, &vh)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 6);
    lua_pushnumber(L, x);  lua_setfield(L, -2, "x");
    lua_pushnumber(L, y);  lua_setfield(L, -2, "y");
    lua_pushnumber(L, cw); lua_setfield(L, -2, "content_width");
    lua_pushnumber(L, ch); lua_setfield(L, -2, "content_height");
    lua_pushnumber(L, vw); lua_setfield(L, -2, "view_width");
    lua_pushnumber(L, vh); lua_setfield(L, -2, "view_height");
    return 1;
}

static int l_ui_set_scroll(lua_State *L)
{
    LuaUiBuilderProxy *b = check_builder(L);
    const char *id = luaL_checkstring(L, 2);
    float x = (float)luaL_optnumber(L, 3, 0.0);
    float y = (float)luaL_optnumber(L, 4, 0.0);
    lua_pushboolean(L, ui_layout_set_scroll(b->layout, id, x, y));
    return 1;
}

/* ------------------------------------------------------------------------- */
/* termica.panel.*                                                           */
/* ------------------------------------------------------------------------- */

static bool panel_callback_matches(lua_State *L, int ref, int index)
{
    if (ref == LUA_NOREF)
        return false;
    index = lua_absindex(L, index);
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    bool matches = lua_rawequal(L, index, -1);
    lua_pop(L, 1);
    return matches;
}

static bool set_panel_callback(lua_State *L, int *ref, int index)
{
    if (lua_isfunction(L, index)) {
        if (panel_callback_matches(L, *ref, index))
            return false;
        lua_pushvalue(L, index);
        luaL_unref(L, LUA_REGISTRYINDEX, *ref);
        *ref = luaL_ref(L, LUA_REGISTRYINDEX);
    } else {
        if (*ref == LUA_NOREF)
            return false;
        luaL_unref(L, LUA_REGISTRYINDEX, *ref);
        *ref = LUA_NOREF;
    }
    return true;
}

static int l_panel_register(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    if (!ui)
        return luaL_error(L, "UI state unavailable");
    luaL_checktype(L, 1, LUA_TTABLE);

    lua_getfield(L, 1, "id");
    const char *id = luaL_checkstring(L, -1);
    if (!id[0])
        return luaL_error(L, "panel.register requires non-empty id");

    UiPanelConfig cfg = {0};
    SDL_strlcpy(cfg.id, id, sizeof cfg.id);

    lua_getfield(L, 1, "title");
    const char *title = lua_tostring(L, -1);
    SDL_strlcpy(cfg.title, title ? title : id, sizeof cfg.title);
    lua_pop(L, 1);

    lua_getfield(L, 1, "dock");
    cfg.dock = parse_dock(lua_tostring(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, 1, "width");      cfg.width = (float)luaL_optnumber(L, -1, 260.0);      lua_pop(L, 1);
    lua_getfield(L, 1, "height");     cfg.height = (float)luaL_optnumber(L, -1, 200.0);     lua_pop(L, 1);
    lua_getfield(L, 1, "min_width");  cfg.min_width = (float)luaL_optnumber(L, -1, 140.0);  lua_pop(L, 1);
    lua_getfield(L, 1, "max_width");  cfg.max_width = (float)luaL_optnumber(L, -1, 640.0);  lua_pop(L, 1);
    lua_getfield(L, 1, "min_height"); cfg.min_height = (float)luaL_optnumber(L, -1, 80.0);  lua_pop(L, 1);
    lua_getfield(L, 1, "max_height"); cfg.max_height = (float)luaL_optnumber(L, -1, 600.0);  lua_pop(L, 1);
    lua_getfield(L, 1, "x");          cfg.x = (float)luaL_optnumber(L, -1, 40.0);           lua_pop(L, 1);
    lua_getfield(L, 1, "y");          cfg.y = (float)luaL_optnumber(L, -1, 40.0);           lua_pop(L, 1);
    lua_getfield(L, 1, "z_index");    cfg.z_index = (int)luaL_optinteger(L, -1, 0);         lua_pop(L, 1);

    lua_getfield(L, 1, "visible");
    cfg.visible = lua_isnil(L, -1) ? true : lua_toboolean(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "focusable");
    cfg.focusable = lua_isnil(L, -1) ? true : lua_toboolean(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "resizable");
    cfg.resizable = lua_isnil(L, -1) ? true : lua_toboolean(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "glass");
    cfg.glass = lua_isnil(L, -1) ? true : lua_toboolean(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "scrollable");
    cfg.scrollable = lua_toboolean(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "on_build");
    lua_getfield(L, 1, "on_event");

    int idx = find_lua_panel(ui, cfg.id);
    if (idx < 0) {
        if (ui->panel_count >= UI_MAX_PANELS)
            return luaL_error(L, "too many registered panels (max %d)", UI_MAX_PANELS);
        idx = ui->panel_count++;
        ui->panels[idx] = (LuaUiPanel){ .on_build_ref = LUA_NOREF, .on_event_ref = LUA_NOREF };
    }
    LuaUiPanel *p = &ui->panels[idx];
    bool build_changed = set_panel_callback(L, &p->on_build_ref, -2) || p->disabled;
    set_panel_callback(L, &p->on_event_ref, -1);
    p->disabled = false;
    p->cfg = cfg;

    App *app = lua_engine_app(engine);
    if (app && app->ui_layout) {
        ui_layout_upsert_panel(app->ui_layout, &cfg);
        if (build_changed)
            ui_layout_mark_dirty(app->ui_layout, cfg.id);
    }
    lua_pushboolean(L, true);
    return 1;
}

static int check_panel_arg(lua_State *L, LuaUiState *ui, const char **id)
{
    *id = luaL_checkstring(L, 1);
    int idx = find_lua_panel(ui, *id);
    if (idx < 0)
        lua_pushboolean(L, false);
    return idx;
}

static int l_panel_unregister(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    const char *id;
    int idx = check_panel_arg(L, ui, &id);
    if (idx < 0)
        return 1;
    if (ui->panels[idx].on_build_ref != LUA_NOREF)
        luaL_unref(L, LUA_REGISTRYINDEX, ui->panels[idx].on_build_ref);
    if (ui->panels[idx].on_event_ref != LUA_NOREF)
        luaL_unref(L, LUA_REGISTRYINDEX, ui->panels[idx].on_event_ref);
    for (int i = idx; i + 1 < ui->panel_count; i++)
        ui->panels[i] = ui->panels[i + 1];
    ui->panel_count--;

    App *app = lua_engine_app(engine);
    if (app && app->ui_layout)
        ui_layout_remove_panel(app->ui_layout, id);
    lua_pushboolean(L, true);
    return 1;
}

static int set_panel_visibility(lua_State *L, int mode /* 0=hide, 1=show, 2=toggle */)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    const char *id;
    int idx = check_panel_arg(L, ui, &id);
    if (idx < 0)
        return 1;
    bool next = (mode == 2) ? !ui->panels[idx].cfg.visible : (mode == 1);
    ui->panels[idx].cfg.visible = next;

    App *app = lua_engine_app(engine);
    if (app && app->ui_layout)
        ui_layout_set_visible(app->ui_layout, id, next);
    lua_pushboolean(L, next);
    return 1;
}

static int l_panel_show(lua_State *L)   { return set_panel_visibility(L, 1); }
static int l_panel_hide(lua_State *L)   { return set_panel_visibility(L, 0); }
static int l_panel_toggle(lua_State *L) { return set_panel_visibility(L, 2); }

static int l_panel_is_visible(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    const char *id = luaL_checkstring(L, 1);
    App *app = lua_engine_app(engine);
    if (app && app->ui_layout) {
        lua_pushboolean(L, ui_layout_is_visible(app->ui_layout, id));
        return 1;
    }
    int idx = find_lua_panel(ui, id);
    lua_pushboolean(L, idx >= 0 && ui->panels[idx].cfg.visible);
    return 1;
}

static int l_panel_set_size(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    const char *id = luaL_checkstring(L, 1);
    float w = (float)luaL_optnumber(L, 2, 0.0);
    float h = (float)luaL_optnumber(L, 3, 0.0);
    int idx = find_lua_panel(ui, id);
    if (idx >= 0) {
        if (w > 0.0f)
            ui->panels[idx].cfg.width = w;
        if (h > 0.0f)
            ui->panels[idx].cfg.height = h;
    }
    App *app = lua_engine_app(engine);
    bool ok = (app && app->ui_layout) ? ui_layout_set_size(app->ui_layout, id, w, h) : (idx >= 0);
    lua_pushboolean(L, ok);
    return 1;
}

static int l_panel_focus(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    const char *id = lua_isnoneornil(L, 1) ? NULL : luaL_checkstring(L, 1);
    App *app = lua_engine_app(engine);
    bool ok = (app && app->ui_layout) ? ui_layout_focus_panel(app->ui_layout, id) : false;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_panel_focused(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    App *app = lua_engine_app(engine);
    const char *id = (app && app->ui_layout) ? ui_layout_focused_panel(app->ui_layout) : NULL;
    if (id)
        lua_pushstring(L, id);
    else
        lua_pushnil(L);
    return 1;
}

static int l_panel_mark_dirty(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    const char *id = lua_isnoneornil(L, 1) ? NULL : lua_tostring(L, 1);
    App *app = lua_engine_app(engine);
    if (app && app->ui_layout)
        ui_layout_mark_dirty(app->ui_layout, id);
    return 0;
}

static int l_panel_get_rect(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    const char *id = luaL_checkstring(L, 1);
    App *app = lua_engine_app(engine);
    SDL_FRect r = {0};
    if (!app || !app->ui_layout || !ui_layout_get_rect(app->ui_layout, id, &r)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, r.x); lua_setfield(L, -2, "x");
    lua_pushnumber(L, r.y); lua_setfield(L, -2, "y");
    lua_pushnumber(L, r.w); lua_setfield(L, -2, "width");
    lua_pushnumber(L, r.h); lua_setfield(L, -2, "height");
    return 1;
}

static int l_panel_metrics(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    App *app = lua_engine_app(engine);
    UiMetrics m = (app && app->ui_layout) ? ui_layout_metrics(app->ui_layout) : (UiMetrics){0};
    lua_createtable(L, 0, 7);
    lua_pushinteger(L, (lua_Integer)m.panel_count);           lua_setfield(L, -2, "panel_count");
    lua_pushinteger(L, (lua_Integer)m.visible_count);         lua_setfield(L, -2, "visible_count");
    lua_pushinteger(L, (lua_Integer)m.clay_arena_bytes);      lua_setfield(L, -2, "clay_arena_bytes");
    lua_pushinteger(L, (lua_Integer)m.string_arena_used);     lua_setfield(L, -2, "string_arena_used");
    lua_pushinteger(L, (lua_Integer)m.string_arena_capacity); lua_setfield(L, -2, "string_arena_capacity");
    lua_pushinteger(L, (lua_Integer)m.layout_solves);         lua_setfield(L, -2, "layout_solves");
    lua_pushinteger(L, (lua_Integer)m.layout_skips);          lua_setfield(L, -2, "layout_skips");
    return 1;
}

/* ------------------------------------------------------------------------- */
/* termica.fs.*                                                              */
/* ------------------------------------------------------------------------- */

static int l_fs_list_dir_async(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    App *app = lua_engine_app(engine);
    const char *path = luaL_checkstring(L, 1);

    int opts_idx = 0;
    int cb_idx = 2;
    if (lua_istable(L, 2)) {
        opts_idx = 2;
        cb_idx = 3;
    }
    luaL_checktype(L, cb_idx, LUA_TFUNCTION);

    bool include_hidden = false;
    bool dirs_first = true;
    size_t max_entries = FS_MAX_ENTRIES;
    uint32_t gen = 0;
    if (opts_idx) {
        lua_getfield(L, opts_idx, "include_hidden");
        include_hidden = lua_toboolean(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "dirs_first");
        if (!lua_isnil(L, -1))
            dirs_first = lua_toboolean(L, -1);
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "max_entries");
        if (lua_isinteger(L, -1)) {
            lua_Integer m = lua_tointeger(L, -1);
            if (m > 0)
                max_entries = (size_t)m;
        }
        lua_pop(L, 1);

        lua_getfield(L, opts_idx, "generation");
        if (lua_isinteger(L, -1))
            gen = (uint32_t)lua_tointeger(L, -1);
        lua_pop(L, 1);
    }

    if (!app || !app->fs_worker || !ui) {
        lua_pushnil(L);
        lua_pushstring(L, "fs worker unavailable");
        return 2;
    }

    int slot = -1;
    for (int i = 0; i < (int)(FS_QUEUE_CAP * 2); i++) {
        if (!ui->fs_pending[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        lua_pushnil(L);
        lua_pushstring(L, "too many pending fs requests");
        return 2;
    }

    uint64_t req_id = fs_worker_list_dir_async(app->fs_worker, path,
                                               include_hidden, dirs_first,
                                               max_entries, gen);
    if (req_id == 0) {
        lua_pushnil(L);
        lua_pushstring(L, "failed to enqueue directory scan");
        return 2;
    }

    lua_pushvalue(L, cb_idx);
    ui->fs_pending[slot].req_id = req_id;
    ui->fs_pending[slot].cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    ui->fs_pending[slot].active = true;

    lua_pushinteger(L, (lua_Integer)req_id);
    return 1;
}

static int l_fs_cancel(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    App *app = lua_engine_app(engine);
    uint64_t req_id = (uint64_t)luaL_checkinteger(L, 1);

    if (app && app->fs_worker)
        fs_worker_cancel(app->fs_worker, req_id);
    if (ui) {
        for (int i = 0; i < (int)(FS_QUEUE_CAP * 2); i++) {
            if (ui->fs_pending[i].active && ui->fs_pending[i].req_id == req_id) {
                if (ui->fs_pending[i].cb_ref != LUA_NOREF)
                    luaL_unref(L, LUA_REGISTRYINDEX, ui->fs_pending[i].cb_ref);
                ui->fs_pending[i].cb_ref = LUA_NOREF;
                ui->fs_pending[i].active = false;
                ui->fs_pending[i].req_id = 0;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* termica.workspace.*                                                       */
/* ------------------------------------------------------------------------- */

static int l_workspace_apply_layout(lua_State *L)
{
    LuaEngine *engine = lua_engine_from_state(L);
    LuaUiState *ui = ui_from_engine(engine);
    App *app = lua_engine_app(engine);
    luaL_checktype(L, 1, LUA_TTABLE);

    if (!app || !app->ui_layout) {
        lua_pushboolean(L, false);
        return 1;
    }

    lua_getfield(L, 1, "panels");
    if (lua_istable(L, -1)) {
        int n = (int)luaL_len(L, -1);
        for (int i = 1; i <= n; i++) {
            lua_rawgeti(L, -1, i);
            if (lua_istable(L, -1)) {
                int spec = lua_gettop(L);
                lua_getfield(L, spec, "id");
                const char *id = lua_tostring(L, -1);
                lua_getfield(L, spec, "visible");
                bool has_visible = !lua_isnil(L, -1);
                bool visible = lua_toboolean(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, spec, "dock");
                const char *dock = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : NULL;
                lua_getfield(L, spec, "width");
                float w = lua_isnumber(L, -1) ? (float)lua_tonumber(L, -1) : 0.0f;
                lua_pop(L, 1);
                lua_getfield(L, spec, "height");
                float h = lua_isnumber(L, -1) ? (float)lua_tonumber(L, -1) : 0.0f;
                lua_pop(L, 1);

                int idx = find_lua_panel(ui, id);
                if (idx >= 0) {
                    UiPanelConfig *cfg = &ui->panels[idx].cfg;
                    if (has_visible) {
                        cfg->visible = visible;
                        ui_layout_set_visible(app->ui_layout, id, visible);
                    }
                    if (dock) {
                        cfg->dock = parse_dock(dock);
                        ui_layout_upsert_panel(app->ui_layout, cfg);
                    }
                    if (w > 0.0f || h > 0.0f) {
                        if (w > 0.0f) cfg->width = w;
                        if (h > 0.0f) cfg->height = h;
                        ui_layout_set_size(app->ui_layout, id, w, h);
                    }
                }
                lua_pop(L, 2); /* dock and id */
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, 1, "splits");
    if (lua_istable(L, -1) && app->window) {
        int n = (int)luaL_len(L, -1);
        for (int i = 1; i <= n; i++) {
            lua_rawgeti(L, -1, i);
            if (lua_istable(L, -1)) {
                lua_getfield(L, -1, "direction");
                const char *dir = lua_tostring(L, -1);
                lua_pop(L, 1);
                if (dir && (strcmp(dir, "right") == 0 || strcmp(dir, "horizontal") == 0))
                    (void)app_split_pane(app, SPLIT_LEFT_RIGHT);
                else if (dir && (strcmp(dir, "bottom") == 0 || strcmp(dir, "vertical") == 0))
                    (void)app_split_pane(app, SPLIT_TOP_BOTTOM);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    lua_pushboolean(L, true);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Build & Event Dispatch                                                    */
/* ------------------------------------------------------------------------- */

static void disable_panel_callback(LuaUiState *ui, lua_State *L, const char *id,
                                   int callback, bool build)
{
    int idx = find_lua_panel(ui, id);
    if (idx < 0)
        return;
    LuaUiPanel *p = &ui->panels[idx];
    if (panel_callback_matches(L, build ? p->on_build_ref : p->on_event_ref, callback))
        p->disabled = true;
}

static bool on_build_panel(App *app, UiLayoutState *state,
                           const UiPanelConfig *panel, void *user_data)
{
    LuaEngine *engine = (LuaEngine *)user_data;
    LuaUiState *ui = ui_from_engine(engine);
    lua_State *L = engine ? lua_engine_state(engine) : NULL;
    if (!ui || !L || !panel)
        return false;

    int idx = find_lua_panel(ui, panel->id);
    if (idx < 0 || ui->panels[idx].disabled || ui->panels[idx].on_build_ref == LUA_NOREF)
        return false;

    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->panels[idx].on_build_ref);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return false;
    }
    /* The callback may remove or replace this panel, invalidating idx/ref. */
    int callback = lua_gettop(L);
    lua_pushvalue(L, callback);

    LuaUiBuilderProxy *proxy = (LuaUiBuilderProxy *)lua_newuserdatauv(L, sizeof *proxy, 0);
    proxy->layout = state;
    proxy->app = app;
    SDL_strlcpy(proxy->panel_id, panel->id, sizeof proxy->panel_id);
    proxy->alive = true;
    luaL_setmetatable(L, LUA_UI_BUILDER_MT);

    lua_createtable(L, 0, 5);
    lua_pushstring(L, panel->id);       lua_setfield(L, -2, "id");
    lua_pushnumber(L, panel->width);    lua_setfield(L, -2, "width");
    lua_pushnumber(L, panel->height);   lua_setfield(L, -2, "height");
    const char *foc = ui_layout_focused_panel(state);
    lua_pushboolean(L, foc && strcmp(foc, panel->id) == 0);
    lua_setfield(L, -2, "focused");
    Session *active = app ? app_active_session(app) : NULL;
    if (active) {
        lua_pushstring(L, term_pwd(&active->term));
        lua_setfield(L, -2, "cwd");
    }

    int base_depth = ui_builder_depth(state);
    lua_engine_begin_hook_budget(engine);
    int status = lua_engine_pcall_anchored(L, 2, 0);
    lua_engine_end_hook_budget(engine);

    proxy->alive = false;
    ui_builder_unwind_to(state, base_depth);

    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua panel '%s' on_build: %s\n",
                panel->id, err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua panel build failed; disabled until reload"));
        disable_panel_callback(ui, L, panel->id, callback, true);
    }
    lua_settop(L, callback - 1);
    return status == LUA_OK;
}

static bool on_panel_event(App *app, const UiEvent *ev, void *user_data)
{
    (void)app;
    LuaEngine *engine = (LuaEngine *)user_data;
    LuaUiState *ui = ui_from_engine(engine);
    lua_State *L = engine ? lua_engine_state(engine) : NULL;
    if (!ui || !L || !ev || !ev->panel_id)
        return false;

    int idx = find_lua_panel(ui, ev->panel_id);
    if (idx < 0 || ui->panels[idx].disabled || ui->panels[idx].on_event_ref == LUA_NOREF)
        return false;

    lua_rawgeti(L, LUA_REGISTRYINDEX, ui->panels[idx].on_event_ref);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return false;
    }
    int callback = lua_gettop(L);
    lua_pushvalue(L, callback);
    char panel_id[UI_MAX_ID_LEN];
    SDL_strlcpy(panel_id, ev->panel_id, sizeof panel_id);

    lua_createtable(L, 0, 9);
    lua_pushstring(L, ev->type ? ev->type : "");
    lua_setfield(L, -2, "type");
    lua_pushstring(L, ev->panel_id);
    lua_setfield(L, -2, "panel_id");
    lua_pushstring(L, ev->element_id ? ev->element_id : "");
    lua_setfield(L, -2, "id");
    lua_pushinteger(L, ev->button);
    lua_setfield(L, -2, "button");
    lua_pushinteger(L, ev->clicks);
    lua_setfield(L, -2, "clicks");
    lua_pushnumber(L, ev->x);
    lua_setfield(L, -2, "x");
    lua_pushnumber(L, ev->y);
    lua_setfield(L, -2, "y");
    lua_pushnumber(L, ev->wheel_y);
    lua_setfield(L, -2, "wheel_y");
    if (ev->key != 0) {
        const char *kname = SDL_GetKeyName((SDL_Keycode)ev->key);
        lua_pushstring(L, kname ? kname : "");
        lua_setfield(L, -2, "key");
        lua_pushinteger(L, (lua_Integer)ev->mods);
        lua_setfield(L, -2, "mods");
    }

    lua_engine_begin_hook_budget(engine);
    int status = lua_pcall(L, 1, 1, 0);
    lua_engine_end_hook_budget(engine);

    if (status != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        fprintf(stderr, "lua panel '%s' on_event: %s\n",
                panel_id, err ? err : "error");
        toast_show(TOAST_WARNING, TR("Lua panel event failed; disabled until reload"));
        disable_panel_callback(ui, L, panel_id, callback, false);
    }
    bool consumed = status == LUA_OK && lua_toboolean(L, -1);
    lua_settop(L, callback - 1);
    return consumed;
}

void lua_ui_register(lua_State *L, LuaEngine *engine)
{
    (void)engine;
    if (luaL_newmetatable(L, LUA_UI_BUILDER_MT)) {
        static const luaL_Reg methods[] = {
            { "box",        l_ui_box },
            { "row",        l_ui_row },
            { "column",     l_ui_column },
            { "scroll",     l_ui_scroll },
            { "button",     l_ui_button },
            { "begin_box",  l_ui_begin_box },
            { "end_box",    l_ui_end_box },
            { "text",       l_ui_text },
            { "spacer",     l_ui_spacer },
            { "divider",    l_ui_divider },
            { "get_scroll", l_ui_get_scroll },
            { "set_scroll", l_ui_set_scroll },
            { NULL, NULL }
        };
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);

    static const luaL_Reg panel_funcs[] = {
        { "register",   l_panel_register },
        { "unregister", l_panel_unregister },
        { "show",       l_panel_show },
        { "hide",       l_panel_hide },
        { "toggle",     l_panel_toggle },
        { "is_visible", l_panel_is_visible },
        { "set_size",   l_panel_set_size },
        { "focus",      l_panel_focus },
        { "focused",    l_panel_focused },
        { "mark_dirty", l_panel_mark_dirty },
        { "get_rect",   l_panel_get_rect },
        { "metrics",    l_panel_metrics },
        { NULL, NULL }
    };
    luaL_newlib(L, panel_funcs);
    lua_setfield(L, -2, "panel");

    static const luaL_Reg fs_funcs[] = {
        { "list_dir_async", l_fs_list_dir_async },
        { "cancel",         l_fs_cancel },
        { NULL, NULL }
    };
    luaL_newlib(L, fs_funcs);
    lua_setfield(L, -2, "fs");

    static const luaL_Reg ws_funcs[] = {
        { "apply_layout", l_workspace_apply_layout },
        { NULL, NULL }
    };
    luaL_newlib(L, ws_funcs);
    lua_setfield(L, -2, "workspace");
}

void lua_ui_attach(App *app)
{
    if (!app || !app->ui_layout || !app->lua)
        return;
    lua_engine_set_app(app->lua, app);
    ui_layout_set_build_callback(app->ui_layout, on_build_panel, app->lua);
    ui_layout_set_event_callback(app->ui_layout, on_panel_event, app->lua);
}

void lua_ui_detach(App *app)
{
    if (!app)
        return;
    if (app->ui_layout) {
        ui_layout_set_build_callback(app->ui_layout, NULL, NULL);
        ui_layout_set_event_callback(app->ui_layout, NULL, NULL);
    }
    LuaUiState *ui = ui_from_engine(app->lua);
    lua_State *L = app->lua ? lua_engine_state(app->lua) : NULL;
    if (ui) {
        for (int i = 0; i < (int)(FS_QUEUE_CAP * 2); i++) {
            if (ui->fs_pending[i].active) {
                if (app->fs_worker && ui->fs_pending[i].req_id != 0)
                    fs_worker_cancel(app->fs_worker, ui->fs_pending[i].req_id);
                if (L && ui->fs_pending[i].cb_ref != LUA_NOREF)
                    luaL_unref(L, LUA_REGISTRYINDEX, ui->fs_pending[i].cb_ref);
                ui->fs_pending[i].cb_ref = LUA_NOREF;
                ui->fs_pending[i].active = false;
                ui->fs_pending[i].req_id = 0;
            }
        }
    }
}

void lua_ui_sync_after_reload(App *app)
{
    if (!app || !app->ui_layout)
        return;
    ui_layout_clear_panels(app->ui_layout);
    if (!app->lua)
        return;
    lua_engine_set_app(app->lua, app);
    ui_layout_set_build_callback(app->ui_layout, on_build_panel, app->lua);
    ui_layout_set_event_callback(app->ui_layout, on_panel_event, app->lua);

    LuaUiState *ui = ui_from_engine(app->lua);
    if (!ui)
        return;
    for (int i = 0; i < ui->panel_count; i++)
        ui_layout_upsert_panel(app->ui_layout, &ui->panels[i].cfg);
    ui_layout_mark_dirty(app->ui_layout, NULL);
}

bool lua_ui_poll_fs(App *app)
{
    if (!app || !app->fs_worker || !app->lua)
        return false;
    LuaUiState *ui = ui_from_engine(app->lua);
    lua_State *L = lua_engine_state(app->lua);
    if (!ui || !L)
        return false;

    bool any = false;
    FsListResult res = {0};
    while (fs_worker_poll_result(app->fs_worker, &res)) {
        any = true;
        int slot = -1;
        for (int i = 0; i < (int)(FS_QUEUE_CAP * 2); i++) {
            if (ui->fs_pending[i].active && ui->fs_pending[i].req_id == res.req_id) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            fs_list_result_free(&res);
            continue;
        }

        int cb_ref = ui->fs_pending[slot].cb_ref;
        ui->fs_pending[slot].cb_ref = LUA_NOREF;
        ui->fs_pending[slot].active = false;
        ui->fs_pending[slot].req_id = 0;

        if (!res.cancelled && cb_ref != LUA_NOREF) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, cb_ref);
            if (lua_type(L, -1) == LUA_TFUNCTION) {
                if (res.error_code != 0) {
                    lua_pushnil(L);
                    lua_pushstring(L, res.error[0] ? res.error : "directory scan failed");
                } else {
                    lua_createtable(L, (int)res.count, 0);
                    for (size_t i = 0; i < res.count; i++) {
                        const FsDirEntry *e = &res.entries[i];
                        lua_createtable(L, 0, 5);
                        lua_pushstring(L, e->name);       lua_setfield(L, -2, "name");
                        lua_pushboolean(L, e->is_dir);    lua_setfield(L, -2, "is_dir");
                        lua_pushboolean(L, e->is_symlink); lua_setfield(L, -2, "is_symlink");
                        lua_pushinteger(L, (lua_Integer)e->size);  lua_setfield(L, -2, "size");
                        lua_pushinteger(L, (lua_Integer)e->mtime); lua_setfield(L, -2, "mtime");
                        lua_rawseti(L, -2, (int)(i + 1));
                    }
                    lua_pushnil(L);
                }

                lua_createtable(L, 0, 6);
                lua_pushinteger(L, (lua_Integer)res.req_id); lua_setfield(L, -2, "req_id");
                lua_pushinteger(L, (lua_Integer)res.gen);    lua_setfield(L, -2, "generation");
                lua_pushstring(L, res.path);                 lua_setfield(L, -2, "path");
                lua_pushinteger(L, (lua_Integer)res.count);  lua_setfield(L, -2, "count");
                lua_pushboolean(L, res.truncated);           lua_setfield(L, -2, "truncated");
                lua_pushboolean(L, res.cancelled);           lua_setfield(L, -2, "cancelled");

                lua_engine_begin_hook_budget(app->lua);
                int status = lua_pcall(L, 3, 0, 0);
                lua_engine_end_hook_budget(app->lua);
                if (status != LUA_OK) {
                    const char *err = lua_tostring(L, -1);
                    fprintf(stderr, "lua fs callback: %s\n", err ? err : "error");
                    toast_show(TOAST_WARNING, TR("Lua filesystem callback failed"));
                    lua_pop(L, 1);
                }
            } else {
                lua_pop(L, 1);
            }
        }
        if (cb_ref != LUA_NOREF)
            luaL_unref(L, LUA_REGISTRYINDEX, cb_ref);
        fs_list_result_free(&res);
    }

    return any;
}
