/*
 * termica - automation hooks over IPC. See automation.h.
 *
 * Strict C23.
 */
#include "automation.h"
#include "policy_ui.h"
#include "ssh_ui.h"
#include "i18n.h"
#include "approvals_ui.h"

#include "attention.h"
#include "i18n.h"
#include "chrome.h"
#include "tab_style.h"
#include "i18n.h"
#include "input.h"
#include "keys.h"
#include "i18n.h"
#include "layout.h"
#include "lua_engine.h"
#include "program_status.h"
#include "i18n.h"
#include "session.h"
#include "term.h"
#include "i18n.h"
#include "toast.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool automation_enabled(void)
{
    static int cached = -1;

    if (cached < 0) {
        const char *value = SDL_getenv("TERMICA_AUTOMATION");
        cached = value && strcmp(value, "1") == 0;
    }
    return cached == 1;
}

static void set_err(char *error, size_t cap, const char *message)
{
    if (error && cap)
        SDL_strlcpy(error, message, cap);
}

static SDL_Keymod sdl_mods_from(uint8_t mods)
{
    SDL_Keymod out = SDL_KMOD_NONE;

    if (mods & KEY_MOD_CTRL)  out |= SDL_KMOD_LCTRL;
    if (mods & KEY_MOD_SHIFT) out |= SDL_KMOD_LSHIFT;
    if (mods & KEY_MOD_ALT)   out |= SDL_KMOD_LALT;
    if (mods & KEY_MOD_SUPER) out |= SDL_KMOD_LGUI;
    return out;
}

static SDL_Keymod parse_mods(const char *text)
{
    SDL_Keymod out = SDL_KMOD_NONE;

    if (!text)
        return out;
    if (SDL_strcasestr(text, "ctrl"))  out |= SDL_KMOD_LCTRL;
    if (SDL_strcasestr(text, "shift")) out |= SDL_KMOD_LSHIFT;
    if (SDL_strcasestr(text, "alt"))   out |= SDL_KMOD_LALT;
    if (SDL_strcasestr(text, "win") || SDL_strcasestr(text, "super"))
        out |= SDL_KMOD_LGUI;
    return out;
}

static void type_text(App *app, const char *text)
{
    SDL_TextInputEvent ev;

    SDL_zero(ev);
    ev.type = SDL_EVENT_TEXT_INPUT;
    ev.windowID = SDL_GetWindowID(app->window);
    ev.text = text;
    input_handle_text_input(app, &ev);
}

/* One chord, as SDL would deliver it: the key event and, for a printable
 * key without a shortcut modifier, the text event that follows. */
static bool press_key(App *app, const char *chord, char *error, size_t cap)
{
    SDL_Scancode scancode;
    uint8_t mods;
    SDL_KeyboardEvent ev;
    SDL_Keymod saved = SDL_GetModState();

    if (!keys_parse_chord(chord, &scancode, &mods)) {
        char message[160];
        snprintf(message, sizeof message, "unknown key '%.100s'", chord);
        set_err(error, cap, message);
        return false;
    }
    SDL_zero(ev);
    ev.type = SDL_EVENT_KEY_DOWN;
    ev.windowID = SDL_GetWindowID(app->window);
    ev.scancode = scancode;
    ev.mod = sdl_mods_from(mods);
    ev.key = SDL_GetKeyFromScancode(scancode, ev.mod, false);
    ev.down = true;
    SDL_SetModState(ev.mod);
    input_handle_key_down(app, &ev);
    if (input_key_is_text(&ev) && ev.key >= 0x20 && ev.key < 0x7f) {
        char text[2] = { (char)ev.key, '\0' };
        type_text(app, text);
    }
    SDL_SetModState(saved);
    app->needs_redraw = true;
    return true;
}

typedef struct KeysCtx {
    App   *app;
    char  *error;
    size_t cap;
    int    count;
} KeysCtx;

static bool keys_each(const char *value, size_t length, void *userdata)
{
    KeysCtx *ctx = (KeysCtx *)userdata;
    char item[1024];

    if (!json_decode_string(value, length, item, sizeof item, nullptr)) {
        set_err(ctx->error, ctx->cap, "keys must be strings");
        return false;
    }
    ctx->count++;
    if (strncmp(item, "text:", 5) == 0) {
        type_text(ctx->app, item + 5);
        return true;
    }
    return press_key(ctx->app, item, ctx->error, ctx->cap);
}

/* The window position of a cell's centre in the active pane. */
static void cell_point(const App *app, int64_t col, int64_t row, float *x, float *y)
{
    *x = (float)app->grid_left + ((float)col + 0.5f) * (float)app->glyphs.cell_width;
    *y = (float)app->grid_top + ((float)row + 0.5f) * (float)app->glyphs.cell_height;
}

