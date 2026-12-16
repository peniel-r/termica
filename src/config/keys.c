/*
 * termica - configurable key bindings. See keys.h.
 */
#include "keys.h"

#include <string.h>

#include <SDL3/SDL_stdinc.h>

typedef struct NamedScancode {
    const char  *name;
    SDL_Scancode scancode;
} NamedScancode;

static const NamedScancode KEY_NAMES[] = {
    { "a",            SDL_SCANCODE_A },
    { "b",            SDL_SCANCODE_B },
    { "c",            SDL_SCANCODE_C },
    { "d",            SDL_SCANCODE_D },
    { "e",            SDL_SCANCODE_E },
    { "f",            SDL_SCANCODE_F },
    { "g",            SDL_SCANCODE_G },
    { "h",            SDL_SCANCODE_H },
    { "i",            SDL_SCANCODE_I },
    { "j",            SDL_SCANCODE_J },
    { "k",            SDL_SCANCODE_K },
    { "l",            SDL_SCANCODE_L },
    { "m",            SDL_SCANCODE_M },
    { "n",            SDL_SCANCODE_N },
    { "o",            SDL_SCANCODE_O },
    { "p",            SDL_SCANCODE_P },
    { "q",            SDL_SCANCODE_Q },
    { "r",            SDL_SCANCODE_R },
    { "s",            SDL_SCANCODE_S },
    { "t",            SDL_SCANCODE_T },
    { "u",            SDL_SCANCODE_U },
    { "v",            SDL_SCANCODE_V },
    { "w",            SDL_SCANCODE_W },
    { "x",            SDL_SCANCODE_X },
    { "y",            SDL_SCANCODE_Y },
    { "z",            SDL_SCANCODE_Z },
    { "0",            SDL_SCANCODE_0 },
    { "1",            SDL_SCANCODE_1 },
    { "2",            SDL_SCANCODE_2 },
    { "3",            SDL_SCANCODE_3 },
    { "4",            SDL_SCANCODE_4 },
    { "5",            SDL_SCANCODE_5 },
    { "6",            SDL_SCANCODE_6 },
    { "7",            SDL_SCANCODE_7 },
    { "8",            SDL_SCANCODE_8 },
    { "9",            SDL_SCANCODE_9 },
    { "f1",           SDL_SCANCODE_F1 },
    { "f2",           SDL_SCANCODE_F2 },
    { "f3",           SDL_SCANCODE_F3 },
    { "f4",           SDL_SCANCODE_F4 },
    { "f5",           SDL_SCANCODE_F5 },
    { "f6",           SDL_SCANCODE_F6 },
    { "f7",           SDL_SCANCODE_F7 },
    { "f8",           SDL_SCANCODE_F8 },
    { "f9",           SDL_SCANCODE_F9 },
    { "f10",          SDL_SCANCODE_F10 },
    { "f11",          SDL_SCANCODE_F11 },
    { "f12",          SDL_SCANCODE_F12 },
    { "up",           SDL_SCANCODE_UP },
    { "down",         SDL_SCANCODE_DOWN },
    { "left",         SDL_SCANCODE_LEFT },
    { "right",        SDL_SCANCODE_RIGHT },
    { "home",         SDL_SCANCODE_HOME },
    { "end",          SDL_SCANCODE_END },
    { "pageup",       SDL_SCANCODE_PAGEUP },
    { "pgup",         SDL_SCANCODE_PAGEUP },
    { "pagedown",     SDL_SCANCODE_PAGEDOWN },
    { "pgdn",         SDL_SCANCODE_PAGEDOWN },
    { "insert",       SDL_SCANCODE_INSERT },
    { "delete",       SDL_SCANCODE_DELETE },
    { "del",          SDL_SCANCODE_DELETE },
    { "backspace",    SDL_SCANCODE_BACKSPACE },
    { "tab",          SDL_SCANCODE_TAB },
    { "enter",        SDL_SCANCODE_RETURN },
    { "return",       SDL_SCANCODE_RETURN },
    { "escape",       SDL_SCANCODE_ESCAPE },
    { "esc",          SDL_SCANCODE_ESCAPE },
    { "space",        SDL_SCANCODE_SPACE },
    { "minus",        SDL_SCANCODE_MINUS },
    { "-",            SDL_SCANCODE_MINUS },
    { "equals",       SDL_SCANCODE_EQUALS },
    { "equal",        SDL_SCANCODE_EQUALS },
    { "=",            SDL_SCANCODE_EQUALS },
    { "plus",         SDL_SCANCODE_EQUALS },
    { "+",            SDL_SCANCODE_EQUALS },
    { "kpplus",       SDL_SCANCODE_KP_PLUS },
    { "kpminus",      SDL_SCANCODE_KP_MINUS },
    { "kp0",          SDL_SCANCODE_KP_0 },
    { "kp1",          SDL_SCANCODE_KP_1 },
    { "kp2",          SDL_SCANCODE_KP_2 },
    { "kp3",          SDL_SCANCODE_KP_3 },
    { "kp4",          SDL_SCANCODE_KP_4 },
    { "kp5",          SDL_SCANCODE_KP_5 },
    { "kp6",          SDL_SCANCODE_KP_6 },
    { "kp7",          SDL_SCANCODE_KP_7 },
    { "kp8",          SDL_SCANCODE_KP_8 },
    { "kp9",          SDL_SCANCODE_KP_9 },
    { "leftbracket",  SDL_SCANCODE_LEFTBRACKET },
    { "[",            SDL_SCANCODE_LEFTBRACKET },
    { "rightbracket", SDL_SCANCODE_RIGHTBRACKET },
    { "]",            SDL_SCANCODE_RIGHTBRACKET },
    { "backslash",    SDL_SCANCODE_BACKSLASH },
    { "semicolon",    SDL_SCANCODE_SEMICOLON },
    { "apostrophe",   SDL_SCANCODE_APOSTROPHE },
    { "grave",        SDL_SCANCODE_GRAVE },
    { "comma",        SDL_SCANCODE_COMMA },
    { "period",       SDL_SCANCODE_PERIOD },
    { "slash",        SDL_SCANCODE_SLASH },
};

