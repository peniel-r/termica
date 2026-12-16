/*
 * termica - keyboard, text/IME, pointer, focus and clipboard-policy routing.
 * See input.h.
 */
#include "input.h"
#include "policy_ui.h"
#include "ssh_ui.h"

#include "chrome.h"
#include "hyperlink.h"
#include "lua_engine.h"
#include "lua_render.h"
#include "copy_mode.h"
#include "palette_ui.h"
#include "approvals_ui.h"
#include "pathlink_open.h"
#include "toast.h"
#include "i18n.h"
#include "ui_layout.h"
#include "ui_settings.h"

#include <string.h>
#include <stdio.h>

/* Rows moved by one wheel notch. */
#define SCROLL_ROWS_PER_NOTCH 3

/* Rows moved by one autoscroll tick, and how fast those ticks come. */
#define AUTOSCROLL_ROWS 1
#define AUTOSCROLL_INTERVAL_MS 40

/* ------------------------------------------------------------------------- */
/* Keyboard -> terminal bytes                                                 */
/* ------------------------------------------------------------------------- */

/* SDL scancode (USB HID, layout-independent) -> Ghostty physical key
 * (W3C UI Events code). Both are layout-independent physical key codes,
 * so this is a straight 1:1 table. */
typedef struct {
    SDL_Scancode sdl_scancode;
    GhosttyKey   ghostty_key;
} KeyMapping;

static const KeyMapping KEY_MAP[] = {
    { SDL_SCANCODE_A,              GHOSTTY_KEY_A },              /* ... Z */
    { SDL_SCANCODE_B,              GHOSTTY_KEY_B },
    { SDL_SCANCODE_C,              GHOSTTY_KEY_C },
    { SDL_SCANCODE_D,              GHOSTTY_KEY_D },
    { SDL_SCANCODE_E,              GHOSTTY_KEY_E },
    { SDL_SCANCODE_F,              GHOSTTY_KEY_F },
    { SDL_SCANCODE_G,              GHOSTTY_KEY_G },
    { SDL_SCANCODE_H,              GHOSTTY_KEY_H },
    { SDL_SCANCODE_I,              GHOSTTY_KEY_I },
    { SDL_SCANCODE_J,              GHOSTTY_KEY_J },
    { SDL_SCANCODE_K,              GHOSTTY_KEY_K },
    { SDL_SCANCODE_L,              GHOSTTY_KEY_L },
    { SDL_SCANCODE_M,              GHOSTTY_KEY_M },
    { SDL_SCANCODE_N,              GHOSTTY_KEY_N },
    { SDL_SCANCODE_O,              GHOSTTY_KEY_O },
    { SDL_SCANCODE_P,              GHOSTTY_KEY_P },
    { SDL_SCANCODE_Q,              GHOSTTY_KEY_Q },
    { SDL_SCANCODE_R,              GHOSTTY_KEY_R },
    { SDL_SCANCODE_S,              GHOSTTY_KEY_S },
    { SDL_SCANCODE_T,              GHOSTTY_KEY_T },
    { SDL_SCANCODE_U,              GHOSTTY_KEY_U },
    { SDL_SCANCODE_V,              GHOSTTY_KEY_V },
    { SDL_SCANCODE_W,              GHOSTTY_KEY_W },
    { SDL_SCANCODE_X,              GHOSTTY_KEY_X },
    { SDL_SCANCODE_Y,              GHOSTTY_KEY_Y },
    { SDL_SCANCODE_Z,              GHOSTTY_KEY_Z },
    { SDL_SCANCODE_1,              GHOSTTY_KEY_DIGIT_1 },
    { SDL_SCANCODE_2,              GHOSTTY_KEY_DIGIT_2 },
    { SDL_SCANCODE_3,              GHOSTTY_KEY_DIGIT_3 },
    { SDL_SCANCODE_4,              GHOSTTY_KEY_DIGIT_4 },
    { SDL_SCANCODE_5,              GHOSTTY_KEY_DIGIT_5 },
    { SDL_SCANCODE_6,              GHOSTTY_KEY_DIGIT_6 },
    { SDL_SCANCODE_7,              GHOSTTY_KEY_DIGIT_7 },
    { SDL_SCANCODE_8,              GHOSTTY_KEY_DIGIT_8 },
    { SDL_SCANCODE_9,              GHOSTTY_KEY_DIGIT_9 },
    { SDL_SCANCODE_0,              GHOSTTY_KEY_DIGIT_0 },
    { SDL_SCANCODE_RETURN,         GHOSTTY_KEY_ENTER },
    { SDL_SCANCODE_ESCAPE,         GHOSTTY_KEY_ESCAPE },
    { SDL_SCANCODE_BACKSPACE,      GHOSTTY_KEY_BACKSPACE },
    { SDL_SCANCODE_TAB,            GHOSTTY_KEY_TAB },
    { SDL_SCANCODE_SPACE,          GHOSTTY_KEY_SPACE },
    { SDL_SCANCODE_MINUS,          GHOSTTY_KEY_MINUS },
    { SDL_SCANCODE_EQUALS,         GHOSTTY_KEY_EQUAL },
    { SDL_SCANCODE_LEFTBRACKET,    GHOSTTY_KEY_BRACKET_LEFT },
    { SDL_SCANCODE_RIGHTBRACKET,   GHOSTTY_KEY_BRACKET_RIGHT },
    { SDL_SCANCODE_BACKSLASH,      GHOSTTY_KEY_BACKSLASH },
    { SDL_SCANCODE_NONUSBACKSLASH, GHOSTTY_KEY_INTL_BACKSLASH },
    { SDL_SCANCODE_SEMICOLON,      GHOSTTY_KEY_SEMICOLON },
    { SDL_SCANCODE_APOSTROPHE,     GHOSTTY_KEY_QUOTE },
    { SDL_SCANCODE_GRAVE,          GHOSTTY_KEY_BACKQUOTE },
    { SDL_SCANCODE_COMMA,          GHOSTTY_KEY_COMMA },
    { SDL_SCANCODE_PERIOD,         GHOSTTY_KEY_PERIOD },
    { SDL_SCANCODE_SLASH,          GHOSTTY_KEY_SLASH },
    { SDL_SCANCODE_UP,             GHOSTTY_KEY_ARROW_UP },
    { SDL_SCANCODE_DOWN,           GHOSTTY_KEY_ARROW_DOWN },
    { SDL_SCANCODE_LEFT,           GHOSTTY_KEY_ARROW_LEFT },
    { SDL_SCANCODE_RIGHT,          GHOSTTY_KEY_ARROW_RIGHT },
    { SDL_SCANCODE_DELETE,         GHOSTTY_KEY_DELETE },
    { SDL_SCANCODE_END,            GHOSTTY_KEY_END },
    { SDL_SCANCODE_HOME,           GHOSTTY_KEY_HOME },
    { SDL_SCANCODE_PAGEDOWN,       GHOSTTY_KEY_PAGE_DOWN },
    { SDL_SCANCODE_PAGEUP,         GHOSTTY_KEY_PAGE_UP },
    { SDL_SCANCODE_INSERT,         GHOSTTY_KEY_INSERT },
    { SDL_SCANCODE_F1,             GHOSTTY_KEY_F1 },
    { SDL_SCANCODE_F2,             GHOSTTY_KEY_F2 },
    { SDL_SCANCODE_F3,             GHOSTTY_KEY_F3 },
    { SDL_SCANCODE_F4,             GHOSTTY_KEY_F4 },
    { SDL_SCANCODE_F5,             GHOSTTY_KEY_F5 },
    { SDL_SCANCODE_F6,             GHOSTTY_KEY_F6 },
    { SDL_SCANCODE_F7,             GHOSTTY_KEY_F7 },
    { SDL_SCANCODE_F8,             GHOSTTY_KEY_F8 },
    { SDL_SCANCODE_F9,             GHOSTTY_KEY_F9 },
    { SDL_SCANCODE_F10,            GHOSTTY_KEY_F10 },
    { SDL_SCANCODE_F11,            GHOSTTY_KEY_F11 },
    { SDL_SCANCODE_F12,            GHOSTTY_KEY_F12 },
    { SDL_SCANCODE_KP_0,           GHOSTTY_KEY_NUMPAD_0 },
    { SDL_SCANCODE_KP_1,           GHOSTTY_KEY_NUMPAD_1 },
    { SDL_SCANCODE_KP_2,           GHOSTTY_KEY_NUMPAD_2 },
    { SDL_SCANCODE_KP_3,           GHOSTTY_KEY_NUMPAD_3 },
    { SDL_SCANCODE_KP_4,           GHOSTTY_KEY_NUMPAD_4 },
    { SDL_SCANCODE_KP_5,           GHOSTTY_KEY_NUMPAD_5 },
    { SDL_SCANCODE_KP_6,           GHOSTTY_KEY_NUMPAD_6 },
    { SDL_SCANCODE_KP_7,           GHOSTTY_KEY_NUMPAD_7 },
    { SDL_SCANCODE_KP_8,           GHOSTTY_KEY_NUMPAD_8 },
    { SDL_SCANCODE_KP_9,           GHOSTTY_KEY_NUMPAD_9 },
    { SDL_SCANCODE_KP_ENTER,       GHOSTTY_KEY_NUMPAD_ENTER },
    { SDL_SCANCODE_KP_PLUS,        GHOSTTY_KEY_NUMPAD_ADD },
    { SDL_SCANCODE_KP_MINUS,       GHOSTTY_KEY_NUMPAD_SUBTRACT },
    { SDL_SCANCODE_KP_MULTIPLY,    GHOSTTY_KEY_NUMPAD_MULTIPLY },
    { SDL_SCANCODE_KP_DIVIDE,      GHOSTTY_KEY_NUMPAD_DIVIDE },
    { SDL_SCANCODE_KP_PERIOD,      GHOSTTY_KEY_NUMPAD_DECIMAL },
};