static bool do_mouse(App *app, const char *params, size_t plen, char *error, size_t cap)
{
    char action[16] = "click";
    char mods_text[64] = "";
    int64_t col = 0, row = 0, button = 1, clicks = 1, delta = 1;
    float x, y;
    SDL_Keymod saved = SDL_GetModState();
    SDL_Keymod mods;
    SDL_WindowID window = SDL_GetWindowID(app->window);

    (void)json_get_string(params, plen, "action", action, sizeof action, nullptr);
    (void)json_get_string(params, plen, "mods", mods_text, sizeof mods_text, nullptr);
    (void)json_get_int64(params, plen, "col", &col);
    (void)json_get_int64(params, plen, "row", &row);
    (void)json_get_int64(params, plen, "button", &button);
    (void)json_get_int64(params, plen, "clicks", &clicks);
    (void)json_get_int64(params, plen, "delta", &delta);
    mods = parse_mods(mods_text);
    cell_point(app, col, row, &x, &y);
    {
        /* IP-202: window coordinates, for the tab strip and menus. */
        int64_t wx, wy;
        if (json_get_int64(params, plen, "x", &wx) && json_get_int64(params, plen, "y", &wy)) {
            x = (float)wx;
            y = (float)wy;
        }
    }
    SDL_SetModState(mods);

    if (strcmp(action, "wheel") == 0) {
        SDL_MouseWheelEvent ev;
        SDL_zero(ev);
        ev.type = SDL_EVENT_MOUSE_WHEEL;
        ev.windowID = window;
        ev.y = (float)delta;
        ev.integer_y = (Sint32)delta;
        ev.mouse_x = x;
        ev.mouse_y = y;
        input_handle_mouse_wheel(app, &ev);
    } else {
        SDL_MouseMotionEvent motion;
        SDL_zero(motion);
        motion.type = SDL_EVENT_MOUSE_MOTION;
        motion.windowID = window;
        motion.x = x;
        motion.y = y;
        input_handle_mouse_motion(app, &motion);
        if (strcmp(action, "move") != 0) {
            SDL_MouseButtonEvent ev;
            SDL_zero(ev);
            ev.windowID = window;
            ev.button = (Uint8)button;
            ev.clicks = (Uint8)clicks;
            ev.x = x;
            ev.y = y;
            if (strcmp(action, "down") == 0 || strcmp(action, "click") == 0) {
                ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                ev.down = true;
                input_handle_mouse_button(app, &ev);
            }
            if (strcmp(action, "up") == 0 || strcmp(action, "click") == 0) {
                ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
                ev.down = false;
                input_handle_mouse_button(app, &ev);
            }
            if (strcmp(action, "down") != 0 && strcmp(action, "up") != 0 &&
                strcmp(action, "click") != 0) {
                SDL_SetModState(saved);
                set_err(error, cap, "action must be move, down, up, click or wheel");
                return false;
            }
        }
    }
    SDL_SetModState(saved);
    app->needs_redraw = true;
    return true;
}

static void wake_pty(void)
{
    SDL_Event event;

    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_PTY;
    SDL_PushEvent(&event);
}

/* A pane's command blocks (IP-102). */
static void state_blocks(App *app, Session *s, JsonBuf *out)
{
    static const char *const states[] = { "prompt", "input", "running", "done" };
    GhosttyTerminalScrollbar bar = { 0 };
    TermBlocks *b = &s->term.blocks;
    bool first = true;

    (void)term_scrollbar(&s->term, &bar);
    jbuf_append_ch(out, '[');
    /* Oldest first; only the last 32 keep the state small. */
    for (int i = b->count < 32 ? b->count - 1 : 31; i >= 0; i--) {
        const Block *block = blocks_newest(b, i);
        BlockRows rows;
        bool mapped = blocks_rows(block, bar.total, &rows);
        char *output = nullptr;

        if (!first)
            jbuf_append_ch(out, ',');
        first = false;
        jbuf_append(out, "{\"id\":");
        jbuf_append_uint(out, block->id);
        jbuf_append(out, ",\"state\":");
        jbuf_append_cstr(out, states[block->state]);
        jbuf_append(out, ",\"command\":");
        jbuf_append_cstr(out, block->command);
        jbuf_append(out, ",\"command_from_shell\":");
        jbuf_append_bool(out, block->command_from_shell);
        jbuf_append(out, ",\"has_exit\":");
        jbuf_append_bool(out, block->has_exit);
        jbuf_append(out, ",\"exit_code\":");
        jbuf_append_int(out, block->exit_code);
        jbuf_append(out, ",\"folded\":");
        jbuf_append_bool(out, block->folded);
        jbuf_append(out, ",\"mapped\":");
        jbuf_append_bool(out, mapped);
        if (mapped) {
            jbuf_append(out, ",\"prompt_row\":");
            jbuf_append_uint(out, rows.prompt);
            jbuf_append(out, ",\"output_first\":");
            jbuf_append_uint(out, rows.output_first);
            jbuf_append(out, ",\"last_row\":");
            jbuf_append_uint(out, rows.last);
        }
        if (block->state == BLOCK_DONE)
            output = blocks_ui_output_text(s, block);
        jbuf_append(out, ",\"output\":");
        jbuf_append_cstr(out, output ? output : "");
        free(output);
        jbuf_append_ch(out, '}');
    }
    jbuf_append_ch(out, ']');
    if (app->blocks_ui.view.active && s == app_active_session(app)) {
        /* The folded view as drawn: one letter per display row. */
        char kinds[FOLD_ROWS_MAX + 1];
        int n = app->blocks_ui.view.rows;

        for (int d = 0; d < n; d++)
            kinds[d] = "ESVF"[app->blocks_ui.view.slot[d].kind];
        kinds[n] = '\0';
        jbuf_append(out, ",\"fold_rows\":");
        jbuf_append_cstr(out, kinds);
    }
}