typedef struct NamedAction {
    const char *name;
    KeyAction   action;
    const char *label;   /* shown in the command palette */
} NamedAction;

static const NamedAction ACTION_NAMES[] = {
    { "none",             KEY_ACTION_NONE, "" },
    { "copy",             KEY_ACTION_COPY, "Copy the selection" },
    { "paste",            KEY_ACTION_PASTE, "Paste" },
    { "scroll_up",        KEY_ACTION_SCROLL_UP, "Scroll up one line" },
    { "scroll_down",      KEY_ACTION_SCROLL_DOWN, "Scroll down one line" },
    { "scroll_page_up",   KEY_ACTION_SCROLL_PAGE_UP, "Scroll up one page" },
    { "scroll_page_down", KEY_ACTION_SCROLL_PAGE_DOWN, "Scroll down one page" },
    { "scroll_top",       KEY_ACTION_SCROLL_TOP, "Scroll to the top" },
    { "scroll_bottom",    KEY_ACTION_SCROLL_BOTTOM, "Scroll to the bottom" },
    { "opacity_up",       KEY_ACTION_OPACITY_UP, "Increase window opacity" },
    { "opacity_down",     KEY_ACTION_OPACITY_DOWN, "Decrease window opacity" },
    { "cycle_backdrop",   KEY_ACTION_CYCLE_BACKDROP, "Next window backdrop" },
    { "cycle_theme",      KEY_ACTION_CYCLE_THEME, "Next theme" },
    { "font_size_up",     KEY_ACTION_FONT_SIZE_UP, "Increase font size" },
    { "font_size_down",   KEY_ACTION_FONT_SIZE_DOWN, "Decrease font size" },
    { "font_size_reset",  KEY_ACTION_FONT_SIZE_RESET, "Reset font size" },
    { "new_tab",          KEY_ACTION_NEW_TAB, "New tab" },
    { "close_tab",        KEY_ACTION_CLOSE_TAB, "Close tab" },
    { "reopen_tab",       KEY_ACTION_REOPEN_TAB, "Reopen closed tab" },
    { "duplicate_tab",    KEY_ACTION_DUPLICATE_TAB, "Duplicate tab" },
    { "new_tab_here",     KEY_ACTION_NEW_TAB_HERE, "New tab in this folder" },
    { "next_attention",   KEY_ACTION_NEXT_ATTENTION, "Go to the pane that needs attention" },
    { "save_scrollback",  KEY_ACTION_SAVE_SCROLLBACK, "Save scrollback to a file" },
    { "copy_scrollback",  KEY_ACTION_COPY_SCROLLBACK, "Copy scrollback" },
    { "theme_picker",     KEY_ACTION_THEME_PICKER, "Choose a theme" },
    { "next_tab",         KEY_ACTION_NEXT_TAB, "Next tab" },
    { "prev_tab",         KEY_ACTION_PREV_TAB, "Previous tab" },
    { "toggle_tab_bar",   KEY_ACTION_TOGGLE_TAB_BAR, "Show or hide the tab bar" },
    { "toggle_zen_mode",  KEY_ACTION_TOGGLE_ZEN_MODE, "Toggle zen mode" },
    { "search",           KEY_ACTION_SEARCH, "Find in scrollback" },
    { "quit",             KEY_ACTION_QUIT, "Quit" },
    { "split_right",       KEY_ACTION_SPLIT_RIGHT, "Split pane right" },
    { "split_down",        KEY_ACTION_SPLIT_DOWN, "Split pane down" },
    { "close_pane",        KEY_ACTION_PANE_CLOSE, "Close pane" },
    { "focus_pane_left",   KEY_ACTION_PANE_FOCUS_LEFT, "Focus the pane to the left" },
    { "focus_pane_right",  KEY_ACTION_PANE_FOCUS_RIGHT, "Focus the pane to the right" },
    { "focus_pane_up",     KEY_ACTION_PANE_FOCUS_UP, "Focus the pane above" },
    { "focus_pane_down",   KEY_ACTION_PANE_FOCUS_DOWN, "Focus the pane below" },
    { "resize_pane_left",  KEY_ACTION_PANE_RESIZE_LEFT, "Move the divider left" },
    { "resize_pane_right", KEY_ACTION_PANE_RESIZE_RIGHT, "Move the divider right" },
    { "resize_pane_up",    KEY_ACTION_PANE_RESIZE_UP, "Move the divider up" },
    { "resize_pane_down",  KEY_ACTION_PANE_RESIZE_DOWN, "Move the divider down" },
    { "swap_pane_next",    KEY_ACTION_PANE_SWAP_NEXT, "Swap with the next pane" },
    { "swap_pane_prev",    KEY_ACTION_PANE_SWAP_PREV, "Swap with the previous pane" },
    { "toggle_pane_zoom",  KEY_ACTION_PANE_ZOOM, "Zoom or unzoom the pane" },
    { "new_workspace",    KEY_ACTION_WORKSPACE_NEW, "New workspace" },
    { "next_workspace",   KEY_ACTION_WORKSPACE_NEXT, "Next workspace" },
    { "prev_workspace",   KEY_ACTION_WORKSPACE_PREV, "Previous workspace" },
    { "save_session",     KEY_ACTION_SESSION_SAVE, "Save the session" },
    { "restore_session",  KEY_ACTION_SESSION_RESTORE, "Restore the saved session" },
    { "command_palette",  KEY_ACTION_COMMAND_PALETTE, "Open the command palette" },
    { "copy_mode",        KEY_ACTION_COPY_MODE, "Select text with the keyboard (copy mode)" },
    { "hints",            KEY_ACTION_HINTS, "Label links, paths and hashes to copy or open" },
    { "prev_prompt",      KEY_ACTION_PREV_PROMPT, "Jump to the previous prompt" },
    { "next_prompt",      KEY_ACTION_NEXT_PROMPT, "Jump to the next prompt" },
    { "copy_last_command", KEY_ACTION_COPY_LAST_COMMAND, "Copy the last command" },
    { "copy_last_output", KEY_ACTION_COPY_LAST_OUTPUT, "Copy the last command's output" },
    { "copy_last_failure", KEY_ACTION_COPY_LAST_FAILURE, "Copy the last failed command and its output" },
    { "rerun_last_command", KEY_ACTION_RERUN_LAST_COMMAND, "Run the last command again" },
    { "fold_successful",  KEY_ACTION_FOLD_SUCCESSFUL, "Fold the output of successful commands" },
    { "unfold_all",       KEY_ACTION_UNFOLD_ALL, "Unfold all command output" },
    { "revoke_project_trust", KEY_ACTION_REVOKE_PROJECT_TRUST, "Forget the trust answer for this project folder" },
    { "rename_tab",       KEY_ACTION_RENAME_TAB, "Rename tab" },
    { "reset_tab_name",   KEY_ACTION_RESET_TAB_NAME, "Reset tab name to automatic" },
    { "tab_menu",         KEY_ACTION_TAB_MENU, "Tab menu" },
    { "pin_tab",          KEY_ACTION_PIN_TAB, "Pin or unpin tab" },
    { "move_tab_left",    KEY_ACTION_MOVE_TAB_LEFT, "Move tab left" },
    { "move_tab_right",   KEY_ACTION_MOVE_TAB_RIGHT, "Move tab right" },
    { "close_other_tabs", KEY_ACTION_CLOSE_OTHER_TABS, "Close other tabs" },
    { "move_pane_to_new_tab", KEY_ACTION_MOVE_PANE_TO_NEW_TAB, "Move pane to a new tab" },
    { "move_pane_to_next_tab", KEY_ACTION_MOVE_PANE_TO_NEXT_TAB, "Move pane to the next tab" },
    { "move_pane_to_prev_tab", KEY_ACTION_MOVE_PANE_TO_PREV_TAB, "Move pane to the previous tab" },
    { "move_pane_to_next_workspace", KEY_ACTION_MOVE_PANE_TO_NEXT_WORKSPACE, "Move pane to the next workspace" },
    { "rotate_panes",     KEY_ACTION_ROTATE_PANES, "Rotate panes" },
    { "rotate_panes_reverse", KEY_ACTION_ROTATE_PANES_REVERSE, "Rotate panes backwards" },
    { "equalize_panes",   KEY_ACTION_EQUALIZE_PANES, "Equalize pane sizes" },
    { "layout_grid",      KEY_ACTION_LAYOUT_GRID, "Layout: 2x2 grid" },
    { "layout_main_stack", KEY_ACTION_LAYOUT_MAIN_STACK, "Layout: main and stack" },
    { "layout_columns",   KEY_ACTION_LAYOUT_COLUMNS, "Layout: three columns" },
    { "save_layout_preset", KEY_ACTION_SAVE_LAYOUT_PRESET, "Save this tab's layout as a preset" },
    { "notification_inbox", KEY_ACTION_NOTIFICATION_INBOX, "Open the notification inbox" },
    { "mark_notifications_read", KEY_ACTION_MARK_NOTIFICATIONS_READ, "Mark all notifications read" },
    { "clear_notifications", KEY_ACTION_CLEAR_NOTIFICATIONS, "Clear the notification inbox" },
    { "toggle_recording", KEY_ACTION_TOGGLE_RECORDING, "Start or stop recording the pane (asciinema)" },
    { "save_screen",      KEY_ACTION_SAVE_SCREEN, "Save the visible screen as text, HTML or PNG" },
    { "approval_queue",   KEY_ACTION_APPROVAL_QUEUE, "Open the agent approval queue" },
    { "agent_ledger",     KEY_ACTION_AGENT_LEDGER, "Search the agent run ledger" },
    { "export_agent_ledger", KEY_ACTION_EXPORT_AGENT_LEDGER, "Export the agent run ledger as JSON Lines or CSV" },
    { "toggle_high_contrast", KEY_ACTION_TOGGLE_HIGH_CONTRAST, "Turn high contrast on or off" },
    { "toggle_reduced_motion", KEY_ACTION_TOGGLE_REDUCED_MOTION, "Turn reduced motion on or off" },
    { "policy_dashboard", KEY_ACTION_POLICY_DASHBOARD, "Show security and privacy settings" },
    { "toggle_secure_input", KEY_ACTION_TOGGLE_SECURE_INPUT, "Turn secure input on or off (for passwords)" },
    { "ssh_hosts", KEY_ACTION_SSH_HOSTS, "Browse SSH hosts" },
};
static void fold_token(const char *text, size_t length, char *out,
                       size_t capacity)
{
    size_t read = 0;
    size_t written = 0;

    if (capacity == 0)
        return;
    for (; read < length && written + 1 < capacity; read++) {
        char c = text[read];

        if (c == ' ' || c == '\t')
            continue;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + 32);
        /* Keep a lone '-' intact so "Ctrl+-" parses as minus; strip '_' and
         * '-' inside multi-character names so "page_up" and "page-up" match. */
        if (length > 1 && (c == '_' || c == '-'))
            continue;
        out[written++] = c;
    }
    out[written] = '\0';
}

