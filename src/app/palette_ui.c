/*
 * termica - command palette overlay (IP-103). See palette_ui.h.
 *
 * Strict C23.
 */
#include "palette_ui.h"
#include "policy_ui.h"
#include "ssh_ui.h"
#include "i18n.h"

#include "approvals_ui.h"
#include "i18n.h"
#include "chrome.h"
#include "input.h"
#include "i18n.h"
#include "keys.h"
#include "tab_style.h"
#include "i18n.h"
#include <ctype.h>
#include "lua_engine.h"
#include "i18n.h"
#include "theme.h"
#include "toast.h"
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

typedef struct ShellChoice {
    const char *exe;
    const char *label;
} ShellChoice;

static const ShellChoice SHELLS[] = {
#ifdef _WIN32
    { "pwsh.exe",       N_("New tab: PowerShell 7") },
    { "powershell.exe", N_("New tab: Windows PowerShell") },
    { "cmd.exe",        N_("New tab: Command Prompt") },
#else
    { "bash", N_("New tab: bash") },
    { "zsh",  N_("New tab: zsh") },
    { "fish", N_("New tab: fish") },
#endif
};

bool palette_ui_find_executable(const char *name, char *out, size_t cap)
{
#ifdef _WIN32
    DWORD n = SearchPathA(NULL, name, NULL, (DWORD)cap, out, NULL);
    return n > 0 && n < cap;
#else
    const char *path = getenv("PATH");
    char candidate[1024];

    while (path && *path) {
        const char *end = strchr(path, ':');
        size_t len = end ? (size_t)(end - path) : strlen(path);

        if (len && len + strlen(name) + 2 < sizeof candidate) {
            snprintf(candidate, sizeof candidate, "%.*s/%s", (int)len, path, name);
            if (access(candidate, X_OK) == 0) {
                snprintf(out, cap, "%s", candidate);
                return true;
            }
        }
        path = end ? end + 1 : nullptr;
    }
    return false;
#endif
}

void palette_ui_note_directory(App *app, const char *path)
{
    int found = -1;

    if (!path || !path[0] || strlen(path) >= sizeof app->recent_dirs[0])
        return;
    for (int i = 0; i < app->recent_dir_count; i++)
        if (strcmp(app->recent_dirs[i], path) == 0) {
            found = i;
            break;
        }
    if (found < 0)
        found = app->recent_dir_count < 20 ? app->recent_dir_count++ : 19;
    memmove(app->recent_dirs[1], app->recent_dirs[0],
            (size_t)found * sizeof app->recent_dirs[0]);
    snprintf(app->recent_dirs[0], sizeof app->recent_dirs[0], "%s", path);
}

static void add_actions(App *app, Palette *p)
{
    char chord[64], key[96];

    for (int i = 0; i < keys_action_count(); i++) {
        KeyAction action = keys_action_at(i);
        const char *label = keys_action_label(action);

        if (label && label[0])
            label = TR(label);   /* IP-302: action labels are catalog entries */

        if (action == KEY_ACTION_COMMAND_PALETTE || action == KEY_ACTION_LUA_CALLBACK ||
            !label || !label[0])
            continue;
        if (!keys_chord_for_action(&app->settings.keys, action, chord, sizeof chord))
            chord[0] = '\0';
        snprintf(key, sizeof key, "action:%s", keys_action_name(action));
        palette_add(p, PALETTE_ACTION, (int64_t)action, label, chord, key);
    }
}

static void add_lua(App *app, Palette *p)
{
    char label[PALETTE_LABEL_MAX], detail[PALETTE_DETAIL_MAX], key[PALETTE_KEY_MAX];
    int count = lua_engine_palette_count(app->lua);

    for (int i = 0; i < count; i++) {
        if (!lua_engine_palette_item(app->lua, i, label, sizeof label, detail,
                                     sizeof detail))
            continue;
        snprintf(key, sizeof key, "lua:%s", label);
        palette_add(p, PALETTE_LUA, i, label, detail, key);
    }
}