/* The palette, copy mode, hints and link hover (IP-103 to IP-105). */
static const char *const PALETTE_KIND_NAMES[] = {
    "action", "lua", "theme", "shell", "tab", "workspace", "directory",
    "tab_color", "tab_icon", "layout", "layout_delete", "notification", "approval",
    "ledger", "policy", "ssh_host"
};
static_assert(sizeof PALETTE_KIND_NAMES / sizeof PALETTE_KIND_NAMES[0] == PALETTE_KIND_COUNT,
              "a name for every palette kind");

static void state_block_ui(App *app, JsonBuf *out)
{
    static const char *const names[BLOCK_BUTTON_COUNT] = { "command", "output", "all", "rerun", "fold" };
    const BlocksUiState *ui = &app->blocks_ui;
    float cw = (float)app->glyphs.cell_width, ch = (float)app->glyphs.cell_height;

    jbuf_append(out, ",\"block_ui\":{\"enabled\":");
    jbuf_append(out, app->settings.command_blocks ? "true" : "false");
    jbuf_append(out, ",\"hover_id\":");
    jbuf_append_uint(out, ui->hover_id);
    jbuf_append(out, ",\"buttons\":[");
    for (int k = 0; ui->buttons_shown && cw > 0 && ch > 0 && k < BLOCK_BUTTON_COUNT; k++) {
        if (k)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"name\":");
        jbuf_append_cstr(out, names[k]);
        jbuf_append(out, ",\"col\":");
        jbuf_append_int(out, (int64_t)((ui->buttons[k].x + cw * 1.5f - (float)app->grid_left) / cw));
        jbuf_append(out, ",\"row\":");
        jbuf_append_int(out, (int64_t)((ui->buttons[k].y + ch * 0.5f - (float)app->grid_top) / ch));
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"summaries\":[");
    for (int i = 0; ch > 0 && i < ui->summary_count; i++) {
        if (i)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"id\":");
        jbuf_append_uint(out, ui->summary_id[i]);
        jbuf_append(out, ",\"row\":");
        jbuf_append_int(out, (int64_t)((ui->summary[i].y + ch * 0.5f - (float)app->grid_top) / ch));
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "]}");
}

/* A rectangle in pixels, reported in window coordinates (what
 * automation_mouse's x and y take). */
static void rect_json(App *app, JsonBuf *out, SDL_FRect r)
{
    int w = 0, h = 0, pw = 0, ph = 0;
    float sx = 1.0f, sy = 1.0f;

    SDL_GetWindowSize(app->window, &w, &h);
    SDL_GetWindowSizeInPixels(app->window, &pw, &ph);
    if (pw > 0 && ph > 0) {
        sx = (float)w / (float)pw;
        sy = (float)h / (float)ph;
    }
    jbuf_append(out, "{\"x\":");
    jbuf_append_int(out, (int)(r.x * sx));
    jbuf_append(out, ",\"y\":");
    jbuf_append_int(out, (int)(r.y * sy));
    jbuf_append(out, ",\"w\":");
    jbuf_append_int(out, (int)(r.w * sx));
    jbuf_append(out, ",\"h\":");
    jbuf_append_int(out, (int)(r.h * sy));
    jbuf_append_ch(out, '}');
}

/* Tabs of the active workspace with their IP-202 state, the tab menu and
 * the rename field. */