bool keys_parse_action(const char *text, KeyAction *action)
{
    char folded[64];
    size_t index;

    if (!text || !action)
        return false;
    fold_token(text, strlen(text), folded, sizeof folded);
    for (index = 0; index < sizeof ACTION_NAMES / sizeof ACTION_NAMES[0];
         index++) {
        char candidate[64];

        fold_token(ACTION_NAMES[index].name, strlen(ACTION_NAMES[index].name),
                   candidate, sizeof candidate);
        if (strcmp(folded, candidate) == 0) {
            *action = ACTION_NAMES[index].action;
            return true;
        }
    }
    return false;
}

const char *keys_action_name(KeyAction action)
{
    size_t index;

    for (index = 0; index < sizeof ACTION_NAMES / sizeof ACTION_NAMES[0];
         index++) {
        if (ACTION_NAMES[index].action == action)
            return ACTION_NAMES[index].name;
    }
    return "none";
}

const char *keys_action_label(KeyAction action)
{
    for (size_t index = 0; index < SDL_arraysize(ACTION_NAMES); index++)
        if (ACTION_NAMES[index].action == action)
            return ACTION_NAMES[index].label;
    return "";
}

int keys_action_count(void)
{
    return (int)SDL_arraysize(ACTION_NAMES) - 1;
}