static void add_themes(Palette *p)
{
    ThemeMeta *themes = (ThemeMeta *)malloc(THEME_MAX_LIST * sizeof *themes);
    char label[PALETTE_LABEL_MAX], key[PALETTE_KEY_MAX];
    int count;

    if (!themes)
        return;
    count = theme_list(themes, THEME_MAX_LIST);
    for (int i = 0; i < count; i++) {
        snprintf(label, sizeof label, TR("Theme: %s"), themes[i].name[0] ? themes[i].name
                                                                    : themes[i].id);
        snprintf(key, sizeof key, "theme:%s", themes[i].id);
        palette_add(p, PALETTE_THEME, 0, label, themes[i].variant[0] ? themes[i].variant
                                                                      : TR("theme"), key);
    }
    free(themes);
}

static void add_shells(Palette *p)
{
    char path[1024], key[64];

    for (size_t i = 0; i < sizeof SHELLS / sizeof SHELLS[0]; i++) {
        if (!palette_ui_find_executable(SHELLS[i].exe, path, sizeof path))
            continue;
        snprintf(key, sizeof key, "shell:%s", SHELLS[i].exe);
        palette_add(p, PALETTE_SHELL, (int64_t)i, TR(SHELLS[i].label), SHELLS[i].exe, key);
    }
}

static void add_tabs_and_workspaces(App *app, Palette *p)
{
    char label[PALETTE_LABEL_MAX], key[64];
    int count = app_tab_count(app);
    Layout *layout = &app->layout;

    Workspace *ws = layout_active_workspace(layout);

    for (int i = 0; ws && i < count && i < ws->tab_count; i++) {
        Session *s = app_tab_session(app, i);
        char title[96];
        const char *cwd;

        if (!s)
            continue;
        chrome_tab_title(app, i, title, sizeof title);
        snprintf(label, sizeof label, TR("Tab %d: %s"), i + 1, title);
        snprintf(key, sizeof key, "tab:%u", (unsigned)ws->tabs[i]->id);
        cwd = term_pwd(&s->term);
        palette_add(p, PALETTE_TAB, (int64_t)ws->tabs[i]->id, label, cwd ? cwd : "", key);
    }
    if (layout->workspace_count > 1) {
        for (int i = 0; i < layout->workspace_count; i++) {
            const Workspace *ws = layout->workspaces[i];

            snprintf(label, sizeof label, TR("Workspace: %s"),
                     ws && ws->name[0] ? ws->name : TR("unnamed"));
            snprintf(key, sizeof key, "workspace:%d", i);
            palette_add(p, PALETTE_WORKSPACE, i, label,
                        i == layout->active_workspace ? TR("current") : "", key);
        }
    }
}

/* IP-202: tab colours and icons for the active tab, and saved layouts. */
static void add_tab_style_and_layouts(App *app, Palette *p)
{
    char label[PALETTE_LABEL_MAX], key[PALETTE_KEY_MAX];
    const LayoutPresets *presets;

    if (app->mux && !app->mux_controller)
        return;
    for (int i = 0; i <= TAB_COLOR_COUNT; i++) {
        const char *name = tab_color_name(i);

        snprintf(label, sizeof label, TR("Tab colour: %s"), TR(tab_color_label(i)));
        snprintf(key, sizeof key, "tab-color:%s", name);
        palette_add(p, PALETTE_TAB_COLOR, i, label, "", key);
    }
    for (int i = 0; i <= tab_icon_count(); i++) {
        snprintf(label, sizeof label, TR("Tab icon: %s"), i ? tab_icon_name(i - 1) : TR("none"));
        snprintf(key, sizeof key, "tab-icon:%s", i ? tab_icon_name(i - 1) : "none");
        palette_add(p, PALETTE_TAB_ICON, i, label, i ? tab_icon_glyph(i - 1) : "", key);
    }
    presets = tab_ui_presets(app);
    for (int i = 0; presets && i < presets->count; i++) {
        snprintf(label, sizeof label, TR("Layout: %s"), presets->items[i].name);
        snprintf(key, sizeof key, "layout:%s", presets->items[i].name);
        palette_add(p, PALETTE_LAYOUT, presets->items[i].panes, label, TR("saved layout"), key);
        snprintf(label, sizeof label, TR("Delete layout: %s"), presets->items[i].name);
        snprintf(key, sizeof key, "layout-delete:%s", presets->items[i].name);
        palette_add(p, PALETTE_LAYOUT_DELETE, i, label, "", key);
    }
}

