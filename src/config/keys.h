/*
 * termica - configurable key bindings (scancode + modifier chords -> actions).
 *
 * Bindings match physical scancodes and canonical modifier bits (Ctrl, Shift,
 * Alt, Super) so Shift+letter chords work on any keyboard layout and SDL's
 * per-side modifier masks are normalised in one place.
 *
 * Strict C99.
 */
#ifndef TERMICA_KEYS_H
#define TERMICA_KEYS_H

#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_scancode.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Canonical modifier flags (side-independent). */
#define KEY_MOD_CTRL   0x01u
#define KEY_MOD_SHIFT  0x02u
#define KEY_MOD_ALT    0x04u
#define KEY_MOD_SUPER  0x08u

#define KEY_BINDINGS_MAX 96
#define KEY_LUA_REF_NONE (-1)

typedef enum KeyAction : uint8_t {
    KEY_ACTION_NONE = 0,
    KEY_ACTION_COPY,
    KEY_ACTION_PASTE,
    KEY_ACTION_SCROLL_UP,
    KEY_ACTION_SCROLL_DOWN,
    KEY_ACTION_SCROLL_PAGE_UP,
    KEY_ACTION_SCROLL_PAGE_DOWN,
    KEY_ACTION_SCROLL_TOP,
    KEY_ACTION_SCROLL_BOTTOM,
    KEY_ACTION_OPACITY_UP,
    KEY_ACTION_OPACITY_DOWN,
    KEY_ACTION_CYCLE_BACKDROP,
    KEY_ACTION_CYCLE_THEME,
    KEY_ACTION_FONT_SIZE_UP,
    KEY_ACTION_FONT_SIZE_DOWN,
    KEY_ACTION_FONT_SIZE_RESET,
    KEY_ACTION_NEW_TAB,
    KEY_ACTION_CLOSE_TAB,
    KEY_ACTION_NEXT_TAB,
    KEY_ACTION_PREV_TAB,
    KEY_ACTION_TOGGLE_TAB_BAR,
    KEY_ACTION_TOGGLE_ZEN_MODE,
    KEY_ACTION_SEARCH,
    KEY_ACTION_QUIT,
    KEY_ACTION_SPLIT_RIGHT,
    KEY_ACTION_SPLIT_DOWN,
    KEY_ACTION_PANE_CLOSE,
    KEY_ACTION_PANE_FOCUS_LEFT,
    KEY_ACTION_PANE_FOCUS_RIGHT,
    KEY_ACTION_PANE_FOCUS_UP,
    KEY_ACTION_PANE_FOCUS_DOWN,
    KEY_ACTION_PANE_RESIZE_LEFT,
    KEY_ACTION_PANE_RESIZE_RIGHT,
    KEY_ACTION_PANE_RESIZE_UP,
    KEY_ACTION_PANE_RESIZE_DOWN,
    KEY_ACTION_PANE_SWAP_NEXT,
    KEY_ACTION_PANE_SWAP_PREV,
    KEY_ACTION_PANE_ZOOM,
    KEY_ACTION_WORKSPACE_NEW,
    KEY_ACTION_WORKSPACE_NEXT,
    KEY_ACTION_WORKSPACE_PREV,
    KEY_ACTION_SESSION_SAVE,
    KEY_ACTION_SESSION_RESTORE,
    KEY_ACTION_REOPEN_TAB,
    KEY_ACTION_DUPLICATE_TAB,
    KEY_ACTION_NEW_TAB_HERE,
    KEY_ACTION_NEXT_ATTENTION,
    KEY_ACTION_SAVE_SCROLLBACK,
    KEY_ACTION_COPY_SCROLLBACK,
    KEY_ACTION_THEME_PICKER,
    KEY_ACTION_COMMAND_PALETTE,    /* IP-103 */
    KEY_ACTION_COPY_MODE,          /* IP-105 */
    KEY_ACTION_HINTS,
    KEY_ACTION_PREV_PROMPT,        /* IP-102 */
    KEY_ACTION_NEXT_PROMPT,
    KEY_ACTION_COPY_LAST_COMMAND,
    KEY_ACTION_COPY_LAST_OUTPUT,
    KEY_ACTION_COPY_LAST_FAILURE,
    KEY_ACTION_RERUN_LAST_COMMAND,
    KEY_ACTION_FOLD_SUCCESSFUL,
    KEY_ACTION_UNFOLD_ALL,
    KEY_ACTION_REVOKE_PROJECT_TRUST,  /* IP-201 */
    /* IP-202 */
    KEY_ACTION_RENAME_TAB,
    KEY_ACTION_RESET_TAB_NAME,
    KEY_ACTION_TAB_MENU,
    KEY_ACTION_PIN_TAB,
    KEY_ACTION_MOVE_TAB_LEFT,
    KEY_ACTION_MOVE_TAB_RIGHT,
    KEY_ACTION_CLOSE_OTHER_TABS,
    KEY_ACTION_MOVE_PANE_TO_NEW_TAB,
    KEY_ACTION_MOVE_PANE_TO_NEXT_TAB,
    KEY_ACTION_MOVE_PANE_TO_PREV_TAB,
    KEY_ACTION_MOVE_PANE_TO_NEXT_WORKSPACE,
    KEY_ACTION_ROTATE_PANES,
    KEY_ACTION_ROTATE_PANES_REVERSE,
    KEY_ACTION_EQUALIZE_PANES,
    KEY_ACTION_LAYOUT_GRID,
    KEY_ACTION_LAYOUT_MAIN_STACK,
    KEY_ACTION_LAYOUT_COLUMNS,
    KEY_ACTION_SAVE_LAYOUT_PRESET,
    /* IP-203 notification inbox */
    KEY_ACTION_NOTIFICATION_INBOX,
    KEY_ACTION_MARK_NOTIFICATIONS_READ,
    KEY_ACTION_CLEAR_NOTIFICATIONS,
    /* IP-205 recording and export */
    KEY_ACTION_TOGGLE_RECORDING,
    KEY_ACTION_SAVE_SCREEN,
    KEY_ACTION_APPROVAL_QUEUE,       /* IP-306 */
    KEY_ACTION_AGENT_LEDGER,
    KEY_ACTION_EXPORT_AGENT_LEDGER,
    KEY_ACTION_TOGGLE_HIGH_CONTRAST, /* IP-301 */
    KEY_ACTION_TOGGLE_REDUCED_MOTION,
    KEY_ACTION_POLICY_DASHBOARD,     /* IP-307 */
    KEY_ACTION_TOGGLE_SECURE_INPUT,
    KEY_ACTION_SSH_HOSTS,            /* IP-304 */
    KEY_ACTION_LUA_CALLBACK
} KeyAction;