KeyAction keys_action_at(int index)
{
    if (index < 0 || index >= keys_action_count())
        return KEY_ACTION_NONE;
    return ACTION_NAMES[index + 1].action;
}

static bool parse_modifier(const char *folded, uint8_t *mods)
{
    if (strcmp(folded, "ctrl") == 0 || strcmp(folded, "control") == 0) {
        *mods |= KEY_MOD_CTRL;
        return true;
    }
    if (strcmp(folded, "shift") == 0) {
        *mods |= KEY_MOD_SHIFT;
        return true;
    }
    if (strcmp(folded, "alt") == 0) {
        *mods |= KEY_MOD_ALT;
        return true;
    }
    if (strcmp(folded, "super") == 0 || strcmp(folded, "gui") == 0 ||
        strcmp(folded, "win") == 0 || strcmp(folded, "meta") == 0) {
        *mods |= KEY_MOD_SUPER;
        return true;
    }
    return false;
}

static bool parse_scancode(const char *folded, SDL_Scancode *scancode)
{
    size_t index;

    for (index = 0; index < sizeof KEY_NAMES / sizeof KEY_NAMES[0]; index++) {
        if (strcmp(folded, KEY_NAMES[index].name) == 0) {
            *scancode = KEY_NAMES[index].scancode;
            return true;
        }
    }
    return false;
}