static void add_directories(App *app, Palette *p)
{
    char key[PALETTE_KEY_MAX];

    /* Folders the panes are in now count as recent too. */
    for (int i = 0; i < app->layout.pane_count; i++) {
        const Pane *pane = app->layout.panes[i];
        const char *cwd = pane && pane->session ? term_pwd(&pane->session->term) : nullptr;

        if (cwd && cwd[0]) {
            bool known = false;

            for (int j = 0; j < app->recent_dir_count; j++)
                known = known || strcmp(app->recent_dirs[j], cwd) == 0;
            if (!known && app->recent_dir_count < 20)
                snprintf(app->recent_dirs[app->recent_dir_count++],
                         sizeof app->recent_dirs[0], "%s", cwd);
        }
    }
    for (int i = 0; i < app->recent_dir_count; i++) {
        snprintf(key, sizeof key, "dir:%s", app->recent_dirs[i]);
        palette_add(p, PALETTE_DIRECTORY, i, app->recent_dirs[i], TR("new tab here"), key);
    }
}

void palette_ui_open(App *app, const char *query)
{
    Palette *p = &app->palette;
    Session *s = app_active_session(app);

    palette_clear(p);
    add_actions(app, p);
    add_lua(app, p);
    add_shells(p);
    add_tabs_and_workspaces(app, p);
    add_directories(app, p);
    add_tab_style_and_layouts(app, p);
    add_themes(p);
    app->palette_prompt = 0;
    app->palette_inbox = false;
    app->palette_approvals = false;
    app->palette_ledger = false;
    app->palette_policy = false;
    app->palette_ssh = false;
    p->keep_order = false;
    if (s) {
        s->search.open = false;
        session_clear_composing(s);
    }
    p->open = true;
    palette_set_query(p, query ? query : "");
    app->needs_redraw = true;
}

void palette_ui_close(App *app)
{
    app->palette.open = false;
    app->palette_prompt = 0;
    app->palette_inbox = false;
    app->palette_approvals = false;
    app->palette_ledger = false;
    app->palette_policy = false;
    app->palette_ssh = false;
    app->palette.keep_order = false;
    app->tab_ui.prompt_save = false;
    app->needs_redraw = true;
}

static char prompt_hint[128];

void palette_ui_prompt(App *app, const char *hint)
{
    Session *s = app_active_session(app);

    palette_clear(&app->palette);
    snprintf(prompt_hint, sizeof prompt_hint, "%s", hint ? hint : "");
    if (s) {
        s->search.open = false;
        session_clear_composing(s);
    }
    app->palette.open = true;
    palette_set_query(&app->palette, "");
    app->palette_prompt = 1;
    app->needs_redraw = true;
}