static void state_tabs(App *app, JsonBuf *out)
{
    const Workspace *ws = layout_active_workspace(&app->layout);
    const TabUiState *t = &app->tab_ui;
    static const char *const kinds[] = { "rename", "reset_name", "colors", "icons", "pin",
                                         "duplicate", "move_workspace", "close_others", "close" };

    jbuf_append(out, ",\"tabs\":[");
    for (int i = 0; ws && i < ws->tab_count; i++) {
        const Tab *tab = ws->tabs[i];
        char label[128];
        uint8_t badge = attention_top(app_tab_attention(app, i));
        GhosttyTerminalProgressState pstate;
        int8_t progress = -1;
        int icon = tab_icon_find(tab->icon);
        SDL_FRect r;

        chrome_tab_title(app, i, label, sizeof label);
        if (i)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"index\":");
        jbuf_append_int(out, i);
        jbuf_append(out, ",\"id\":");
        jbuf_append_uint(out, tab->id);
        jbuf_append(out, ",\"name\":");
        jbuf_append_cstr(out, tab->title);
        jbuf_append(out, ",\"label\":");
        jbuf_append_cstr(out, label);
        jbuf_append(out, ",\"color\":");
        jbuf_append_cstr(out, tab_color_name(tab->color) ? tab_color_name(tab->color) : "none");
        jbuf_append(out, ",\"icon\":");
        jbuf_append_cstr(out, icon >= 0 ? tab_icon_name(icon) : tab->icon);
        jbuf_append(out, ",\"pinned\":");
        jbuf_append_bool(out, tab->pinned);
        jbuf_append(out, ",\"active\":");
        jbuf_append_bool(out, i == ws->active_tab);
        jbuf_append(out, ",\"pane_count\":");
        jbuf_append_int(out, layout_tab_pane_count(tab));
        jbuf_append(out, ",\"unread\":");
        jbuf_append_int(out, inbox_unread_for_tab(&app->inbox, tab->id));
        jbuf_append(out, ",\"activity\":");
        jbuf_append_cstr(out, badge ? attention_name(badge)
                              : app_tab_running(app, i) ? "running" : "idle");
        jbuf_append(out, ",\"progress\":");
        if (app_tab_progress(app, i, &pstate, &progress))
            jbuf_append_int(out, progress);
        else
            jbuf_append(out, "null");
        jbuf_append(out, ",\"rect\":");
        if (chrome_tab_rect(app, i, &r))
            rect_json(app, out, r);
        else
            jbuf_append(out, "null");
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"tab_menu\":{\"open\":");
    jbuf_append_bool(out, t->menu_open);
    jbuf_append(out, ",\"tab_id\":");
    jbuf_append_uint(out, t->menu_open ? t->menu_tab : 0);
    jbuf_append(out, ",\"selected\":");
    jbuf_append_int(out, t->selected);
    jbuf_append(out, ",\"column\":");
    jbuf_append_int(out, t->column);
    jbuf_append(out, ",\"rows\":[");
    for (int r = 0; t->menu_open && r < t->row_count; r++) {
        SDL_FRect rect;

        if (r)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"label\":");
        jbuf_append_cstr(out, t->rows[r].label);
        jbuf_append(out, ",\"kind\":");
        jbuf_append_cstr(out, kinds[t->rows[r].kind]);
        jbuf_append(out, ",\"rect\":");
        if (tab_ui_menu_rect(app, r, -1, &rect))
            rect_json(app, out, rect);
        else
            jbuf_append(out, "null");
        if (t->rows[r].kind == TAB_MENU_COLORS || t->rows[r].kind == TAB_MENU_ICONS) {
            jbuf_append(out, ",\"cells\":[");
            for (int c = 0; tab_ui_menu_rect(app, r, c, &rect); c++) {
                if (c)
                    jbuf_append_ch(out, ',');
                rect_json(app, out, rect);
            }
            jbuf_append_ch(out, ']');
        }
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "]},\"rename\":{\"active\":");
    jbuf_append_bool(out, t->renaming);
    jbuf_append(out, ",\"text\":");
    jbuf_append_cstr(out, t->renaming ? t->rename_text : "");
    jbuf_append(out, "},\"layout_presets\":[");
    {
        const LayoutPresets *p = t->presets_loaded ? t->presets : nullptr;
        for (int i = 0; p && i < p->count; i++) {
            if (i)
                jbuf_append_ch(out, ',');
            jbuf_append(out, "{\"name\":");
            jbuf_append_cstr(out, p->items[i].name);
            jbuf_append(out, ",\"shape\":");
            jbuf_append_cstr(out, p->items[i].shape);
            jbuf_append_ch(out, '}');
        }
    }
    jbuf_append(out, "],\"palette_prompt\":");
    jbuf_append_bool(out, app->palette_prompt != 0);
}

/* Workspaces and the project opened in each (IP-201). */
static void state_projects(App *app, JsonBuf *out)
{
    const Layout *l = &app->layout;

    jbuf_append(out, ",\"workspaces\":[");
    for (int w = 0; w < l->workspace_count; w++) {
        const Workspace *ws = l->workspaces[w];
        const ProjectOpen *open = project_ui_for_workspace(app, ws->id);

        if (w)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"id\":");
        jbuf_append_uint(out, ws->id);
        jbuf_append(out, ",\"name\":");
        jbuf_append_cstr(out, ws->name);
        jbuf_append(out, ",\"active\":");
        jbuf_append_bool(out, w == l->active_workspace);
        jbuf_append(out, ",\"tab_count\":");
        jbuf_append_int(out, ws->tab_count);
        jbuf_append(out, ",\"project\":");
        jbuf_append_cstr(out, open ? open->root : "");
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"project\":{\"prompt_count\":");
    jbuf_append_uint(out, app->project.prompt_count);
    jbuf_append(out, ",\"last_prompt\":");
    jbuf_append_cstr(out, app->project.last_prompt);
    jbuf_append(out, ",\"theme_active\":");
    jbuf_append_bool(out, app->project.theme_active);
    jbuf_append(out, ",\"scheme\":");
    jbuf_append_cstr(out, app->settings.colors.scheme_name);
    jbuf_append_ch(out, '}');
}

