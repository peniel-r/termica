/* termica - accessibility in the app (IP-301). See a11y_app.h. */
#include "a11y_app.h"

#include "app.h"
#include "approvals_ui.h"
#include "config_watch.h"
#include "i18n.h"
#include "json.h"
#include "settings.h"
#include "toast.h"
#include "ui_settings.h"
#include "uia.h"

#include <SDL3/SDL.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How often the screen is read for the bridge, and how long after a key
 * the caret row counts as being typed on. */
constexpr uint64_t A11Y_UPDATE_MS = 120;
constexpr uint64_t A11Y_TYPING_MS = 1500;
constexpr int A11Y_MAX_LINES = 12;

static atomic_uint toast_announcements;

static void on_toast(ToastKind kind, const char *message)
{
    (void)kind;
    uia_announce(message, "toast", false);
    atomic_fetch_add(&toast_announcements, 1);
}

static void read_system(App *app)
{
    app->a11y.system_contrast = uia_system_high_contrast(&app->a11y.system_colors);
    app->a11y.system_motion = uia_system_reduced_motion();
}

void a11y_app_init(App *app)
{
    void *hwnd = nullptr;

#ifdef _WIN32
    hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(app->window),
                                  SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#endif
    app->a11y.attached = uia_attach(hwnd);
    toast_set_listener(on_toast);
}

void a11y_app_shutdown(App *app)
{
    toast_set_listener(nullptr);
    uia_detach();
    free(app->a11y.last_text);
    app->a11y.last_text = nullptr;
}

void a11y_app_key(App *app)
{
    app->a11y.last_key_ms = SDL_GetTicks();
}

void a11y_app_apply(App *app, Settings *s)
{
    read_system(app);
    app->a11y.high_contrast = a11y_effective(s->high_contrast, app->a11y.system_contrast);
    app->a11y.reduced_motion = a11y_effective(s->reduced_motion, app->a11y.system_motion);
    if (app->a11y.reduced_motion)
        a11y_apply_reduced_motion(s);
    if (app->a11y.high_contrast)
        a11y_apply_high_contrast(s, app->a11y.system_contrast ? &app->a11y.system_colors
                                                              : nullptr);
}

static void schedule_reapply(App *app)
{
    app->a11y.quiet_reload = true;
    app->pending_config_changes |= CONFIG_WATCH_SETTINGS;
    app->config_debounce_until_ms = SDL_GetTicks();
}

void a11y_app_toggle(App *app, bool contrast)
{
    bool on = contrast ? !app->a11y.high_contrast : !app->a11y.reduced_motion;
    uint8_t value = on ? A11Y_ON : A11Y_OFF;

    if (contrast) {
        app->ui_overrides.has_high_contrast = true;
        app->ui_overrides.high_contrast = value;
    } else {
        app->ui_overrides.has_reduced_motion = true;
        app->ui_overrides.reduced_motion = value;
    }
    if (!ui_overrides_save(&app->ui_overrides))
        toast_show(TOAST_ERROR, TR("Could not save window override; change applies to this session only"));
    schedule_reapply(app);
    toast_show(TOAST_INFO, contrast ? (on ? TR("High contrast on") : TR("High contrast off"))
                                    : (on ? TR("Reduced motion on") : TR("Reduced motion off")));
}

/* What has keyboard focus inside the window, for overlays that are drawn
 * rather than native controls. Empty for the terminal itself. */
static void focus_text(App *app, char *out, size_t cap)
{
    const Palette *p = &app->palette;
    const TabUiState *t = &app->tab_ui;
    Session *s = app_active_session(app);

    out[0] = '\0';
    if (approvals_ui_card_open(app)) {
        snprintf(out, cap, "%s", TR("Approval needed"));
    } else if (p->open) {
        const char *what = app->palette_inbox ? TR("Open the notification inbox")
                         : app->palette_approvals ? TR("Open the agent approval queue")
                         : app->palette_ledger ? TR("Search the agent run ledger")
                         : TR("Open the command palette");
        if (p->result_count > 0 && p->selected >= 0 && p->selected < p->result_count) {
            const PaletteEntry *e = &p->entries[p->results[p->selected]];
            snprintf(out, cap, "%s: %s%s%s (%d/%d)", what, e->label,
                     e->detail[0] ? ", " : "", e->detail, p->selected + 1, p->result_count);
        } else {
            snprintf(out, cap, "%s: %s", what, TR("No matches"));
        }
    } else if (t->menu_open && t->selected >= 0 && t->selected < t->row_count) {
        snprintf(out, cap, "%s: %s", TR("Tab menu"), t->rows[t->selected].label);
    } else if (t->renaming) {
        snprintf(out, cap, "%s: %s", TR("Rename tab"), t->rename_text);
    } else if (app->copy_mode.active) {
        snprintf(out, cap, "%s", TR("Select text with the keyboard (copy mode)"));
    } else if (app->hints.active) {
        snprintf(out, cap, "%s", TR("Label links, paths and hashes to copy or open"));
    } else if (s && s->search.open) {
        snprintf(out, cap, "%s: %s", TR("Find in scrollback"), s->search.query);
    }
}

static uint32_t active_pane_id(App *app)
{
    Tab *tab = layout_active_tab(&app->layout);
    return tab ? tab->active_pane_id : 0;
}

static void say(App *app, const char *text, const char *activity, bool interrupt)
{
    uia_announce(text, activity, interrupt);
    snprintf(app->a11y.last_announcement, sizeof app->a11y.last_announcement, "%s", text);
    app->a11y.announcements++;
}