static void run_entry(App *app, const PaletteEntry *chosen)
{
    PaletteEntry entry = *chosen;   /* the list is rebuilt below */
    char error[256] = "";

    if (entry.kind != PALETTE_NOTIFICATION && entry.kind != PALETTE_APPROVAL &&
        entry.kind != PALETTE_LEDGER && entry.kind != PALETTE_POLICY)
        palette_touch(&app->palette, entry.key);
    palette_ui_close(app);
    switch (entry.kind) {
    case PALETTE_ACTION:
        input_run_action(app, (KeyAction)entry.value, -2 /* LUA_NOREF */, false);
        break;
    case PALETTE_LUA:
        if (!lua_engine_palette_run(app->lua, app, (int)entry.value, error, sizeof error))
            toast_show(TOAST_ERROR, error[0] ? error : TR("The palette command failed"));
        break;
    case PALETTE_THEME:
        if (!app_apply_theme(app, entry.key + strlen("theme:"), error, sizeof error))
            toast_show(TOAST_ERROR, error[0] ? error : TR("Could not apply the theme"));
        break;
    case PALETTE_SHELL: {
        char path[1024];
        const char *argv[2] = { path, nullptr };
        SessionSpawnOptions opts = { .command = argv, .command_argc = 1 };

        if (palette_ui_find_executable(SHELLS[entry.value].exe, path, sizeof path))
            app_new_tab_ex(app, &opts, true, nullptr);
        break;
    }
    case PALETTE_TAB:
        app_focus_tab_id(app, (uint64_t)entry.value);
        break;
    case PALETTE_WORKSPACE:
        app_switch_workspace(app, (int)entry.value);
        break;
    case PALETTE_DIRECTORY: {
        SessionSpawnOptions opts = { .cwd = entry.key + strlen("dir:") };

        app_new_tab_ex(app, &opts, true, nullptr);
        break;
    }
    case PALETTE_TAB_COLOR: {
        Tab *tab = layout_active_tab(&app->layout);

        if (tab)
            tab_ui_set_color(app, tab->id, (int)entry.value);
        break;
    }
    case PALETTE_TAB_ICON: {
        Tab *tab = layout_active_tab(&app->layout);

        if (tab)
            tab_ui_set_icon(app, tab->id, entry.value > 0 ? tab_icon_glyph((int)entry.value - 1) : "");
        break;
    }
    case PALETTE_LAYOUT:
        tab_ui_apply_preset_name(app, entry.key + strlen("layout:"));
        break;
    case PALETTE_LAYOUT_DELETE:
        tab_ui_delete_preset(app, entry.key + strlen("layout-delete:"));
        break;
    case PALETTE_NOTIFICATION:
        (void)inbox_ui_jump(app, (uint32_t)entry.value);
        break;
    case PALETTE_APPROVAL:
        approvals_ui_queue_pick(app, entry.value);
        break;
    case PALETTE_LEDGER:
        approvals_ui_ledger_pick(app, entry.key);
        break;
    case PALETTE_POLICY:
        policy_ui_pick(app, entry.key);
        break;
    case PALETTE_SSH_HOST:
        ssh_ui_pick(app, entry.key, false);
        break;
    default:
        break;
    }
    app->needs_redraw = true;
}

void palette_ui_text(App *app, const char *text)
{
    char filtered[PALETTE_QUERY_MAX];
    size_t n = 0;

    if (!text)
        return;
    for (size_t i = 0; text[i] && n + 1 < sizeof filtered; i++)
        if (text[i] != '\r' && text[i] != '\n')
            filtered[n++] = text[i];
    filtered[n] = '\0';
    palette_insert(&app->palette, filtered);
    approvals_ui_ledger_query(app);   /* IP-306: the ledger filters itself */
    app->needs_redraw = true;
}