typedef struct KeyBinding {
    SDL_Scancode scancode;
    uint8_t      mods;
    KeyAction    action;
    int          lua_ref;
} KeyBinding;

typedef struct KeyMap {
    KeyBinding entries[KEY_BINDINGS_MAX];
    int        count;
} KeyMap;

/* Populate `map` with the built-in default bindings. */
void keys_default(KeyMap *map);

/* Parse a chord string such as "Ctrl+Shift+V" or "Ctrl+0" into a scancode
 * and canonical modifier bitmask. Returns false on unknown tokens. */
bool keys_parse_chord(const char *text, SDL_Scancode *scancode, uint8_t *mods);

/* Parse separate modifier string (e.g. "CTRL|SHIFT" or "Ctrl+Shift" or "")
 * and key name (e.g. "V", "PageUp") into scancode and canonical mods. */
bool keys_parse_mods_and_key(const char *mods_str, const char *key_str,
                             SDL_Scancode *scancode, uint8_t *mods);

/* Parse an action name such as "paste", "font_size_up" or "none" (case and
 * separator folded). Returns false on an unknown name. */
bool keys_parse_action(const char *text, KeyAction *action);

/* Canonical action name for formatting, or "none". */
const char *keys_action_name(KeyAction action);

/* A short sentence-case description ("Open the command palette"), or "". */
const char *keys_action_label(KeyAction action);

/* The named actions, in table order, excluding "none"; for the palette. */
int keys_action_count(void);
KeyAction keys_action_at(int index);

/* "Ctrl+Shift+P" for a chord. */
void keys_format_chord(SDL_Scancode scancode, uint8_t mods, char *out, size_t cap);

/* The first chord bound to `action`, formatted; false when unbound. */
bool keys_chord_for_action(const KeyMap *map, KeyAction action, char *out,
                           size_t cap);

/* Install or replace a binding for (scancode, mods). Setting KEY_ACTION_NONE
 * unbinds that chord. Returns false if the table is full. */
bool keys_set(KeyMap *map, SDL_Scancode scancode, uint8_t mods,
              KeyAction action);

/* Install or replace a binding with a Lua registry callback ref. */
bool keys_set_lua(KeyMap *map, SDL_Scancode scancode, uint8_t mods,
                  int lua_ref);

/* Look up the full binding for (scancode, sdl_mods). Returns false if
 * unbound or bound to KEY_ACTION_NONE. */
bool keys_lookup_binding(const KeyMap *map, SDL_Scancode scancode,
                         SDL_Keymod sdl_mods, KeyBinding *out);

/* Look up the action bound to (scancode, sdl_mods), or KEY_ACTION_NONE. */
KeyAction keys_lookup(const KeyMap *map, SDL_Scancode scancode,
                      SDL_Keymod sdl_mods);

#endif /* TERMICA_KEYS_H */