static GhosttyKey ghostty_key_for(SDL_Scancode scancode)
{
    size_t index;

    for (index = 0; index < sizeof KEY_MAP / sizeof KEY_MAP[0]; index++)
        if (KEY_MAP[index].sdl_scancode == scancode)
            return KEY_MAP[index].ghostty_key;
    return GHOSTTY_KEY_UNIDENTIFIED;
}

static GhosttyMods ghostty_modifiers_for(SDL_Keymod modifiers)
{
    GhosttyMods result = 0;

    if (modifiers & SDL_KMOD_SHIFT)
        result |= GHOSTTY_MODS_SHIFT |
                  ((modifiers & SDL_KMOD_RSHIFT) ? GHOSTTY_MODS_SHIFT_SIDE : 0);
    if (modifiers & SDL_KMOD_CTRL)
        result |= GHOSTTY_MODS_CTRL |
                  ((modifiers & SDL_KMOD_RCTRL) ? GHOSTTY_MODS_CTRL_SIDE : 0);
    if (modifiers & SDL_KMOD_ALT)
        result |= GHOSTTY_MODS_ALT |
                  ((modifiers & SDL_KMOD_RALT) ? GHOSTTY_MODS_ALT_SIDE : 0);
    if (modifiers & SDL_KMOD_GUI)
        result |= GHOSTTY_MODS_SUPER |
                  ((modifiers & SDL_KMOD_RGUI) ? GHOSTTY_MODS_SUPER_SIDE : 0);
    if (modifiers & SDL_KMOD_CAPS)
        result |= GHOSTTY_MODS_CAPS_LOCK;
    if (modifiers & SDL_KMOD_NUM)
        result |= GHOSTTY_MODS_NUM_LOCK;
    return result;
}

/* Ask before a program replaces the clipboard. The message names the
 * program when the protocol carried one, and Enter copies while Escape
 * denies. */
static bool confirm_clipboard_write(App *app, const char *name)
{
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 1, TR("Deny") },
        { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, TR("Copy") }
    };
    char detail[512];
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING,
        app->window,
        TR("Allow clipboard write?"),
        detail,
        SDL_arraysize(buttons),
        buttons,
        NULL
    };
    int pressed = 1;

    if (name && name[0])
        snprintf(detail, sizeof detail,
                 TR("\"%s\" wants to replace the clipboard contents."), name);
    else
        snprintf(detail, sizeof detail,
                 "%s", TR("The program wants to replace the clipboard contents."));

    if (!SDL_ShowMessageBox(&box, &pressed))
        return false;
    return pressed == 0;
}

/* A program asked for the clipboard (OSC 52, iTerm2, kitty). The settings
 * decide the policy: ask, allow or deny. Nothing is written back into the
 * terminal from here - the VT stream is paused while this runs, so a
 * message box is the feedback. */
TermClipboardResult input_handle_clipboard_write(void *userdata,
                                                 const char *text,
                                                 size_t length,
                                                 const char *name)
{
    App *app = (App *)userdata;

    (void)length;
    switch (app->settings.osc52) {
    case SETTINGS_OSC52_ALLOW:
        break;
    case SETTINGS_OSC52_DENY:
        return TERM_CLIPBOARD_DENIED;
    default:
        if (!confirm_clipboard_write(app, name))
            return TERM_CLIPBOARD_DENIED;
        break;
    }
    if (!SDL_SetClipboardText(text))
        return TERM_CLIPBOARD_DENIED;
    return TERM_CLIPBOARD_ALLOWED;
}

/* A printable keycode, independent of modifiers. */
static bool key_is_printable(SDL_Keycode key)
{
    return key != SDLK_UNKNOWN && !(key & SDLK_SCANCODE_MASK) &&
           key >= 0x20 && key != 0x7F;
}

bool input_key_is_text(const SDL_KeyboardEvent *event)
{
    SDL_Keymod mods;

    if (!event || !key_is_printable(event->key))
        return false;
    mods = event->mod;
    /* AltGr and level-5 shift compose text even though they often carry
     * Ctrl and Alt bits in SDL's modifier state. */
    if ((mods & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
        !(mods & (SDL_KMOD_MODE | SDL_KMOD_LEVEL5)))
        return false;
    return true;
}

/* Encode one key event and write it to the program. The bytes are exactly
 * what the terminal modes ask for; the program echoes them back. Returns
 * the number of bytes written. */
static size_t write_key(App *app, const SDL_KeyboardEvent *event)
{
    Session *s = app_active_session(app);
    uint8_t encoded[64];
    size_t byte_count;
    GhosttyKey key = ghostty_key_for(event->scancode);
    SDL_Keycode unshifted;

    if (!s || key == GHOSTTY_KEY_UNIDENTIFIED)
        return 0;

    /* The unshifted codepoint (layout dependent, e.g. 'a' for the A key)
     * is what makes Ctrl+letter encode as 0x01-0x1a. */
    unshifted = SDL_GetKeyFromScancode(event->scancode, 0, false);
    if (unshifted & SDLK_SCANCODE_MASK)
        unshifted = 0;

    byte_count = term_encode_key(&s->term,
                                 event->repeat ? GHOSTTY_KEY_ACTION_REPEAT
                                               : GHOSTTY_KEY_ACTION_PRESS,
                                 key, ghostty_modifiers_for(event->mod),
                                 (uint32_t)unshifted, encoded, sizeof encoded);
    if (byte_count == 0)
        return 0;
    app->cursor_lit = true;
    cursor_fx_note_activity(&app->cursor_fx, SDL_GetTicks());
    session_jump_to_bottom(s);
    session_send(s, encoded, byte_count);
    /* Some shell integrations report B and D but omit C. Record the last
     * unmodified Enter at the prompt as an approximate start; a real C
     * supersedes it. Do not treat Enter inside a running program as a start. */
    if (!event->repeat && (key == GHOSTTY_KEY_ENTER ||
                           key == GHOSTTY_KEY_NUMPAD_ENTER) &&
        !(event->mod & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT |
                        SDL_KMOD_GUI)) &&
        s->term.prompt_input_active && !s->term.command_running) {
        s->term.command_started_at = SDL_GetTicks();
        s->term.command_start_pending = true;
    }
    return byte_count;
}