bool keys_parse_chord(const char *text, SDL_Scancode *scancode, uint8_t *mods)
{
    const char *p = text;
    uint8_t parsed_mods = 0;
    SDL_Scancode parsed_key = SDL_SCANCODE_UNKNOWN;
    bool have_key = false;

    if (!text || !text[0] || !scancode || !mods)
        return false;

    while (*p) {
        const char *start;
        const char *end;
        char folded[32];

        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;

        /* A trailing '+' after a separator (e.g. "Ctrl++") names the plus
         * key itself rather than an empty token. */
        if (*p == '+' && p[1] == '\0') {
            start = p;
            end = p + 1;
            p = end;
        } else {
            start = p;
            end = strchr(p, '+');
            if (end) {
                p = end + 1;
            } else {
                end = start + strlen(start);
                p = end;
            }
        }

        fold_token(start, (size_t)(end - start), folded, sizeof folded);
        if (!folded[0])
            return false;

        if (*p != '\0') {
            /* Everything before the final token must be a modifier. */
            if (!parse_modifier(folded, &parsed_mods))
                return false;
        } else {
            if (!parse_scancode(folded, &parsed_key))
                return false;
            have_key = true;
        }
    }

    if (!have_key)
        return false;
    *scancode = parsed_key;
    *mods = parsed_mods;
    return true;
}