bool palette_ui_key(App *app, const SDL_KeyboardEvent *event)
{
    Palette *p = &app->palette;
    bool ctrl = (event->mod & SDL_KMOD_CTRL) != 0;
    size_t length_before = p->length;

    switch (event->key) {
    case SDLK_ESCAPE:
        palette_ui_close(app);
        break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: {
        const PaletteEntry *e = palette_selected(p);

        if (app->palette_prompt) {
            char text[PALETTE_QUERY_MAX];

            snprintf(text, sizeof text, "%s", p->query);
            app->palette.open = false;
            app->palette_prompt = 0;
            app->needs_redraw = true;
            tab_ui_prompt_done(app, text);
            return true;
        }
        if (e && ctrl && e->kind == PALETTE_SSH_HOST) {     /* IP-304: attach its mux */
            char key[PALETTE_KEY_MAX];
            snprintf(key, sizeof key, "%s", e->key);
            palette_ui_close(app);
            ssh_ui_pick(app, key, true);
            return true;
        }
        if (e)
            run_entry(app, e);
        break;
    }
    case SDLK_UP:       palette_move(p, -1); break;
    case SDLK_DOWN:     palette_move(p, 1); break;
    case SDLK_PAGEUP:   palette_move(p, -PALETTE_VISIBLE); break;
    case SDLK_PAGEDOWN: palette_move(p, PALETTE_VISIBLE); break;
    case SDLK_HOME:     if (ctrl) palette_move(p, -p->result_count); break;
    case SDLK_END:      if (ctrl) palette_move(p, p->result_count); break;
    case SDLK_BACKSPACE:
        if (ctrl)
            palette_set_query(p, "");
        else
            palette_backspace(p);
        break;
    case SDLK_DELETE:
        /* IP-203: Delete dismisses an inbox entry; Ctrl+Delete clears all. */
        if (app->palette_inbox && ctrl)
            inbox_ui_clear(app);
        else if (app->palette_inbox && palette_selected(p))
            inbox_ui_dismiss(app, (uint32_t)palette_selected(p)->value);
        break;
    case SDLK_R:
        if (app->palette_inbox && ctrl)
            inbox_ui_mark_all_read(app);
        break;
    case SDLK_I:
        /* The inbox chord (Ctrl+Shift+I) closes it again. */
        if (app->palette_inbox && ctrl && (event->mod & SDL_KMOD_SHIFT))
            palette_ui_close(app);
        break;
    case SDLK_J:
        /* IP-306: so does the approval queue's (Ctrl+Shift+J). */
        if (app->palette_approvals && ctrl && (event->mod & SDL_KMOD_SHIFT))
            palette_ui_close(app);
        break;
    case SDLK_G:
        /* IP-306: Ctrl+G goes to a ledger entry's tab. */
        if (app->palette_ledger && ctrl && palette_selected(p)) {
            char key[PALETTE_KEY_MAX];
            snprintf(key, sizeof key, "%s", palette_selected(p)->key);
            approvals_ui_ledger_goto(app, key);
        }
        break;
    case SDLK_S:
        /* IP-306: Ctrl+S exports what the ledger search shows. */
        if (app->palette_ledger && ctrl)
            approvals_ui_export_ledger(app);
        break;
    case SDLK_N: if (ctrl) palette_move(p, 1); break;
    case SDLK_P:
        /* Ctrl+P moves up; the palette chord itself (Ctrl+Shift+P) closes. */
        if (ctrl && (event->mod & SDL_KMOD_SHIFT))
            palette_ui_close(app);
        else if (ctrl)
            palette_move(p, -1);
        break;
    default:
        break;
    }
    if (app->palette.open && p->length != length_before)
        approvals_ui_ledger_query(app);
    app->needs_redraw = true;
    return true;
}

/* Overlay geometry: centred near the top of the grid. */
typedef struct PaletteGeometry {
    SDL_FRect box;
    float     pad;
    float     row_h;
    float     list_y;
    int       rows;
} PaletteGeometry;

static PaletteGeometry palette_geometry(const App *app)
{
    PaletteGeometry g;
    float cw = (float)app->glyphs.cell_width;
    float grid_w = (float)(app->columns * app->glyphs.cell_width);
    float grid_h = (float)(app->rows * app->glyphs.cell_height);
    float max_w = 80.0f * cw;
    int fit;

    g.pad = 6.0f * app->display_scale;
    g.row_h = (float)app->glyphs.cell_height + 4.0f * app->display_scale;
    g.box.w = grid_w - 4.0f * cw < max_w ? grid_w - 4.0f * cw : max_w;
    if (g.box.w < 20.0f * cw)
        g.box.w = grid_w;
    g.box.x = (float)app->grid_left + (grid_w - g.box.w) / 2.0f;
    g.box.y = (float)app->grid_top + (float)app->glyphs.cell_height;
    fit = (int)((grid_h - 2.0f * (float)app->glyphs.cell_height - g.row_h - 3.0f * g.pad) /
                g.row_h);
    g.rows = app->palette.result_count < PALETTE_VISIBLE ? app->palette.result_count
                                                         : PALETTE_VISIBLE;
    if (g.rows > fit)
        g.rows = fit > 0 ? fit : 0;
    if (g.rows < 1)
        g.rows = 1;    /* room for "No matches" */
    g.list_y = g.box.y + g.pad + g.row_h + g.pad;
    g.box.h = (g.list_y - g.box.y) + (float)g.rows * g.row_h + g.pad;
    return g;
}