void a11y_app_tick(App *app)
{
    uint64_t now = SDL_GetTicks();
    Session *s;
    char *text;
    size_t length = 0;
    int caret_row = -1, caret_col = 0;
    int sel[4] = { -1, 0, -1, 0 };
    GhosttyTerminalScrollbar bar = { 0 };
    bool at_bottom;
    uint32_t pane;
    char focus[256];
    A11yText *model;

    if (uia_take_system_change()) {
        bool contrast = app->a11y.system_contrast, motion = app->a11y.system_motion;
        A11ySystemColors colors = app->a11y.system_colors;
        read_system(app);
        if (contrast != app->a11y.system_contrast || motion != app->a11y.system_motion ||
            (app->a11y.system_contrast &&
             memcmp(&colors, &app->a11y.system_colors, sizeof colors) != 0))
            schedule_reapply(app);
    }
    if (!uia_active() || now - app->a11y.last_update_ms < A11Y_UPDATE_MS)
        return;
    app->a11y.last_update_ms = now;
    s = app_active_session(app);
    if (!s || !s->term.handle)
        return;
    text = term_visible_text(&s->term, &length);
    if (!text)
        return;
    at_bottom = term_viewport_at_bottom(&s->term);
    (void)term_scrollbar(&s->term, &bar);
    if (app->copy_mode.active) {
        const CopyModeState *cm = &app->copy_mode;
        caret_row = (int)((int64_t)cm->cursor.y - (int64_t)bar.offset);
        caret_col = cm->cursor.x;
        if (cm->visual != COPY_VISUAL_NONE) {
            sel[0] = (int)((int64_t)cm->anchor.y - (int64_t)bar.offset);
            sel[1] = cm->anchor.x;
            sel[2] = caret_row;
            sel[3] = caret_col;
            if (cm->visual == COPY_VISUAL_LINE) {
                bool down = sel[0] <= sel[2];
                sel[1] = down ? 0 : 4095;
                sel[3] = down ? 4095 : 0;
            }
            if (sel[0] < 0)
                sel[0] = 0, sel[1] = 0;
            if (sel[2] < 0)
                sel[2] = 0, sel[3] = 0;
        }
    } else if (at_bottom && term_cursor_visible(&s->term)) {
        uint16_t cx = 0, cy = 0;
        if (ghostty_terminal_get(s->term.handle, GHOSTTY_TERMINAL_DATA_CURSOR_X, &cx) ==
                GHOSTTY_SUCCESS &&
            ghostty_terminal_get(s->term.handle, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cy) ==
                GHOSTTY_SUCCESS) {
            caret_row = cy;
            caret_col = cx;
        }
    }

    focus_text(app, focus, sizeof focus);
    model = a11y_text_build(text, length, caret_row, caret_col, sel[0], sel[1], sel[2], sel[3]);
    if (model) {
        const char *title = SDL_GetWindowTitle(app->window);
        snprintf(model->name, sizeof model->name, "%s%s%s", title && title[0] ? title : "termica",
                 focus[0] ? " - " : "", focus);
        uia_publish(model);
        app->a11y.publishes++;
    }

    /* Overlay focus first: it is what the keys just changed. */
    if (strcmp(focus, app->a11y.focus) != 0) {
        snprintf(app->a11y.focus, sizeof app->a11y.focus, "%s", focus);
        if (focus[0])
            say(app, focus, "focus", true);
    }

    /* New output, only for the shell's own screen at the bottom: a
     * full-screen program, scrolling back or switching panes is read
     * through the text pattern instead. */
    pane = active_pane_id(app);
    if (pane == app->a11y.last_pane && app->a11y.last_text && at_bottom &&
        !term_alternate_screen(&s->term) && !app->copy_mode.active && !focus[0]) {
        bool typing = now - app->a11y.last_key_ms < A11Y_TYPING_MS;
        char *fresh = a11y_new_output(app->a11y.last_text, text, typing ? caret_row : -1,
                                      A11Y_MAX_LINES);
        if (fresh) {
            say(app, fresh, "output", false);
            free(fresh);
        }
    }
    app->a11y.last_pane = pane;
    free(app->a11y.last_text);
    app->a11y.last_text = text;
}

void a11y_app_state_json(App *app, JsonBuf *out)
{
    jbuf_append(out, ",\"accessibility\":{\"attached\":");
    jbuf_append_bool(out, app->a11y.attached);
    jbuf_append(out, ",\"active\":");
    jbuf_append_bool(out, uia_active());
    jbuf_append(out, ",\"requests\":");
    jbuf_append_uint(out, uia_request_count());
    jbuf_append(out, ",\"high_contrast\":");
    jbuf_append_bool(out, app->a11y.high_contrast);
    jbuf_append(out, ",\"reduced_motion\":");
    jbuf_append_bool(out, app->a11y.reduced_motion);
    jbuf_append(out, ",\"system_high_contrast\":");
    jbuf_append_bool(out, app->a11y.system_contrast);
    jbuf_append(out, ",\"system_reduced_motion\":");
    jbuf_append_bool(out, app->a11y.system_motion);
    jbuf_append(out, ",\"publishes\":");
    jbuf_append_uint(out, app->a11y.publishes);
    jbuf_append(out, ",\"announcements\":");
    jbuf_append_uint(out, app->a11y.announcements + atomic_load(&toast_announcements));
    jbuf_append(out, ",\"focus\":");
    jbuf_append_cstr(out, app->a11y.focus);
    jbuf_append(out, ",\"last_announcement\":");
    jbuf_append_cstr(out, app->a11y.last_announcement);
    jbuf_append(out, "}");
}