bool keys_parse_mods_and_key(const char *mods_str, const char *key_str,
                             SDL_Scancode *scancode, uint8_t *mods)
{
    uint8_t parsed_mods = 0;
    SDL_Scancode parsed_key = SDL_SCANCODE_UNKNOWN;
    char key_folded[32];

    if (!key_str || !key_str[0] || !scancode || !mods)
        return false;
    fold_token(key_str, strlen(key_str), key_folded, sizeof key_folded);
    if (!key_folded[0] || !parse_scancode(key_folded, &parsed_key))
        return false;

    if (mods_str && mods_str[0]) {
        const char *p = mods_str;
        while (*p) {
            const char *start;
            const char *end;
            char folded[32];

            while (*p == ' ' || *p == '\t' || *p == '|' || *p == '+')
                p++;
            if (!*p)
                break;
            start = p;
            while (*p && *p != '|' && *p != '+')
                p++;
            end = p;
            fold_token(start, (size_t)(end - start), folded, sizeof folded);
            if (!folded[0] || !parse_modifier(folded, &parsed_mods))
                return false;
        }
    }

    *scancode = parsed_key;
    *mods = parsed_mods;
    return true;
}

static bool keys_set_entry(KeyMap *map, SDL_Scancode scancode, uint8_t mods,
                           KeyAction action, int lua_ref)
{
    int index;

    if (!map || scancode == SDL_SCANCODE_UNKNOWN)
        return false;

    for (index = 0; index < map->count; index++) {
        if (map->entries[index].scancode == scancode &&
            map->entries[index].mods == mods) {
            map->entries[index].action = action;
            map->entries[index].lua_ref = lua_ref;
            return true;
        }
    }
    if (map->count >= KEY_BINDINGS_MAX)
        return false;
    map->entries[map->count].scancode = scancode;
    map->entries[map->count].mods = mods;
    map->entries[map->count].action = action;
    map->entries[map->count].lua_ref = lua_ref;
    map->count++;
    return true;
}

bool keys_set(KeyMap *map, SDL_Scancode scancode, uint8_t mods,
              KeyAction action)
{
    return keys_set_entry(map, scancode, mods, action, KEY_LUA_REF_NONE);
}

bool keys_set_lua(KeyMap *map, SDL_Scancode scancode, uint8_t mods,
                  int lua_ref)
{
    if (lua_ref == KEY_LUA_REF_NONE)
        return false;
    return keys_set_entry(map, scancode, mods, KEY_ACTION_LUA_CALLBACK,
                          lua_ref);
}

static uint8_t mods_from_sdl(SDL_Keymod sdl_mods)
{
    uint8_t mods = 0;

    if (sdl_mods & SDL_KMOD_CTRL)
        mods |= KEY_MOD_CTRL;
    if (sdl_mods & SDL_KMOD_SHIFT)
        mods |= KEY_MOD_SHIFT;
    if (sdl_mods & SDL_KMOD_ALT)
        mods |= KEY_MOD_ALT;
    if (sdl_mods & SDL_KMOD_GUI)
        mods |= KEY_MOD_SUPER;
    return mods;
}

bool keys_lookup_binding(const KeyMap *map, SDL_Scancode scancode,
                         SDL_Keymod sdl_mods, KeyBinding *out)
{
    uint8_t mods = mods_from_sdl(sdl_mods);
    int index;

    if (!map)
        return false;
    for (index = 0; index < map->count; index++) {
        if (map->entries[index].scancode == scancode &&
            map->entries[index].mods == mods) {
            if (map->entries[index].action == KEY_ACTION_NONE)
                return false;
            if (out)
                *out = map->entries[index];
            return true;
        }
    }
    return false;
}

void keys_format_chord(SDL_Scancode scancode, uint8_t mods, char *out, size_t cap)
{
    const char *name = "?";

    if (!out || cap == 0)
        return;
    for (size_t i = 0; i < SDL_arraysize(KEY_NAMES); i++)
        if (KEY_NAMES[i].scancode == scancode) {
            name = KEY_NAMES[i].name;
            break;
        }
    SDL_snprintf(out, cap, "%s%s%s%s%c%s",
                 (mods & KEY_MOD_CTRL) ? "Ctrl+" : "",
                 (mods & KEY_MOD_SHIFT) ? "Shift+" : "",
                 (mods & KEY_MOD_ALT) ? "Alt+" : "",
                 (mods & KEY_MOD_SUPER) ? "Win+" : "",
                 (char)SDL_toupper((unsigned char)name[0]), name[0] ? name + 1 : "");
}

bool keys_chord_for_action(const KeyMap *map, KeyAction action, char *out,
                           size_t cap)
{
    for (int i = 0; map && i < map->count; i++)
        if (map->entries[i].action == action) {
            keys_format_chord(map->entries[i].scancode, map->entries[i].mods, out, cap);
            return true;
        }
    return false;
}