static void state_overlays(App *app, JsonBuf *out)
{
    const Palette *p = &app->palette;

    state_block_ui(app, out);
    state_projects(app, out);
    state_tabs(app, out);

    /* IP-204 */
    jbuf_append(out, ",\"autosave\":{\"enabled\":");
    jbuf_append_bool(out, app->settings.autosave);
    jbuf_append(out, ",\"owner\":");
    jbuf_append_bool(out, app->autosave.owner == 1);
    jbuf_append(out, ",\"restored\":");
    jbuf_append_bool(out, app->autosave.restored);
    jbuf_append(out, ",\"attached\":");
    jbuf_append_bool(out, app->autosave.attached);
    jbuf_append(out, ",\"mux\":");
    jbuf_append_bool(out, app->mux != NULL);
    jbuf_append(out, ",\"saves\":");
    jbuf_append_int(out, app->autosave.saves);
    jbuf_append(out, ",\"failures\":");
    jbuf_append_int(out, app->autosave.failures);
    jbuf_append(out, "}");

    /* IP-205 */
    jbuf_append(out, ",\"recording\":{\"active\":");
    jbuf_append_bool(out, app->recording.active);
    jbuf_append(out, ",\"pane_id\":");
    jbuf_append_int(out, app->recording.active ? app->recording.pane_id : 0);
    jbuf_append(out, ",\"path\":");
    jbuf_append_cstr(out, app->recording.path);
    jbuf_append(out, ",\"events\":");
    jbuf_append_int(out, (int64_t)app->recording.cast.events);
    jbuf_append(out, ",\"output_bytes\":");
    jbuf_append_int(out, (int64_t)app->recording.cast.output_bytes);
    jbuf_append(out, "}");

    /* IP-306 */
    jbuf_append(out, ",\"approvals\":");
    approvals_ui_state_json(app, out);

    /* IP-301 */
    a11y_app_state_json(app, out);

    /* IP-307 */
    policy_ui_state_json(app, out);
    /* IP-304 */
    ssh_ui_state_json(app, out);

    /* IP-303 */
    jbuf_append(out, ",\"plugins\":[");
    for (int i = 0; i < lua_engine_plugin_count(app->lua); i++) {
        LuaPluginInfo info;
        if (!lua_engine_plugin_info(app->lua, i, &info))
            continue;
        jbuf_append(out, i ? ",{\"name\":" : "{\"name\":");
        jbuf_append_cstr(out, info.name);
        jbuf_append(out, ",\"version\":");
        jbuf_append_cstr(out, info.version);
        jbuf_append(out, ",\"state\":");
        jbuf_append_cstr(out, info.state);
        jbuf_append(out, ",\"reason\":");
        jbuf_append_cstr(out, info.reason);
        jbuf_append(out, ",\"granted\":");
        jbuf_append_cstr(out, info.granted);
        jbuf_append(out, "}");
    }
    jbuf_append(out, "]");

    /* IP-203: newest first, as the inbox lists them. */
    jbuf_append(out, ",\"inbox\":{\"open\":");
    jbuf_append_bool(out, app->palette.open && app->palette_inbox);
    jbuf_append(out, ",\"unread\":");
    jbuf_append_int(out, inbox_unread(&app->inbox));
    jbuf_append(out, ",\"entries\":[");
    for (int i = app->inbox.count - 1; i >= 0; i--) {
        const InboxEntry *e = &app->inbox.entries[i];
        if (i != app->inbox.count - 1)
            jbuf_append(out, ",");
        jbuf_append(out, "{\"id\":");
        jbuf_append_int(out, e->id);
        jbuf_append(out, ",\"pane_id\":");
        jbuf_append_int(out, e->pane_id);
        jbuf_append(out, ",\"tab_id\":");
        jbuf_append_int(out, e->tab_id);
        jbuf_append(out, ",\"kind\":");
        jbuf_append_cstr(out, inbox_kind_name(e->kind));
        jbuf_append(out, ",\"title\":");
        jbuf_append_cstr(out, e->title);
        jbuf_append(out, ",\"body\":");
        jbuf_append_cstr(out, e->body);
        jbuf_append(out, ",\"read\":");
        jbuf_append_bool(out, e->read);
        jbuf_append(out, "}");
    }
    jbuf_append(out, "]}");

    jbuf_append(out, ",\"palette\":{\"open\":");
    jbuf_append_bool(out, p->open);
    jbuf_append(out, ",\"query\":");
    jbuf_append_cstr(out, p->query);
    jbuf_append(out, ",\"selected\":");
    jbuf_append_int(out, p->selected);
    jbuf_append(out, ",\"result_count\":");
    jbuf_append_int(out, p->open ? p->result_count : 0);
    jbuf_append(out, ",\"results\":[");
    for (int i = 0; p->open && i < p->result_count && i < 40; i++) {
        const PaletteEntry *e = &p->entries[p->results[i]];

        if (i)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"kind\":");
        jbuf_append_cstr(out, PALETTE_KIND_NAMES[e->kind]);
        jbuf_append(out, ",\"label\":");
        jbuf_append_cstr(out, e->label);
        jbuf_append(out, ",\"detail\":");
        jbuf_append_cstr(out, e->detail);
        jbuf_append(out, ",\"key\":");
        jbuf_append_cstr(out, e->key);
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"recent_keys\":[");
    for (int i = 0; i < p->mru_count; i++) {
        if (i)
            jbuf_append_ch(out, ',');
        jbuf_append_cstr(out, p->mru[i]);
    }
    jbuf_append(out, "]}");

    {
        const CopyModeState *cm = &app->copy_mode;
        static const char *const visual[] = { "none", "char", "line", "block" };
        GhosttyTerminalScrollbar bar = { 0 };
        Session *s = app_active_session(app);

        if (s)
            (void)term_scrollbar(&s->term, &bar);
        jbuf_append(out, ",\"copy_mode\":{\"active\":");
        jbuf_append_bool(out, cm->active);
        jbuf_append(out, ",\"x\":");
        jbuf_append_int(out, cm->cursor.x);
        jbuf_append(out, ",\"y\":");
        jbuf_append_int(out, (int64_t)cm->cursor.y);
        jbuf_append(out, ",\"viewport_top\":");
        jbuf_append_int(out, (int64_t)bar.offset);
        jbuf_append(out, ",\"screen_rows\":");
        jbuf_append_int(out, (int64_t)bar.total);
        jbuf_append(out, ",\"visual\":");
        jbuf_append_cstr(out, visual[cm->visual]);
        jbuf_append(out, "}");
    }
    {
        const HintState *h = &app->hints;
        static const char *const kinds[] = { "url", "path", "hash", "uuid", "ip" };

        jbuf_append(out, ",\"hints\":{\"active\":");
        jbuf_append_bool(out, h->active);
        jbuf_append(out, ",\"typed\":");
        jbuf_append_cstr(out, h->typed);
        jbuf_append(out, ",\"items\":[");
        for (int i = 0; h->active && i < h->count; i++) {
            if (i)
                jbuf_append_ch(out, ',');
            jbuf_append(out, "{\"label\":");
            jbuf_append_cstr(out, h->items[i].label);
            jbuf_append(out, ",\"kind\":");
            jbuf_append_cstr(out, kinds[h->items[i].kind]);
            jbuf_append(out, ",\"text\":");
            jbuf_append_cstr(out, h->items[i].text);
            jbuf_append(out, ",\"col\":");
            jbuf_append_int(out, h->items[i].x);
            jbuf_append(out, ",\"row\":");
            jbuf_append_int(out, h->items[i].y);
            jbuf_append_ch(out, '}');
        }
        jbuf_append(out, "]}");
    }
}