/* A focused find bar owns text and editing keys, but tab/window bindings
 * remain global. Text and IME commits never reach the shell in this mode. */
static void search_key(App *app, Session *s, const SDL_KeyboardEvent *event,
                       KeyAction action)
{
    Search *search = &s->search;
    SDL_Keymod mods = event->mod;
    bool changed = false;

    if (s->composing_length && (event->scancode == SDL_SCANCODE_RETURN ||
        event->scancode == SDL_SCANCODE_KP_ENTER ||
        event->scancode == SDL_SCANCODE_ESCAPE ||
        event->scancode == SDL_SCANCODE_BACKSPACE))
        return;
    if (event->scancode == SDL_SCANCODE_ESCAPE) {
        search->open = false;
        session_clear_composing(s);
    } else if (action == KEY_ACTION_PASTE ||
               (event->scancode == SDL_SCANCODE_V && (mods & SDL_KMOD_CTRL) &&
                !(mods & (SDL_KMOD_ALT | SDL_KMOD_GUI)))) {
        if (!event->repeat) {
            char *text = SDL_GetClipboardText();
            if (text) {
                changed = search_insert(search, text);
                SDL_free(text);
            }
        }
    } else if ((mods & SDL_KMOD_ALT) &&
               !(mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) &&
               event->scancode == SDL_SCANCODE_C) {
        if (!event->repeat) {
            search->case_sensitive = !search->case_sensitive;
            search_invalidate(search);
            changed = true;
        }
    } else if ((mods & SDL_KMOD_ALT) &&
               !(mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) &&
               event->scancode == SDL_SCANCODE_R) {
        if (!event->repeat) {
            search->regex = !search->regex;
            search_invalidate(search);
            changed = true;
        }
    } else {
        switch (event->scancode) {
        case SDL_SCANCODE_BACKSPACE: search_backspace(search); changed = true; break;
        case SDL_SCANCODE_DELETE: search_delete(search); changed = true; break;
        case SDL_SCANCODE_LEFT: search_move_cursor(search, -1); break;
        case SDL_SCANCODE_RIGHT: search_move_cursor(search, 1); break;
        case SDL_SCANCODE_HOME: search->cursor = 0; break;
        case SDL_SCANCODE_END: search->cursor = search->length; break;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_F3:
            search_navigate(search, &s->term, (mods & SDL_KMOD_SHIFT) ? -1 : 1);
            break;
        default: break;
        }
    }
    if (changed)
        search_navigate(search, &s->term, 0);
    app->needs_redraw = true;
}

static void toast_active_tab(App *app)
{
    char label[128];
    char message[160];
    Session *s = app_active_session(app);
    if (!s)
        return;
    chrome_tab_label(s, app_tab_index(app), label, sizeof label);
    snprintf(message, sizeof message, TR("Tab %d: %s"), app_tab_index(app) + 1, label);
    toast_show(TOAST_INFO, message);
    app->needs_redraw = true;
}

/* Run a bound action. Shared by key bindings, the command palette (IP-103)
 * and automation, so each reaches the same confirmation paths. False when
 * the action is not one this handles (the caller passes the key on). */