KeyAction keys_lookup(const KeyMap *map, SDL_Scancode scancode,
                      SDL_Keymod sdl_mods)
{
    KeyBinding binding = {};

    if (!keys_lookup_binding(map, scancode, sdl_mods, &binding))
        return KEY_ACTION_NONE;
    return binding.action;
}

void keys_default(KeyMap *map)
{
    const uint8_t cs = KEY_MOD_CTRL | KEY_MOD_SHIFT;
    const uint8_t csa = KEY_MOD_CTRL | KEY_MOD_SHIFT | KEY_MOD_ALT;

    memset(map, 0, sizeof *map);
    keys_set(map, SDL_SCANCODE_Q,        cs,            KEY_ACTION_QUIT);
    keys_set(map, SDL_SCANCODE_C,        cs,            KEY_ACTION_COPY);
    /* Default paste is Ctrl+Shift+V only so Ctrl+V reaches vim and readline. */
    keys_set(map, SDL_SCANCODE_V,        cs,            KEY_ACTION_PASTE);
    /* Ctrl+Shift+Arrow splits panes, so line scrolling uses PageUp/Down. */
    keys_set(map, SDL_SCANCODE_PAGEUP,   cs,            KEY_ACTION_SCROLL_UP);
    keys_set(map, SDL_SCANCODE_PAGEDOWN, cs,            KEY_ACTION_SCROLL_DOWN);
    keys_set(map, SDL_SCANCODE_HOME,     cs,            KEY_ACTION_SCROLL_TOP);
    keys_set(map, SDL_SCANCODE_END,      cs,            KEY_ACTION_SCROLL_BOTTOM);
    keys_set(map, SDL_SCANCODE_PAGEUP,   KEY_MOD_SHIFT, KEY_ACTION_SCROLL_PAGE_UP);
    keys_set(map, SDL_SCANCODE_PAGEDOWN, KEY_MOD_SHIFT, KEY_ACTION_SCROLL_PAGE_DOWN);
    keys_set(map, SDL_SCANCODE_MINUS,    cs,            KEY_ACTION_OPACITY_DOWN);
    keys_set(map, SDL_SCANCODE_KP_MINUS, cs,            KEY_ACTION_OPACITY_DOWN);
    keys_set(map, SDL_SCANCODE_EQUALS,   cs,            KEY_ACTION_OPACITY_UP);
    keys_set(map, SDL_SCANCODE_KP_PLUS,  cs,            KEY_ACTION_OPACITY_UP);
    keys_set(map, SDL_SCANCODE_B,        cs,            KEY_ACTION_CYCLE_BACKDROP);
    keys_set(map, SDL_SCANCODE_EQUALS,   KEY_MOD_CTRL,  KEY_ACTION_FONT_SIZE_UP);
    keys_set(map, SDL_SCANCODE_KP_PLUS,  KEY_MOD_CTRL,  KEY_ACTION_FONT_SIZE_UP);
    keys_set(map, SDL_SCANCODE_MINUS,    KEY_MOD_CTRL,  KEY_ACTION_FONT_SIZE_DOWN);
    keys_set(map, SDL_SCANCODE_KP_MINUS, KEY_MOD_CTRL,  KEY_ACTION_FONT_SIZE_DOWN);
    keys_set(map, SDL_SCANCODE_0,        KEY_MOD_CTRL,  KEY_ACTION_FONT_SIZE_RESET);
    keys_set(map, SDL_SCANCODE_KP_0,     KEY_MOD_CTRL,  KEY_ACTION_FONT_SIZE_RESET);
    keys_set(map, SDL_SCANCODE_T,        cs,            KEY_ACTION_NEW_TAB);
    keys_set(map, SDL_SCANCODE_W,        cs,            KEY_ACTION_CLOSE_TAB);
    keys_set(map, SDL_SCANCODE_T,        csa,           KEY_ACTION_REOPEN_TAB);
    keys_set(map, SDL_SCANCODE_D,        cs,            KEY_ACTION_DUPLICATE_TAB);
    keys_set(map, SDL_SCANCODE_A,        cs,            KEY_ACTION_NEXT_ATTENTION);
    keys_set(map, SDL_SCANCODE_S,        cs,            KEY_ACTION_SAVE_SCROLLBACK);
    keys_set(map, SDL_SCANCODE_C,        csa,           KEY_ACTION_COPY_SCROLLBACK);
    keys_set(map, SDL_SCANCODE_R,        csa,           KEY_ACTION_TOGGLE_RECORDING);
    keys_set(map, SDL_SCANCODE_S,        csa,           KEY_ACTION_SAVE_SCREEN);
    keys_set(map, SDL_SCANCODE_P,        csa,           KEY_ACTION_THEME_PICKER);
    keys_set(map, SDL_SCANCODE_TAB,      KEY_MOD_CTRL,  KEY_ACTION_NEXT_TAB);
    keys_set(map, SDL_SCANCODE_TAB,      cs,            KEY_ACTION_PREV_TAB);
    keys_set(map, SDL_SCANCODE_H,        cs,            KEY_ACTION_TOGGLE_TAB_BAR);
    keys_set(map, SDL_SCANCODE_Z, cs, KEY_ACTION_TOGGLE_ZEN_MODE);
    keys_set(map, SDL_SCANCODE_F,        cs,            KEY_ACTION_SEARCH);
    /* v0.4: the palette, keyboard selection and command blocks. */
    const uint8_t ca = KEY_MOD_CTRL | KEY_MOD_ALT;
    keys_set(map, SDL_SCANCODE_P,        cs,            KEY_ACTION_COMMAND_PALETTE);
    keys_set(map, SDL_SCANCODE_X,        cs,            KEY_ACTION_COPY_MODE);
    keys_set(map, SDL_SCANCODE_SPACE,    cs,            KEY_ACTION_HINTS);
    keys_set(map, SDL_SCANCODE_PAGEUP,   ca,            KEY_ACTION_PREV_PROMPT);
    keys_set(map, SDL_SCANCODE_PAGEDOWN, ca,            KEY_ACTION_NEXT_PROMPT);
    /* v0.5: tabs and panes (IP-202). */
    keys_set(map, SDL_SCANCODE_R,        cs,            KEY_ACTION_RENAME_TAB);
    keys_set(map, SDL_SCANCODE_M,        cs,            KEY_ACTION_TAB_MENU);
    keys_set(map, SDL_SCANCODE_PAGEUP,   csa,           KEY_ACTION_MOVE_TAB_LEFT);
    keys_set(map, SDL_SCANCODE_PAGEDOWN, csa,           KEY_ACTION_MOVE_TAB_RIGHT);
    keys_set(map, SDL_SCANCODE_E,        cs,            KEY_ACTION_EQUALIZE_PANES);
    keys_set(map, SDL_SCANCODE_I,        cs,            KEY_ACTION_NOTIFICATION_INBOX);
    keys_set(map, SDL_SCANCODE_J,        cs,            KEY_ACTION_APPROVAL_QUEUE);

    /* Panes: Ctrl+Shift+Arrow splits, Alt+Shift+Arrow moves focus,
     * Ctrl+Alt+Shift+Arrow resizes. */
    const uint8_t as = KEY_MOD_ALT | KEY_MOD_SHIFT;
    keys_set(map, SDL_SCANCODE_RIGHT,    cs,            KEY_ACTION_SPLIT_RIGHT);
    keys_set(map, SDL_SCANCODE_DOWN,     cs,            KEY_ACTION_SPLIT_DOWN);
    keys_set(map, SDL_SCANCODE_LEFT,     as,            KEY_ACTION_PANE_FOCUS_LEFT);
    keys_set(map, SDL_SCANCODE_RIGHT,    as,            KEY_ACTION_PANE_FOCUS_RIGHT);
    keys_set(map, SDL_SCANCODE_UP,       as,            KEY_ACTION_PANE_FOCUS_UP);
    keys_set(map, SDL_SCANCODE_DOWN,     as,            KEY_ACTION_PANE_FOCUS_DOWN);
    keys_set(map, SDL_SCANCODE_LEFT,     csa,           KEY_ACTION_PANE_RESIZE_LEFT);
    keys_set(map, SDL_SCANCODE_RIGHT,    csa,           KEY_ACTION_PANE_RESIZE_RIGHT);
    keys_set(map, SDL_SCANCODE_UP,       csa,           KEY_ACTION_PANE_RESIZE_UP);
    keys_set(map, SDL_SCANCODE_DOWN,     csa,           KEY_ACTION_PANE_RESIZE_DOWN);
}