static void state_panes(App *app, JsonBuf *out)
{
    const Session *active = app_active_session_const(app);

    jbuf_append(out, "[");
    for (int i = 0; i < app->layout.pane_count; i++) {
        const Pane *pane = app->layout.panes[i];
        const Session *s = pane->session;
        const char *pwd;
        const char *attention;
        int top;

        if (!s)
            continue;
        if (out->len && out->data[out->len - 1] != '[')
            jbuf_append_ch(out, ',');
        pwd = term_pwd(&s->term);
        attention = attention_name(s->attention.reasons);
        top = program_status_top(&s->term.program_status);
        jbuf_append(out, "{\"id\":");
        jbuf_append_uint(out, pane->id);
        jbuf_append(out, ",\"tab_id\":");
        jbuf_append_uint(out, s->tab_id);
        jbuf_append(out, ",\"active\":");
        jbuf_append_bool(out, s == active);
        jbuf_append(out, ",\"visible\":");
        jbuf_append_bool(out, pane->visible);
        jbuf_append(out, ",\"x\":");
        jbuf_append_int(out, pane->x);
        jbuf_append(out, ",\"y\":");
        jbuf_append_int(out, pane->y);
        jbuf_append(out, ",\"w\":");
        jbuf_append_int(out, pane->w);
        jbuf_append(out, ",\"h\":");
        jbuf_append_int(out, pane->h);
        jbuf_append(out, ",\"title\":");
        jbuf_append_cstr(out, s->term.title);
        jbuf_append(out, ",\"cwd\":");
        jbuf_append_cstr(out, pwd ? pwd : "");
        jbuf_append(out, ",\"command_running\":");
        jbuf_append_bool(out, s->term.command_running);
        jbuf_append(out, ",\"attention\":");
        if (attention)
            jbuf_append_cstr(out, attention);
        else
            jbuf_append(out, "null");
        jbuf_append(out, ",\"program_status\":");
        if (top >= 0)
            jbuf_append_cstr(out, program_status_state_name(
                s->term.program_status.records[top].state));
        else
            jbuf_append(out, "null");
        jbuf_append(out, ",\"columns\":");
        jbuf_append_int(out, s->term.columns);
        jbuf_append(out, ",\"rows\":");
        jbuf_append_int(out, s->term.rows);
        jbuf_append(out, ",\"viewport_at_bottom\":");
        jbuf_append_bool(out, term_viewport_at_bottom((Term *)&s->term));
        jbuf_append(out, ",\"blocks\":");
        state_blocks(app, (Session *)s, out);
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "]");
}