bool input_run_action(App *app, KeyAction action, int lua_ref, bool repeat)
{
    Session *s = app_active_session(app);

    if (!s)
        return false;
    switch (action) {
    case KEY_ACTION_QUIT:
        if (!repeat)
            app_request_quit(app);
        return true;
    case KEY_ACTION_REOPEN_TAB:
        if (!repeat) {
            if (app_reopen_closed_tab(app))
                toast_active_tab(app);
            else if (!app->closed_tabs.count)
                toast_show(TOAST_INFO, TR("No closed tab to reopen"));
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_NEW_TAB:
        if (!repeat && app_new_tab(app))
            toast_active_tab(app);
        return true;
    case KEY_ACTION_DUPLICATE_TAB:
        if (!repeat && app_duplicate_tab(app))
            toast_active_tab(app);
        return true;
    case KEY_ACTION_NEW_TAB_HERE:
        if (!repeat && app_new_tab_here(app))
            toast_active_tab(app);
        return true;
    case KEY_ACTION_NEXT_ATTENTION:
        if (!repeat) {
            if (app_next_attention(app))
                toast_active_tab(app);
            else
                toast_show(TOAST_INFO, TR("No tab needs attention"));
        }
        return true;
    case KEY_ACTION_SAVE_SCROLLBACK:
        if (!repeat)
            app_save_scrollback(app);
        app->needs_redraw = true;
        return true;
    case KEY_ACTION_COPY_SCROLLBACK:
        if (!repeat)
            app_copy_scrollback(app);
        app->needs_redraw = true;
        return true;
    case KEY_ACTION_THEME_PICKER:
        if (!repeat) {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(app->window, &w, &h);
            (void)lua_engine_open_theme_picker(app->lua, w, h, app->display_scale);
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_CLOSE_TAB:
        if (!repeat) {
            app_request_close_tab(app, app_tab_index(app));
            toast_active_tab(app);
        }
        return true;
    case KEY_ACTION_NEXT_TAB:
    case KEY_ACTION_PREV_TAB: {
        int previous = app_tab_index(app);
        app_next_tab(app, action == KEY_ACTION_NEXT_TAB ? 1 : -1);
        if (app_tab_index(app) != previous)
            toast_active_tab(app);
        return true;
    }
    case KEY_ACTION_SPLIT_RIGHT: case KEY_ACTION_SPLIT_DOWN:
        if (!repeat && !app_split_pane(app, action == KEY_ACTION_SPLIT_RIGHT
                                              ? SPLIT_LEFT_RIGHT : SPLIT_TOP_BOTTOM))
            toast_show(TOAST_WARNING, TR("Could not split pane"));
        return true;
    case KEY_ACTION_PANE_CLOSE:
        if (!repeat)
            app_request_close_active_pane(app);
        return true;
    case KEY_ACTION_PANE_FOCUS_LEFT: case KEY_ACTION_PANE_FOCUS_RIGHT:
    case KEY_ACTION_PANE_FOCUS_UP: case KEY_ACTION_PANE_FOCUS_DOWN:
    case KEY_ACTION_PANE_RESIZE_LEFT: case KEY_ACTION_PANE_RESIZE_RIGHT:
    case KEY_ACTION_PANE_RESIZE_UP: case KEY_ACTION_PANE_RESIZE_DOWN:
    case KEY_ACTION_PANE_SWAP_NEXT: case KEY_ACTION_PANE_SWAP_PREV:
    case KEY_ACTION_PANE_ZOOM: case KEY_ACTION_WORKSPACE_NEW:
    case KEY_ACTION_WORKSPACE_NEXT: case KEY_ACTION_WORKSPACE_PREV:
    case KEY_ACTION_SESSION_SAVE: case KEY_ACTION_SESSION_RESTORE:
        if (!repeat)
            app_pane_action(app, action);
        return true;
    case KEY_ACTION_TOGGLE_ZEN_MODE:
        if (!repeat)
            app_toggle_zen_mode(app);
        return true;
    case KEY_ACTION_TOGGLE_TAB_BAR:
        if (!repeat) {
            app_toggle_tab_bar(app);
            toast_show(TOAST_INFO, app->settings.tab_bar ? TR("Tab bar enabled") : TR("Tab bar hidden"));
            ui_settings_save(app, "tab_bar");
        }
        return true;
    case KEY_ACTION_COPY:
        if (!repeat && session_copy_selection(s)) {
            toast_show(TOAST_INFO, TR("Copied to clipboard"));
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_PASTE:
        if (!repeat && session_paste(s, app->window))
            app->needs_redraw = true;
        return true;
    case KEY_ACTION_SCROLL_UP:
        term_scroll_rows(&s->term, -1);
        app->needs_redraw = true;
        return true;
    case KEY_ACTION_SCROLL_DOWN:
        term_scroll_rows(&s->term, 1);
        app->needs_redraw = true;
        return true;
    case KEY_ACTION_SCROLL_PAGE_UP:
        term_scroll_rows(&s->term, -app->rows);
        app->needs_redraw = true;
        return true;
    case KEY_ACTION_SCROLL_PAGE_DOWN:
        term_scroll_rows(&s->term, app->rows);
        app->needs_redraw = true;
        return true;
    case KEY_ACTION_SCROLL_TOP:
        if (!repeat) {
            term_scroll_top(&s->term);
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_SCROLL_BOTTOM:
        if (!repeat) {
            term_scroll_bottom(&s->term);
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_OPACITY_DOWN:
    case KEY_ACTION_OPACITY_UP: {
        float old = app->panel_opacity;
        app->panel_opacity += action == KEY_ACTION_OPACITY_DOWN ? -0.05f : 0.05f;
        if (app->panel_opacity < 0.0f)
            app->panel_opacity = 0.0f;
        if (app->panel_opacity > 1.0f)
            app->panel_opacity = 1.0f;
        app->settings.panel_opacity = app->panel_opacity;
        if (app->panel_opacity != old) {
            char msg[48];
            int pct = (int)(app->panel_opacity * 100.0f + 0.5f);
            snprintf(msg, sizeof msg, TR("Opacity: %d%%"), pct);
            toast_show(TOAST_INFO, msg);
            ui_settings_save(app, "opacity");
        }
        app->needs_redraw = true;
        return true;
    }
    case KEY_ACTION_CYCLE_BACKDROP:
        if (!repeat) {
            static const char *const labels[] = {
                N_("Panel"), N_("Mica"), N_("Mica Alt"), N_("Acrylic"), N_("Glass"), N_("Glass Dark")
            };
            WindowBackdrop old = app->backdrop;
            int step;

            /* Step through candidates until the OS accepts one, so systems
             * without Win11 Mica still reach Liquid Glass instead of stalling
             * on `panel`. */
            for (step = 1; step <= WINDOW_BACKDROP_COUNT; step++) {
                WindowBackdrop candidate =
                    (WindowBackdrop)((old + step) % WINDOW_BACKDROP_COUNT);
                WindowBackdrop applied = window_sync_chrome(
                    app->window, candidate, app->decoration,
                    chrome_corner_radius(app));
                if (applied == candidate) {
                    app->backdrop = applied;
                    break;
                }
            }
            if (app->backdrop != WINDOW_BACKDROP_PANEL) {
                glass_sync_window_rect(&app->glass, app->window);
                glass_request_capture(&app->glass, app->window,
                                      chrome_corner_radius(app) > 0);
            }
            app->settings.backdrop = (int)app->backdrop;
            if (app->backdrop != old) {
                char msg[64];
                const char *name =
                    (int)app->backdrop >= 0 &&
                    (int)app->backdrop < (int)SDL_arraysize(labels)
                        ? TR(labels[app->backdrop]) : TR("Unknown");
                snprintf(msg, sizeof msg, TR("Backdrop: %s"), name);
                toast_show(TOAST_INFO, msg);
                ui_settings_save(app, "backdrop");
            } else {
                toast_show(TOAST_WARNING, TR("No other backdrop available"));
            }
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_CYCLE_THEME:
        if (!repeat)
            app_cycle_theme(app, 1);
        return true;
    case KEY_ACTION_FONT_SIZE_UP:
        app_set_font_size(app, app->current_point_size + 1.0f);
        return true;
    case KEY_ACTION_FONT_SIZE_DOWN:
        app_set_font_size(app, app->current_point_size - 1.0f);
        return true;
    case KEY_ACTION_FONT_SIZE_RESET:
        if (!repeat)
            app_set_font_size(app, app->base_point_size);
        return true;
    case KEY_ACTION_SEARCH: {
        Session *s = app_active_session(app);

        if (!repeat && s) {
            s->search.open = true;
            session_clear_composing(s);
            search_invalidate(&s->search);
            search_navigate(&s->search, &s->term, 0);
            app->needs_redraw = true;
        }
        return true;
    }
    case KEY_ACTION_COMMAND_PALETTE:
        if (!repeat)
            palette_ui_open(app, nullptr);
        return true;
    case KEY_ACTION_COPY_MODE:
        if (!repeat)
            copy_mode_toggle(app);
        return true;
    case KEY_ACTION_HINTS:
        if (!repeat)
            hints_toggle(app);
        return true;
    case KEY_ACTION_PREV_PROMPT:
    case KEY_ACTION_NEXT_PROMPT:
        blocks_ui_action(app, action);
        return true;
    case KEY_ACTION_COPY_LAST_COMMAND:
    case KEY_ACTION_COPY_LAST_OUTPUT:
    case KEY_ACTION_COPY_LAST_FAILURE:
    case KEY_ACTION_RERUN_LAST_COMMAND:
    case KEY_ACTION_FOLD_SUCCESSFUL:
    case KEY_ACTION_UNFOLD_ALL:
        if (!repeat)
            blocks_ui_action(app, action);
        return true;
    case KEY_ACTION_REVOKE_PROJECT_TRUST:
        if (!repeat)
            project_ui_revoke(app);
        return true;
    case KEY_ACTION_NOTIFICATION_INBOX:
        if (!repeat)
            inbox_ui_open(app);
        return true;
    case KEY_ACTION_APPROVAL_QUEUE:
        if (!repeat)
            approvals_ui_open_queue(app);
        return true;
    case KEY_ACTION_AGENT_LEDGER:
        if (!repeat)
            approvals_ui_open_ledger(app);
        return true;
    case KEY_ACTION_EXPORT_AGENT_LEDGER:
        if (!repeat)
            approvals_ui_export_ledger(app);
        return true;
    case KEY_ACTION_TOGGLE_HIGH_CONTRAST:
    case KEY_ACTION_TOGGLE_REDUCED_MOTION:
        if (!repeat)
            a11y_app_toggle(app, action == KEY_ACTION_TOGGLE_HIGH_CONTRAST);
        return true;
    case KEY_ACTION_POLICY_DASHBOARD:          /* IP-307 */
        if (!repeat)
            policy_ui_open(app);
        return true;
    case KEY_ACTION_SSH_HOSTS:                 /* IP-304 */
        if (!repeat)
            ssh_ui_open(app);
        return true;
    case KEY_ACTION_TOGGLE_SECURE_INPUT:
        if (!repeat)
            policy_ui_set_secure_input(app, !app->secure_input);
        return true;
    case KEY_ACTION_MARK_NOTIFICATIONS_READ:
        if (!repeat)
            inbox_ui_mark_all_read(app);
        return true;
    case KEY_ACTION_CLEAR_NOTIFICATIONS:
        if (!repeat)
            inbox_ui_clear(app);
        return true;
    case KEY_ACTION_TOGGLE_RECORDING:
        if (!repeat)
            recording_toggle(app);
        return true;
    case KEY_ACTION_SAVE_SCREEN:
        if (!repeat)
            app_save_screen(app);
        return true;
    case KEY_ACTION_RENAME_TAB: case KEY_ACTION_RESET_TAB_NAME: case KEY_ACTION_TAB_MENU:
    case KEY_ACTION_PIN_TAB: case KEY_ACTION_MOVE_TAB_LEFT: case KEY_ACTION_MOVE_TAB_RIGHT:
    case KEY_ACTION_CLOSE_OTHER_TABS: case KEY_ACTION_MOVE_PANE_TO_NEW_TAB:
    case KEY_ACTION_MOVE_PANE_TO_NEXT_TAB: case KEY_ACTION_MOVE_PANE_TO_PREV_TAB:
    case KEY_ACTION_MOVE_PANE_TO_NEXT_WORKSPACE: case KEY_ACTION_ROTATE_PANES:
    case KEY_ACTION_ROTATE_PANES_REVERSE: case KEY_ACTION_EQUALIZE_PANES:
    case KEY_ACTION_LAYOUT_GRID: case KEY_ACTION_LAYOUT_MAIN_STACK: case KEY_ACTION_LAYOUT_COLUMNS:
    case KEY_ACTION_SAVE_LAYOUT_PRESET:
        /* Moving a tab repeats while the chord is held; the rest do not. */
        if (!repeat || action == KEY_ACTION_MOVE_TAB_LEFT || action == KEY_ACTION_MOVE_TAB_RIGHT)
            tab_ui_action(app, action);
        return true;
    case KEY_ACTION_LUA_CALLBACK:
        if (!repeat && app->lua && app->secure_input) {
            toast_show(TOAST_INFO, TR("Lua key bindings are paused while secure input is on"));
        } else if (!repeat && app->lua) {
            char err[256] = "";
            if (!lua_engine_call_key_action(app->lua, app, lua_ref,
                                            err, sizeof err)) {
                fprintf(stderr, "lua key callback: %s\n", err);
                toast_show(TOAST_ERROR, err[0] ? err : TR("Lua key callback failed"));
            }
            app->needs_redraw = true;
        }
        return true;
    case KEY_ACTION_NONE:
    default:
        break;
    }
    return false;
}

void input_handle_key_down(App *app, const SDL_KeyboardEvent *event)
{
    Session *s = app_active_session(app);
    KeyBinding binding = {};
    KeyAction action = KEY_ACTION_NONE;

    if (keys_lookup_binding(&app->settings.keys, event->scancode,
                            event->mod, &binding))
        action = binding.action;

    app->swallow_text = false;
    if (!s)
        return;
    if (app->palette.open) {
        palette_ui_key(app, event);
        return;
    }
    /* IP-306: the approval card takes plain keys; shortcuts go on. */
    if (approvals_ui_key(app, event))
        return;
    if (tab_ui_key(app, event))
        return;
    if (action == KEY_ACTION_SEARCH) {
        input_run_action(app, action, binding.lua_ref, event->repeat);
        return;
    }
    if (s->search.open && action != KEY_ACTION_QUIT &&
        action != KEY_ACTION_NEW_TAB && action != KEY_ACTION_CLOSE_TAB &&
        action != KEY_ACTION_REOPEN_TAB && action != KEY_ACTION_DUPLICATE_TAB &&
        action != KEY_ACTION_NEW_TAB_HERE && action != KEY_ACTION_NEXT_ATTENTION &&
        action != KEY_ACTION_SAVE_SCROLLBACK && action != KEY_ACTION_COPY_SCROLLBACK &&
        action != KEY_ACTION_THEME_PICKER &&
        action != KEY_ACTION_NEXT_TAB && action != KEY_ACTION_PREV_TAB &&
        action != KEY_ACTION_TOGGLE_TAB_BAR && action != KEY_ACTION_TOGGLE_ZEN_MODE) {
        search_key(app, s, event, action);
        return;
    }
    if (hints_key(app, event, action) || copy_mode_key(app, event, action))
        return;
    if (input_run_action(app, action, binding.lua_ref, event->repeat))
        return;
    if (app->ui_layout &&
        ui_layout_handle_key_down(app, app->ui_layout, event->key,
                                  (uint16_t)event->mod)) {
        app->swallow_text = input_key_is_text(event);
        app->needs_redraw = true;
        return;
    }
    if (input_key_is_text(event)) {
        /* SDL_EVENT_TEXT_INPUT carries the character. Sending it through the
         * encoder as well is what duplicates every key in Kitty keyboard
         * modes, where a plain letter encodes as CSI-u. */
        app->swallow_text = false;
    } else {
        /* A shortcut or special key that also produced text (Alt+letter,
         * keypad digits) must not deliver that text twice. */
        app->swallow_text = write_key(app, event) > 0;
    }
}

/* Layout text (letters, digits, punctuation, IME output). SDL delivers it
 * separately from key events; feed it straight through. */
void input_handle_text_input(App *app, const SDL_TextInputEvent *event)
{
    Session *s = app_active_session(app);

    if (!s)
        return;
    if (app->palette.open) {
        palette_ui_text(app, event->text);
        session_clear_composing(s);
        app->swallow_text = false;
        return;
    }
    if (approvals_ui_text(app, event->text) || tab_ui_text(app, event->text)) {
        session_clear_composing(s);
        app->swallow_text = false;
        return;
    }
    if (s->search.open) {
        const char *text = event->text;
        char filtered[SEARCH_QUERY_CAPACITY];
        if (text && strchr(text, '\r')) {
            size_t i, n = 0;
            for (i = 0; text[i] && n + 1 < sizeof filtered; i++)
                if (text[i] != '\r')
                    filtered[n++] = text[i];
            filtered[n] = '\0';
            /* Do not insert a partially copied UTF-8 event. */
            text = text[i] ? NULL : filtered;
        }
        if (search_insert(&s->search, text))
            search_navigate(&s->search, &s->term, 0);
        session_clear_composing(s);
        app->swallow_text = false;
        app->needs_redraw = true;
        return;
    }
    if (hints_text(app, event->text) || copy_mode_text(app, event->text)) {
        session_clear_composing(s);
        app->swallow_text = false;
        return;
    }
    if (app->swallow_text) {
        app->swallow_text = false;
        session_clear_composing(s);
        return;
    }
    app->cursor_lit = true;
    cursor_fx_note_activity(&app->cursor_fx, SDL_GetTicks());
    session_send_text(s, event->text);
    /* A commit ends the composition. */
    session_clear_composing(s);
}

/* Uncommitted IME text. Empty text means the composition was cancelled, so
 * the session forgets it; anything else is kept for the frame and drawn at
 * the cursor until the commit event above clears it. */
void input_handle_text_editing(App *app, const SDL_TextEditingEvent *event)
{
    Session *s = app_active_session(app);

    if (!s)
        return;
    app->swallow_text = false;
    session_set_composing(s, event->text);
    app->needs_redraw = true;
}

/* ------------------------------------------------------------------------- */
/* Pointer, mouse shape, autoscroll and focus                                 */
/* ------------------------------------------------------------------------- */

/* The cell under a pointer position, or false when the position is not on
 * the grid. The drag strip and the resize borders are app chrome: a click
 * there is not a click on text. */
static bool cell_at(const App *app, float x, float y, int *out_x, int *out_y)
{
    int column;
    int row;

    if (x < (float)app->grid_left || y < (float)app->grid_top)
        return false;
    column = (int)((x - app->grid_left) / (float)app->glyphs.cell_width);
    row = (int)((y - app->grid_top) / (float)app->glyphs.cell_height);
    if (column < 0 || row < 0 || column >= app->columns || row >= app->rows)
        return false;
    /* IP-102: folded output moves rows; map what is seen to the grid. */
    row = blocks_ui_viewport_row(app, row);
    if (row < 0)
        return false;
    *out_x = column;
    *out_y = row;
    return true;
}

/* The same, but clamped to the grid: a drag that leaves the window keeps
 * extending the selection to the last row instead of freezing. */
static void cell_clamped(const App *app, float x, float y, int *out_x,
                         int *out_y)
{
    int column = (int)((x - app->grid_left) / (float)app->glyphs.cell_width);
    int row = (int)((y - app->grid_top) / (float)app->glyphs.cell_height);

    if (column < 0)
        column = 0;
    if (row < 0)
        row = 0;
    if (column > app->columns - 1)
        column = app->columns - 1;
    if (row > app->rows - 1)
        row = app->rows - 1;
    {
        int mapped = blocks_ui_viewport_row(app, row);

        if (mapped >= 0)
            row = mapped;
    }
    *out_x = column;
    *out_y = row;
}

static GhosttyMouseButton mouse_button_for(Uint8 button)
{
    switch (button) {
    case SDL_BUTTON_LEFT:   return GHOSTTY_MOUSE_BUTTON_LEFT;
    case SDL_BUTTON_MIDDLE: return GHOSTTY_MOUSE_BUTTON_MIDDLE;
    case SDL_BUTTON_RIGHT:  return GHOSTTY_MOUSE_BUTTON_RIGHT;
    case SDL_BUTTON_X1:     return GHOSTTY_MOUSE_BUTTON_FOUR;
    case SDL_BUTTON_X2:     return GHOSTTY_MOUSE_BUTTON_FIVE;
    default:                return GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    }
}

/* SDL reports modifiers on key events only; a pointer event needs the
 * current state. */
static SDL_Keymod mouse_modifiers(void)
{
    return SDL_GetModState();
}

/* Whether the pointer belongs to the program. A program that asked for
 * mouse tracking gets it; holding Shift takes it back for the app, which
 * is how every terminal keeps selection and scrollback reachable. */
static bool pointer_belongs_to_shell(Session *s, SDL_Keymod modifiers)
{
    if (modifiers & SDL_KMOD_SHIFT)
        return false;
    return term_mouse_tracking(&s->term);
}

static void report_mouse(Session *s, GhosttyMouseAction action,
                         GhosttyMouseButton button, SDL_Keymod modifiers,
                         float x, float y)
{
    uint8_t encoded[128];
    size_t bytes;

    bytes = term_encode_mouse(&s->term, action, button,
                              ghostty_modifiers_for(modifiers), x, y,
                              encoded, sizeof encoded);
    session_send(s, encoded, bytes);
}

/* OSC 22 asks for a shape by name; SDL has a system cursor for each of the
 * ones a terminal ever gets asked for. Anything unknown is the default,
 * because a wrong arrow is better than a wrong resize double-arrow. */
static SDL_SystemCursor cursor_for_shape(GhosttyMouseShape shape)
{
    switch (shape) {
    case GHOSTTY_MOUSE_SHAPE_TEXT:            return SDL_SYSTEM_CURSOR_TEXT;
    case GHOSTTY_MOUSE_SHAPE_POINTER:         return SDL_SYSTEM_CURSOR_POINTER;
    case GHOSTTY_MOUSE_SHAPE_WAIT:            return SDL_SYSTEM_CURSOR_WAIT;
    case GHOSTTY_MOUSE_SHAPE_PROGRESS:        return SDL_SYSTEM_CURSOR_PROGRESS;
    case GHOSTTY_MOUSE_SHAPE_CROSSHAIR:       return SDL_SYSTEM_CURSOR_CROSSHAIR;
    case GHOSTTY_MOUSE_SHAPE_NOT_ALLOWED:     return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
    case GHOSTTY_MOUSE_SHAPE_MOVE:            return SDL_SYSTEM_CURSOR_MOVE;
    case GHOSTTY_MOUSE_SHAPE_N_RESIZE:        return SDL_SYSTEM_CURSOR_N_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_S_RESIZE:        return SDL_SYSTEM_CURSOR_S_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_E_RESIZE:        return SDL_SYSTEM_CURSOR_E_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_W_RESIZE:        return SDL_SYSTEM_CURSOR_W_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_NE_RESIZE:       return SDL_SYSTEM_CURSOR_NE_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_NW_RESIZE:       return SDL_SYSTEM_CURSOR_NW_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_SE_RESIZE:       return SDL_SYSTEM_CURSOR_SE_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_SW_RESIZE:       return SDL_SYSTEM_CURSOR_SW_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_EW_RESIZE:       return SDL_SYSTEM_CURSOR_EW_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_NS_RESIZE:       return SDL_SYSTEM_CURSOR_NS_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_NESW_RESIZE:     return SDL_SYSTEM_CURSOR_NESW_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_NWSE_RESIZE:     return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
    case GHOSTTY_MOUSE_SHAPE_VERTICAL_TEXT:   return SDL_SYSTEM_CURSOR_TEXT;
    default:                                  return SDL_SYSTEM_CURSOR_DEFAULT;
    }
}

/* The program asked for a shape; make it the window's cursor. Called on
 * motion because that is the only moment a shape can have changed under
 * the pointer. */
static void apply_mouse_shape(App *app)
{
    Session *s = app_active_session(app);
    GhosttyMouseShape shape;
    SDL_Cursor *cursor;

    if (app->ui_layout) {
        bool override = false;
        SDL_SystemCursor ui_cur = ui_layout_cursor(app->ui_layout, &override);
        if (override) {
            cursor = SDL_CreateSystemCursor(ui_cur);
            if (cursor && SDL_SetCursor(cursor)) {
                if (app->cursor)
                    SDL_DestroyCursor(app->cursor);
                app->cursor = cursor;
                app->shape = (GhosttyMouseShape)-1;
            } else if (cursor) {
                SDL_DestroyCursor(cursor);
            }
            return;
        }
    }

    if (!s || !term_mouse_shape(&s->term, &shape))
        return;
    if (app->cursor && shape == app->shape)
        return;
    app->shape = shape;

    cursor = SDL_CreateSystemCursor(cursor_for_shape(shape));
    if (!cursor)
        return;
    if (!SDL_SetCursor(cursor)) {
        SDL_DestroyCursor(cursor);
        return;
    }
    if (app->cursor)
        SDL_DestroyCursor(app->cursor);
    app->cursor = cursor;
}

/* SDL's cursor is process-wide, so leaving the window has to hand the
 * pointer back to the system or the whole desktop keeps the terminal's
 * shape. */
void input_reset_mouse_shape(App *app)
{
    SDL_Cursor *system_default = SDL_GetDefaultCursor();
    app->link_click_consumed = false;
    if (app->link_pointer_valid) {
        app->link_pointer_valid = false;
        app->needs_redraw = true;
    }

    if (!app->cursor)
        return;
    if (system_default)
        SDL_SetCursor(system_default);
    SDL_DestroyCursor(app->cursor);
    app->cursor = NULL;
    app->shape = GHOSTTY_MOUSE_SHAPE_DEFAULT;
}

/* A drag that reaches the last row keeps pulling history in, so a
 * selection longer than the screen is possible without letting go. */
static Uint32 SDLCALL on_autoscroll_timer(void *userdata, SDL_TimerID timer_id,
                                          Uint32 interval)
{
    SDL_Event event;

    (void)userdata;
    (void)timer_id;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_AUTOSCROLL;
    SDL_PushEvent(&event);
    return interval;
}

void input_autoscroll_start(App *app, int direction)
{
    Session *s = app_active_session(app);

    if (!s)
        direction = 0;
    if (s && s->autoscroll == direction && app->autoscroll_timer)
        return;
    if (s)
        s->autoscroll = direction;
    if (direction == 0) {
        if (app->autoscroll_timer) {
            SDL_RemoveTimer(app->autoscroll_timer);
            app->autoscroll_timer = 0;
        }
        return;
    }
    if (!app->autoscroll_timer)
        app->autoscroll_timer = SDL_AddTimer(AUTOSCROLL_INTERVAL_MS,
                                             on_autoscroll_timer, app);
}

void input_autoscroll_tick(App *app)
{
    Session *s = app_active_session(app);

    if (!s || s->autoscroll == 0 || !s->select.dragging)
        return;
    term_scroll_rows(&s->term, s->autoscroll > 0 ? AUTOSCROLL_ROWS
                                                 : -AUTOSCROLL_ROWS);
    /* The focus end is the edge row that is now under the pointer. */
    s->select.focus_y = s->autoscroll > 0 ? app->rows - 1 : 0;
    s->select.moved = true;
    session_selection_update(s);
    app->needs_redraw = true;
}

static bool ui_mouse_button(App *app, const SDL_MouseButtonEvent *event,
                            SDL_Keymod modifiers)
{
    if (!app->ui_layout ||
        !ui_layout_handle_mouse_button(app, app->ui_layout,
                                       event->x * app->display_scale,
                                       event->y * app->display_scale,
                                       event->down, event->button, event->clicks,
                                       (uint16_t)modifiers))
        return false;
    if (ui_layout_consume_pending_pty_refit(app->ui_layout))
        app_refit_layout(app);
    app->needs_redraw = true;
    return true;
}

static void selection_button_up(App *app, Session *s)
{
    input_autoscroll_start(app, 0);
    if (!s->select.dragging)
        return;
    term_selection_drag_end(&s->term);
    s->select.dragging = false;
    /* A click that never moved selects nothing: it only clears. */
    if (!s->select.moved && s->select.mode == SELECT_CELLS) {
        term_selection_clear(&s->term);
        app->needs_redraw = true;
    } else if (s->select.moved && app->settings.copy_on_select) {
        session_copy_selection(s);
    }
}

static void mouse_button_up(App *app, Session *s,
                            const SDL_MouseButtonEvent *event,
                            SDL_Keymod modifiers)
{
    bool left = event->button == SDL_BUTTON_LEFT;
    GhosttyMouseButton button = mouse_button_for(event->button);
    SDL_MouseButtonFlags mask = button == GHOSTTY_MOUSE_BUTTON_UNKNOWN
                              ? 0 : SDL_BUTTON_MASK(event->button);

    if (left && app->drag_divider) {
        app_finish_divider_drag(app);
        return;
    }
    if (left && app->link_click_consumed) {
        app->link_click_consumed = false;
        return;
    }

    /* Finish the terminal gesture before any panel hit test can consume
     * the release. A change of modifiers does not change its owner. */
    if (s->mouse_held & mask) {
        report_mouse(s, GHOSTTY_MOUSE_ACTION_RELEASE, button, modifiers,
                     event->x, event->y);
        s->mouse_held &= ~mask;
        term_set_mouse_button(&s->term, s->mouse_held != 0);
    } else if (left && s->bar_drag) {
        s->bar_drag = false;
    } else if (left && (s->select.dragging || s->autoscroll != 0)) {
        selection_button_up(app, s);
    } else if (s->search.mouse_down) {
        s->search.mouse_down = false;
        return;
    }

    /* Clay also observes the left button's state. When the panel owns that
     * button, this finishes the sash drag even outside the panel. */
    if (left)
        ui_mouse_button(app, event, modifiers);
}

void input_handle_mouse_button(App *app, const SDL_MouseButtonEvent *event)
{
    Session *s = app_active_session(app);
    SDL_Keymod modifiers = mouse_modifiers();
    ScrollBar bar;
    int pixel_width = 0;
    int pixel_height = 0;
    int cx = 0;
    int cy = 0;
    int title_button;
    int tab_index = -1;
    bool tab_close = false;
    bool tab_new = false;
    bool inside;

    if (!s)
        return;
    if (!event->down) {
        if (tab_ui_mouse_up(app, event))
            return;
        mouse_button_up(app, s, event, modifiers);
        return;
    }
    if (palette_ui_mouse_down(app, event->x, event->y))
        return;
    if (event->button == SDL_BUTTON_LEFT && approvals_ui_mouse_down(app, event->x, event->y))
        return;
    if (event->button == SDL_BUTTON_LEFT && blocks_ui_mouse_down(app, event->x, event->y))
        return;

    /* The title bar is above the grid and owns its own clicks. */
    if (event->button == SDL_BUTTON_LEFT &&
        chrome_title_button_at(app, event->x, event->y, &title_button)) {
        chrome_title_button_action(app, title_button);
        return;
    }

    /* Tab strip clicks (switch, close, '+', drag, rename, the menu) and the
     * open tab menu (IP-202). */
    (void)tab_index;
    (void)tab_close;
    (void)tab_new;
    if (tab_ui_mouse_down(app, event))
        return;
    if (!s->mouse_held && !s->select.dragging && !s->bar_drag) {
        int hit = chrome_search_hit(app, event->x, event->y);
        if (hit != CHROME_SEARCH_NONE) {
            s->search.mouse_down = true;
            if (event->button == SDL_BUTTON_LEFT) {
                switch (hit) {
                case CHROME_SEARCH_CASE:
                    s->search.case_sensitive = !s->search.case_sensitive;
                    search_invalidate(&s->search);
                    search_navigate(&s->search, &s->term, 0);
                    break;
                case CHROME_SEARCH_REGEX:
                    s->search.regex = !s->search.regex;
                    search_invalidate(&s->search);
                    search_navigate(&s->search, &s->term, 0);
                    break;
                case CHROME_SEARCH_PREV:
                    search_navigate(&s->search, &s->term, -1);
                    break;
                case CHROME_SEARCH_NEXT:
                    search_navigate(&s->search, &s->term, 1);
                    break;
                case CHROME_SEARCH_CLOSE:
                    s->search.open = false;
                    session_clear_composing(s);
                    break;
                default:
                    break;
                }
                app->needs_redraw = true;
            }
            return;
        }
    }
    if (ui_mouse_button(app, event, modifiers))
        return;
    if (!s->mouse_held && !s->select.dragging && !s->bar_drag) {
        Tab *tab = layout_active_tab(&app->layout);
        int px = (int)(event->x * app->display_scale);
        int py = (int)(event->y * app->display_scale);
        SplitNode *divider = event->button == SDL_BUTTON_LEFT
            && (!app->mux || app->mux_controller) ? layout_divider_at(tab, px, py, 2) : NULL;
        if (divider) {
            app->drag_divider = divider;
            app->drag_ratio = divider->ratio;
            app->drag_origin = divider->dir == SPLIT_LEFT_RIGHT ? (float)px : (float)py;
            app->drag_extent = divider->div_span;
            return;
        }
        Pane *pane = layout_pane_at(&app->layout, tab, px, py);
        if (pane && pane->session != s) {
            app_focus_pane(app, pane->id);
            s = pane->session;
        }
    }

    /* The bar comes first: it is outside the grid, so a program that owns
     * the pointer still cannot swallow the only control that reaches the
     * top of the scrollback without the keyboard. */
    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    chrome_scrollbar_geometry(app, &bar);
    if (event->button == SDL_BUTTON_LEFT && !s->select.dragging &&
        chrome_scrollbar_hit(&bar, event->x, event->y, (float)pixel_width)) {
        chrome_scrollbar_press(app, &bar, event->y);
        return;
    }

    inside = cell_at(app, event->x, event->y, &cx, &cy);
    if (inside && event->button == SDL_BUTTON_LEFT &&
        (modifiers & SDL_KMOD_CTRL) && !s->select.dragging &&
        !s->mouse_held && !pointer_belongs_to_shell(s, modifiers)) {
        Hyperlink link;
        if (hyperlink_at(&s->term, cx, cy, &link)) {
            app->link_click_consumed = true;
            hyperlink_open(link.uri);
            return;
        }
        if (pathlink_open_at(app, s, cx, cy)) {
            app->link_click_consumed = true;
            return;
        }
    }

    if (pointer_belongs_to_shell(s, modifiers)) {
        GhosttyMouseButton button = mouse_button_for(event->button);
        if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN || (!inside && !s->mouse_held))
            return;
        s->mouse_held |= SDL_BUTTON_MASK(event->button);
        term_set_mouse_button(&s->term, true);
        report_mouse(s, GHOSTTY_MOUSE_ACTION_PRESS, button, modifiers,
                     event->x, event->y);
        return;
    }

    if (event->button != SDL_BUTTON_LEFT || !inside)
        return;

    s->select.dragging = true;
    s->select.moved = false;
    s->select.rectangle = (modifiers & SDL_KMOD_ALT) != 0;
    s->select.anchor_x = cx;
    s->select.anchor_y = cy;
    s->select.focus_x = cx;
    s->select.focus_y = cy;
    /* Click count decides the gesture: one click selects cells, two a
     * word, three a line. */
    if (event->clicks >= 3)
        s->select.mode = SELECT_LINES;
    else if (event->clicks == 2)
        s->select.mode = SELECT_WORDS;
    else
        s->select.mode = SELECT_CELLS;

    /* The anchor is tracked from here on: output arriving while the
     * button is held moves it with the text it named. */
    term_selection_drag_start(&s->term, cx, cy);
    if (s->select.mode == SELECT_CELLS)
        term_selection_clear(&s->term);
    else
        session_selection_update(s);
    app->needs_redraw = true;
}

void input_handle_mouse_motion(App *app, const SDL_MouseMotionEvent *event)
{
    Session *s = app_active_session(app);
    /* SDL does not carry the modifier state on motion events. */
    SDL_Keymod modifiers = mouse_modifiers();
    int cx = 0;
    int cy = 0;
    bool inside;

    if (!s)
        return;
    tab_ui_mouse_motion(app, event->x, event->y);
    if (app->tab_ui.dragging)
        return;
    if (app->drag_divider) {
        SplitNode *divider = app->drag_divider;
        float pos = (divider->dir == SPLIT_LEFT_RIGHT ? event->x : event->y) * app->display_scale;
        float ratio = SDL_clamp(app->drag_ratio + (pos - app->drag_origin) / app->drag_extent,
                                LAYOUT_MIN_RATIO, LAYOUT_MAX_RATIO);
        if (divider->ratio != ratio) {
            divider->ratio = ratio;
            app_refit_layout(app);
        }
        return;
    }
    if (app->ui_layout) {
        bool need_refit = false;
        bool dragging_sash = ui_layout_handle_mouse_motion(
            app, app->ui_layout,
            event->x * app->display_scale,
            event->y * app->display_scale,
            (event->state & SDL_BUTTON_LMASK) != 0,
            &need_refit);
        if (need_refit && ui_layout_consume_pending_pty_refit(app->ui_layout))
            app_refit_layout(app);
        if (dragging_sash) {
            apply_mouse_shape(app);
            app->needs_redraw = true;
            return;
        }
    }
    {
        int old_x = 0, old_y = 0, new_x = 0, new_y = 0;
        bool old_inside = app->link_pointer_valid &&
            cell_at(app, app->link_pointer_x, app->link_pointer_y, &old_x, &old_y);
        bool new_inside = cell_at(app, event->x, event->y, &new_x, &new_y);
        int old_hit = app->link_pointer_valid
            ? chrome_search_hit(app, app->link_pointer_x, app->link_pointer_y) : 0;
        int new_hit = chrome_search_hit(app, event->x, event->y);
        if (old_inside != new_inside || old_x != new_x || old_y != new_y ||
            old_hit != new_hit) {
            Hyperlink link;
            bool old_has = false;
            bool new_has = false;
            int old_sx = 0, old_sy = 0, old_ex = 0, old_ey = 0;

            if (old_inside && old_hit == CHROME_SEARCH_NONE &&
                hyperlink_at(&s->term, old_x, old_y, &link)) {
                old_has = true;
                old_sx = link.start_x;
                old_sy = link.start_y;
                old_ex = link.end_x;
                old_ey = link.end_y;
            }
            if (new_inside && new_hit == CHROME_SEARCH_NONE &&
                hyperlink_at(&s->term, new_x, new_y, &link)) {
                new_has = true;
            }
            if (old_has != new_has ||
                (new_has && (old_sx != link.start_x || old_sy != link.start_y ||
                             old_ex != link.end_x || old_ey != link.end_y))) {
                app->needs_redraw = true;
            }
        }
        /* IP-102: the hover buttons follow the block under the pointer. */
        if (s->term.blocks.count > 0 && (old_inside != new_inside || old_y != new_y))
            app->needs_redraw = true;
        app->link_pointer_x = event->x;
        app->link_pointer_y = event->y;
        app->link_pointer_valid = true;
    }
    inside = cell_at(app, event->x, event->y, &cx, &cy);

    chrome_update_title_hover(app, event->x, event->y);
    chrome_update_tab_hover(app, event->x, event->y);

    /* OSC 22 only says what the shape should be; the only moment it can
     * matter is when the pointer moves over the grid. */
    apply_mouse_shape(app);

    if (s->bar_drag) {
        ScrollBar bar;

        chrome_scrollbar_geometry(app, &bar);
        if (bar.visible)
            term_scroll_row(&s->term,
                            (uint32_t)chrome_scrollbar_row_at(&bar, event->y));
        app->needs_redraw = true;
        return;
    }
    if (!s->mouse_held && !s->select.dragging &&
        chrome_search_hit(app, event->x, event->y) != CHROME_SEARCH_NONE)
        return;


    if (pointer_belongs_to_shell(s, modifiers)) {
        if (inside || s->mouse_held)
            report_mouse(s, GHOSTTY_MOUSE_ACTION_MOTION,
                         GHOSTTY_MOUSE_BUTTON_UNKNOWN, modifiers,
                         event->x, event->y);
        return;
    }

    if (!s->select.dragging)
        return;

    /* A drag at the first or last row keeps pulling rows in from history,
     * so a selection longer than the screen needs no second gesture. */
    if (event->y < (float)app->grid_top)
        input_autoscroll_start(app, -1);
    else if (event->y >= (float)(app->grid_top +
                                 app->rows * app->glyphs.cell_height))
        input_autoscroll_start(app, 1);
    else
        input_autoscroll_start(app, 0);

    cell_clamped(app, event->x, event->y, &cx, &cy);
    if (cx == s->select.focus_x && cy == s->select.focus_y)
        return;
    s->select.moved = true;
    s->select.focus_x = cx;
    s->select.focus_y = cy;
    session_selection_update(s);
    app->needs_redraw = true;
}

void input_handle_mouse_wheel(App *app, const SDL_MouseWheelEvent *event)
{
    Session *s = app_active_session(app);
    SDL_Keymod modifiers = mouse_modifiers();
    float ticks = event->integer_y != 0 ? (float)event->integer_y
                                        : event->y;
    intptr_t delta;

    if (!s || ticks == 0.0f)
        return;
    if (app->ui_layout &&
        ui_layout_handle_mouse_wheel(app, app->ui_layout,
                                     event->mouse_x * app->display_scale,
                                     event->mouse_y * app->display_scale,
                                     event->x, event->y)) {
        app->needs_redraw = true;
        return;
    }
    if (event->direction == SDL_MOUSEWHEEL_FLIPPED)
        ticks = -ticks;
    /* Scrolling up (positive, away from the user) shows older lines, which
     * is a negative row delta. */
    delta = (ticks > 0.0f ? -1 : 1) * SCROLL_ROWS_PER_NOTCH;

    /* A program that tracks the mouse gets the wheel as button 4/5 presses
     * unless it enabled alternate scroll, in which case the encoder
     * produces nothing and the wheel scrolls the viewport. */
    if (chrome_search_hit(app, event->mouse_x, event->mouse_y) == CHROME_SEARCH_NONE &&
        pointer_belongs_to_shell(s, modifiers)) {
        GhosttyMouseButton button = ticks > 0.0f ? GHOSTTY_MOUSE_BUTTON_FOUR
                                                 : GHOSTTY_MOUSE_BUTTON_FIVE;
        uint8_t encoded[128];
        size_t bytes;

        bytes = term_encode_mouse(&s->term, GHOSTTY_MOUSE_ACTION_PRESS,
                                  button, ghostty_modifiers_for(modifiers),
                                  event->mouse_x, event->mouse_y,
                                  encoded, sizeof encoded);
        if (bytes > 0) {
            /* The program scrolls by redrawing other text into the same
             * cells, so a selection there would mark text it never named. */
            if (!s->select.dragging && term_selection_has(&s->term)) {
                term_selection_clear(&s->term);
                app->needs_redraw = true;
            }
            session_send(s, encoded, bytes);
            bytes = term_encode_mouse(&s->term, GHOSTTY_MOUSE_ACTION_RELEASE,
                                      button,
                                      ghostty_modifiers_for(modifiers),
                                      event->mouse_x, event->mouse_y,
                                      encoded, sizeof encoded);
            session_send(s, encoded, bytes);
            return;
        }
    }

    term_scroll_rows(&s->term, delta);
    app->needs_redraw = true;
}

/* Focus reporting (mode 1004): programs that draw a status line or watch
 * for a remote shell want to know when the window comes and goes. */
void input_handle_focus(App *app, bool gained)
{
    Session *s = app_active_session(app);
    uint8_t encoded[32];
    size_t bytes;

    app->swallow_text = false;
    app->needs_redraw = true;
    if (app->lua_render) {
        lua_render_invalidate(app->lua_render);
        if (app->lua &&
            (lua_engine_has_hook(app->lua, LUA_HOOK_RENDER_BACKGROUND) ||
             lua_engine_has_hook(app->lua, LUA_HOOK_RENDER_OVERLAY)))
            app->needs_redraw = true;
    }
    if (!s || !term_focus_reporting(&s->term))
        return;
    bytes = term_encode_focus(&s->term, gained, encoded, sizeof encoded);
    session_send(s, encoded, bytes);
}