bool palette_ui_mouse_down(App *app, float x, float y)
{
    PaletteGeometry g;
    int row;

    if (!app->palette.open)
        return false;
    g = palette_geometry(app);
    if (x < g.box.x || x >= g.box.x + g.box.w || y < g.box.y || y >= g.box.y + g.box.h) {
        palette_ui_close(app);
        return true;
    }
    if (y >= g.list_y) {
        row = (int)((y - g.list_y) / g.row_h) + app->palette.scroll;
        if (row >= 0 && row < app->palette.result_count) {
            app->palette.selected = row;
            run_entry(app, palette_selected(&app->palette));
        }
    }
    return true;
}

static float draw_text(App *app, const char *text, size_t length, float x, float y,
                       SDL_Color color, const uint16_t *bold, int bold_count,
                       SDL_Color bold_color)
{
    const char *p = text;
    const char *end = text + length;
    int next = 0;

    while (p < end && *p) {
        char utf8[8];
        char *finish;
        size_t offset = (size_t)(p - text);
        Uint32 cp = SDL_StepUTF8(&p, NULL);
        bool hit = false;

        if (!cp)
            break;
        while (next < bold_count && bold[next] < offset)
            next++;
        hit = next < bold_count && bold[next] == offset;
        finish = SDL_UCS4ToUTF8(cp, utf8);
        glyphs_draw_text(&app->glyphs, utf8, (size_t)(finish - utf8), x, y, hit, false,
                         hit ? bold_color : color);
        x += (float)app->glyphs.cell_width;
    }
    return x;
}

static int text_columns(const char *text)
{
    const char *p = text;
    int n = 0;

    while (*p && SDL_StepUTF8(&p, NULL))
        n++;
    return n;
}