static void state_json(App *app, JsonBuf *out)
{
    AppPendingAttention pending[LAYOUT_MAX_PANES];
    int pending_count = app_pending_attention(app, pending, LAYOUT_MAX_PANES);
    const Session *active = app_active_session_const(app);
    char *clipboard = SDL_GetClipboardText();
    ToastKind kind;
    const char *message;
    bool first = true;

    jbuf_append(out, "{\"window_focused\":");
    jbuf_append_bool(out, app_window_focused(app));
    jbuf_append(out, ",\"tab_index\":");
    jbuf_append_int(out, app_tab_index(app) + 1);
    jbuf_append(out, ",\"tab_count\":");
    jbuf_append_int(out, app_tab_count(app));
    jbuf_append(out, ",\"active_pane\":");
    {
        Tab *tab = layout_active_tab(&app->layout);
        jbuf_append_uint(out, tab ? tab->active_pane_id : 0u);
    }
    jbuf_append(out, ",\"columns\":");
    jbuf_append_int(out, app->columns);
    jbuf_append(out, ",\"rows\":");
    jbuf_append_int(out, app->rows);
    jbuf_append(out, ",\"search_open\":");
    jbuf_append_bool(out, active && active->search.open);
    jbuf_append(out, ",\"language\":");          /* IP-302 */
    jbuf_append_cstr(out, i18n_language());
    jbuf_append(out, ",\"panes\":");
    state_panes(app, out);

    jbuf_append(out, ",\"pending_attention\":[");
    for (int i = 0; i < pending_count; i++) {
        if (i)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"pane\":");
        jbuf_append_uint(out, pending[i].pane_id);
        jbuf_append(out, ",\"reason\":");
        jbuf_append_cstr(out, attention_name(pending[i].reason)
                              ? attention_name(pending[i].reason) : "blocked");
        jbuf_append(out, ",\"seen\":");
        jbuf_append_bool(out, pending[i].reason == 0);
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"notifications\":[");
    for (uint32_t back = 0; back < APP_NOTIFICATIONS; back++) {
        uint32_t tag = app->notification_tag - back;
        const AppNotification *n = &app->notifications[tag % APP_NOTIFICATIONS];

        if (tag == 0 || n->tag != tag)
            break;
        if (!first)
            jbuf_append_ch(out, ',');
        first = false;
        jbuf_append(out, "{\"tag\":");
        jbuf_append_uint(out, n->tag);
        jbuf_append(out, ",\"pane\":");
        jbuf_append_uint(out, n->pane_id);
        jbuf_append(out, ",\"title\":");
        jbuf_append_cstr(out, n->title);
        jbuf_append(out, ",\"body\":");
        jbuf_append_cstr(out, n->body);
        jbuf_append(out, ",\"clicked\":");
        jbuf_append_bool(out, n->clicked);
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"toasts\":[");
    for (int i = 0; toast_history(i, &kind, &message); i++) {
        if (i)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"kind\":");
        jbuf_append_cstr(out, kind == TOAST_ERROR ? "error"
                            : kind == TOAST_WARNING ? "warning" : "info");
        jbuf_append(out, ",\"text\":");
        jbuf_append_cstr(out, message);
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"clipboard\":");
    jbuf_append_cstr(out, clipboard ? clipboard : "");
    SDL_free(clipboard);
    state_overlays(app, out);
    jbuf_append_ch(out, '}');
}

bool automation_execute(App *app, const char *method, const char *params,
                        size_t plen, JsonBuf *out, char *error, size_t cap)
{
    Session *s = app_active_session(app);

    if (strcmp(method, "automation_state") == 0) {
        state_json(app, out);
        return true;
    }
    if (strcmp(method, "automation_keys") == 0) {
        const char *keys = nullptr;
        size_t keys_len = 0;
        KeysCtx ctx = { app, error, cap, 0 };

        if (!json_find_field(params, plen, "keys", &keys, &keys_len) ||
            !json_array_each(keys, keys_len, keys_each, &ctx)) {
            if (error && !error[0])
                set_err(error, cap, "keys must be an array of strings");
            return false;
        }
        jbuf_append(out, "{\"sent\":");
        jbuf_append_int(out, ctx.count);
        jbuf_append_ch(out, '}');
        return true;
    }
    if (strcmp(method, "automation_mouse") == 0) {
        if (!do_mouse(app, params, plen, error, cap))
            return false;
        jbuf_append(out, "{}");
        return true;
    }
    if (strcmp(method, "automation_action") == 0) {
        char name[64] = "";
        KeyAction action;

        if (!json_get_string(params, plen, "name", name, sizeof name, nullptr) ||
            !keys_parse_action(name, &action) || action == KEY_ACTION_NONE) {
            set_err(error, cap, "unknown action");
            return false;
        }
        jbuf_append(out, "{\"handled\":");
        jbuf_append_bool(out, input_run_action(app, action, KEY_LUA_REF_NONE, false));
        jbuf_append_ch(out, '}');
        app->needs_redraw = true;
        return true;
    }
    if (strcmp(method, "automation_focus") == 0) {
        bool focused = false;
        int8_t before = app->focus_override;

        if (json_get_bool(params, plen, "focused", &focused))
            app->focus_override = focused ? 1 : 0;
        else
            app->focus_override = -1;
        if (app->focus_override != before)
            input_handle_focus(app, app_window_focused(app));
        wake_pty();
        app->needs_redraw = true;
        jbuf_append(out, "{\"focused\":");
        jbuf_append_bool(out, app_window_focused(app));
        jbuf_append_ch(out, '}');
        return true;
    }
    if (strcmp(method, "automation_feed") == 0) {
        const char *v = nullptr;
        size_t vlen = 0, n = 0;
        int64_t pane_id = 0;
        char *text;

        if (json_get_int64(params, plen, "pane", &pane_id) && pane_id > 0) {
            Pane *pane = layout_find_pane(&app->layout, (uint32_t)pane_id);
            s = pane ? pane->session : nullptr;
        }
        if (!s || !json_find_field(params, plen, "text", &v, &vlen)) {
            set_err(error, cap, "missing text");
            return false;
        }
        text = (char *)malloc(vlen + 1);
        if (!text || !json_decode_string(v, vlen, text, vlen + 1, &n)) {
            free(text);
            set_err(error, cap, "invalid text");
            return false;
        }
        term_write(&s->term, text, n);
        free(text);
        wake_pty();
        app->needs_redraw = true;
        jbuf_append(out, "{\"bytes\":");
        jbuf_append_uint(out, n);
        jbuf_append_ch(out, '}');
        return true;
    }
    if (strcmp(method, "automation_screenshot") == 0) {
        if (!json_get_string(params, plen, "path", app->screenshot_path,
                             sizeof app->screenshot_path, nullptr) ||
            !app->screenshot_path[0]) {
            app->screenshot_path[0] = '\0';
            set_err(error, cap, "missing path");
            return false;
        }
        app->needs_redraw = true;
        jbuf_append(out, "{\"queued\":true}");
        return true;
    }
    if (strcmp(method, "automation_click_notification") == 0) {
        int64_t index = 0;
        uint32_t tag;

        (void)json_get_int64(params, plen, "index", &index);
        if (index < 0 || index >= APP_NOTIFICATIONS) {
            set_err(error, cap, "index out of range");
            return false;
        }
        tag = app->notification_tag - (uint32_t)index;
        jbuf_append(out, "{\"focused_pane\":");
        jbuf_append_bool(out, app_handle_notification_click(app, tag));
        jbuf_append_ch(out, '}');
        return true;
    }
    if (strcmp(method, "automation_dialog") == 0) {
        /* IP-205: the next message box answer (a button label) and the
         * next save dialog's path, instead of native dialogs. */
        (void)json_get_string(params, plen, "answer", app->automation_answer,
                              sizeof app->automation_answer, nullptr);
        (void)json_get_string(params, plen, "save_path", app->automation_save_path,
                              sizeof app->automation_save_path, nullptr);
        jbuf_append(out, "{}");
        return true;
    }
    if (strcmp(method, "automation_project_answer") == 0) {
        static const char *const names[] = { "", "trust", "children", "not_now", "never" };
        char answer[32] = "";

        (void)json_get_string(params, plen, "answer", answer, sizeof answer, nullptr);
        for (int i = 1; i < (int)SDL_arraysize(names); i++)
            if (strcmp(answer, names[i]) == 0)
                app->project.next_answer = (ProjectAnswer)i;
        if (app->project.next_answer == PROJECT_ANSWER_NONE) {
            set_err(error, cap, "answer must be trust, children, not_now or never");
            return false;
        }
        jbuf_append(out, "{}");
        return true;
    }
    set_err(error, cap, "unknown automation method");
    return false;
}