void palette_ui_draw(App *app)
{
    Palette *p = &app->palette;
    PaletteGeometry g;
    SDL_Rect clip, area;
    bool light = ((int)app->settings.colors.background.r +
                  (int)app->settings.colors.background.g +
                  (int)app->settings.colors.background.b) > 384;
    SDL_Color bg = light ? (SDL_Color){ 246, 248, 251, 250 } : (SDL_Color){ 28, 32, 40, 250 };
    SDL_Color field = light ? (SDL_Color){ 230, 234, 240, 255 } : (SDL_Color){ 44, 50, 61, 255 };
    SDL_Color sel = light ? (SDL_Color){ 205, 222, 240, 255 } : (SDL_Color){ 52, 78, 104, 255 };
    SDL_Color fg = light ? (SDL_Color){ 24, 30, 38, 255 } : (SDL_Color){ 230, 235, 242, 255 };
    SDL_Color dim = light ? (SDL_Color){ 100, 108, 120, 255 } : (SDL_Color){ 140, 150, 165, 255 };
    SDL_Color accent = light ? (SDL_Color){ 24, 116, 178, 255 } : (SDL_Color){ 136, 192, 208, 255 };
    float cw = (float)app->glyphs.cell_width;
    float x, y, caret_x;
    const char *pattern;

    if (!p->open)
        return;
    g = palette_geometry(app);
    chrome_fill_rect(app->renderer, g.box.x - 1.0f, g.box.y - 1.0f, g.box.w + 2.0f,
                     g.box.h + 2.0f, accent);
    chrome_fill_rect(app->renderer, g.box.x, g.box.y, g.box.w, g.box.h, bg);
    chrome_fill_rect(app->renderer, g.box.x + g.pad, g.box.y + g.pad,
                     g.box.w - 2.0f * g.pad, g.row_h, field);

    clip.x = (int)(g.box.x + g.pad + cw / 2.0f);
    clip.y = (int)(g.box.y + g.pad);
    clip.w = (int)(g.box.w - 2.0f * g.pad - cw);
    clip.h = (int)g.row_h;
    SDL_SetRenderClipRect(app->renderer, &clip);
    y = g.box.y + g.pad + 2.0f * app->display_scale;
    x = (float)clip.x;
    if (!p->length && app->palette_prompt)
        draw_text(app, prompt_hint, strlen(prompt_hint), x + cw, y, dim, nullptr, 0, dim);
    else if (!p->length && app->palette_inbox) {
        char hint[160];
        int unread = inbox_unread(&app->inbox);
        int n = snprintf(hint, sizeof hint,
                         TR("%d unread  Enter go to  Del dismiss  Ctrl+R all read"),
                         unread);
        draw_text(app, hint, (size_t)SDL_clamp(n, 0, (int)sizeof hint - 1), x + cw, y, dim,
                  nullptr, 0, dim);
    }
    else if (!p->length && app->palette_approvals) {
        const char *hint = TR("Enter open the request or go to the pane  Esc close");
        draw_text(app, hint, strlen(hint), x + cw, y, dim, nullptr, 0, dim);
    }
    else if (!p->length && app->palette_ledger) {
        const char *hint =
            TR("agent: state: risk: tab: cwd:  Enter view  Ctrl+G go to tab  Ctrl+S export");
        draw_text(app, hint, strlen(hint), x + cw, y, dim, nullptr, 0, dim);
    }
    else if (!p->length) {
        const char *hint = TR("Type a command  > actions  # themes  @ tabs  / folders");
        draw_text(app, hint, strlen(hint), x + cw, y, dim, nullptr, 0, dim);
    }
    x = draw_text(app, p->query, p->cursor, x, y, fg, nullptr, 0, fg);
    caret_x = x;
    draw_text(app, p->query + p->cursor, p->length - p->cursor, x, y, fg, nullptr, 0, fg);
    chrome_fill_rect(app->renderer, caret_x, y, 1.0f, (float)app->glyphs.cell_height, accent);
    SDL_SetRenderClipRect(app->renderer, NULL);

    area.x = (int)(caret_x / app->display_scale);
    area.y = (int)(y / app->display_scale);
    area.w = (int)(cw / app->display_scale);
    area.h = (int)(app->glyphs.cell_height / app->display_scale);
    SDL_SetTextInputArea(app->window, &area, 0);

    palette_prefix_kinds(p->query, &pattern);
    clip.y = (int)g.list_y;
    clip.h = (int)((float)g.rows * g.row_h);
    SDL_SetRenderClipRect(app->renderer, &clip);
    {
        const char *empty = app->palette_prompt ? TR("Enter: save   Escape: cancel")
            : p->result_count ? nullptr
            : app->palette_inbox && !p->length ? TR("No notifications")
            : app->palette_approvals && !p->length ? TR("Nothing is waiting for approval")
            : app->palette_ledger && !p->length ? TR("No agent runs recorded yet")
            : TR("No matches");
        if (empty)
            draw_text(app, empty, strlen(empty), (float)clip.x,
                      g.list_y + 2.0f * app->display_scale, dim, nullptr, 0, dim);
    }
    for (int row = 0; row < g.rows && p->scroll + row < p->result_count; row++) {
        int index = p->scroll + row;
        const PaletteEntry *e = &p->entries[p->results[index]];
        uint16_t hits[PALETTE_MATCH_MAX];
        int hit_count = 0;
        float ry = g.list_y + (float)row * g.row_h;
        int detail_cols = text_columns(e->detail);
        float detail_x = g.box.x + g.box.w - g.pad - cw / 2.0f - (float)detail_cols * cw;

        if (index == p->selected)
            chrome_fill_rect(app->renderer, g.box.x + g.pad, ry, g.box.w - 2.0f * g.pad,
                             g.row_h, sel);
        if (pattern[0])
            palette_score(pattern, e->label, hits, PALETTE_MATCH_MAX, &hit_count);
        ry += 2.0f * app->display_scale;
        draw_text(app, e->label, strlen(e->label), (float)clip.x, ry, fg, hits, hit_count,
                  accent);
        if (e->detail[0] && detail_x > (float)clip.x + (float)(text_columns(e->label) + 2) * cw)
            draw_text(app, e->detail, strlen(e->detail), detail_x, ry, dim, nullptr, 0, dim);
    }
    SDL_SetRenderClipRect(app->renderer, NULL);
}
