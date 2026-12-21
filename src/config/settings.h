/*
 * termica - user settings loaded from termica.lua.
 *
 * %APPDATA%\termica\termica.lua on Windows,
 * $XDG_CONFIG_HOME/termica/termica.lua or ~/.config/termica/termica.lua
 * elsewhere. Whatever is omitted keeps its default, so a missing or
 * invalid file still starts the app safely.
 *
 * Strict C23.
 */

#ifndef TERMICA_SETTINGS_H
#define TERMICA_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "colors.h"
#include "keys.h"

typedef struct LuaEngine LuaEngine;

constexpr int SETTINGS_MAX_FALLBACKS      = 8;
constexpr int SETTINGS_MAX_ARGS           = 16;
constexpr int SETTINGS_ARG_MAX            = 256;
constexpr int SETTINGS_MAX_ENV            = 32;
constexpr int SETTINGS_ENV_KEY_MAX        = 64;
constexpr int SETTINGS_ENV_VAL_MAX        = 512;
constexpr int SETTINGS_SCROLLBACK_DEFAULT = 10000;
constexpr int SETTINGS_SCROLLBACK_MAX     = 1'000'000;

enum {
    SETTINGS_DIFF_FONT      = 1u << 0,
    SETTINGS_DIFF_COLORS    = 1u << 1,
    SETTINGS_DIFF_KEYS      = 1u << 2,
    SETTINGS_DIFF_WINDOW    = 1u << 3,
    SETTINGS_DIFF_TERMINAL  = 1u << 4,
    SETTINGS_DIFF_LIGATURES = 1u << 5,
    SETTINGS_DIFF_CURSOR    = 1u << 6
};

typedef struct SettingsEnv {
    char key[SETTINGS_ENV_KEY_MAX];
    char value[SETTINGS_ENV_VAL_MAX];
} SettingsEnv;

/* Which program to start. */
typedef enum SettingsShell : uint8_t {
    SETTINGS_SHELL_AUTO = 0,   /* pwsh, else powershell, else cmd      */
    SETTINGS_SHELL_PWSH,
    SETTINGS_SHELL_WINDOWS_POWERSHELL,
    SETTINGS_SHELL_CMD
} SettingsShell;

/* Policy for OSC 52 clipboard reads and OSC 9/777 notifications. */
typedef enum SettingsOsc52 : uint8_t {
    SETTINGS_OSC52_ASK = 0,
    SETTINGS_OSC52_ALLOW,
    SETTINGS_OSC52_DENY
} SettingsOsc52;

/* What to do when the terminal receives BEL (0x07). */
typedef enum SettingsBell : uint8_t {
    SETTINGS_BELL_VISUAL = 0,
    SETTINGS_BELL_TASKBAR,
    SETTINGS_BELL_NONE
} SettingsBell;

/* Shape of tabs in the tab bar: flat rectangles (default) or squircle pills. */
typedef enum SettingsTabShape : uint8_t {
    SETTINGS_TAB_SHAPE_RECT = 0,
    SETTINGS_TAB_SHAPE_SQUIRCLE
} SettingsTabShape;

/* Which cursor indicator to draw. Auto follows DECSCUSR from the program;
 * the others override it. */
typedef enum SettingsCursor : uint8_t {
    SETTINGS_CURSOR_AUTO = 0,
    SETTINGS_CURSOR_BLOCK,
    SETTINGS_CURSOR_BAR,
    SETTINGS_CURSOR_UNDERLINE,
    SETTINGS_CURSOR_BLOCK_HOLLOW
} SettingsCursor;

/* Neovide-style cursor visual effect modes (combinable as a bitmask). */
enum : uint8_t {
    SETTINGS_CURSOR_VFX_NONE       = 0,
    SETTINGS_CURSOR_VFX_SONIC_BOOM = 1u << 0,
    SETTINGS_CURSOR_VFX_RIPPLE     = 1u << 1,
    SETTINGS_CURSOR_VFX_WIREFRAME  = 1u << 2,
    SETTINGS_CURSOR_VFX_RAILGUN    = 1u << 3,
    SETTINGS_CURSOR_VFX_TORPEDO    = 1u << 4,
    SETTINGS_CURSOR_VFX_PIXIE_DUST = 1u << 5
};

/* How terminal text glyphs are hinted and blended. */
typedef enum SettingsFontRendering : uint8_t {
    SETTINGS_FONT_RENDERING_GAMMA = 0,  /* gamma-corrected alpha (1.8), light hinting */
    SETTINGS_FONT_RENDERING_STANDARD,   /* unmodified sRGB alpha, light hinting       */
    SETTINGS_FONT_RENDERING_HIDPI       /* unhinted outlines, unmodified alpha        */
} SettingsFontRendering;

/* How much frame the window draws around the terminal. */
typedef enum SettingsDecoration : uint8_t {
    SETTINGS_DECORATION_ROUNDED = 0,  /* the custom rounded panel  */
    SETTINGS_DECORATION_SQUARE,       /* square custom frame       */
    SETTINGS_DECORATION_COMPACT,      /* rounded, less top inset   */
    SETTINGS_DECORATION_NATIVE        /* the Windows title bar     */
} SettingsDecoration;

/* How window.background_image is sized inside the window. */
typedef enum SettingsBackgroundFit : uint8_t {
    SETTINGS_BG_FIT_COVER = 0,
    SETTINGS_BG_FIT_CONTAIN,
    SETTINGS_BG_FIT_STRETCH,
    SETTINGS_BG_FIT_TILE,
    SETTINGS_BG_FIT_CENTER,
} SettingsBackgroundFit;

/* A per-app icon for program status reports (IP-101), from
 * config.program_status.icons. An empty icon shows the app's name. */
#define SETTINGS_APP_ICONS_MAX 32
typedef struct SettingsAppIcon {
    char app[33];      /* the OSC 7501 app, [A-Za-z0-9_.+-]{1,32} */
    char icon[16];     /* UTF-8, usually one Nerd Font glyph      */
} SettingsAppIcon;

typedef struct Settings {
    char           font[512];        /* empty = the built-in Lilex Nerd Font     */
    float          point_size;       /* default 11                               */
    float          cell_height;      /* multiplier, default 1.0 (0.5..3.0)       */
    float          cell_width;       /* multiplier, default 1.0 (0.5..3.0)       */
    SettingsFontRendering font_rendering; /* default gamma (gamma, standard, hidpi) */
    bool           ligatures;        /* default true                             */
    char           font_fallback[SETTINGS_MAX_FALLBACKS][256];
    int            font_fallback_count;
    float          panel_opacity;    /* default 1.0, 0..1                        */
    float          corner_radius;    /* custom-frame corner radius in pt (0..48, default 18) */
    int            backdrop;         /* WindowBackdrop value, default mica       */
    char           background_image[512]; /* empty = none; relative/~/abs path   */
    float          background_image_opacity; /* 0..1, default 0.25               */
    SettingsBackgroundFit background_image_fit; /* default cover                 */
    float          background_image_align_x; /* 0..1, default 0.5                */
    float          background_image_align_y; /* 0..1, default 0.5                */
    int            decoration;       /* SettingsDecoration, default native       */
    bool           title_bar;        /* draw a custom title bar, default true    */
    bool           tab_bar;          /* show tab strip with multiple tabs        */
    SettingsTabShape tab_shape;      /* default rect (rect, squircle)            */
    int            padding_left;     /* logical px (0..64), -1 = auto            */
    int            padding_right;    /* logical px (0..64), -1 = auto            */
    int            padding_top;      /* logical px (0..64), -1 = auto            */
    int            padding_bottom;   /* logical px (0..64), -1 = auto            */
    bool           pane_cards;       /* rounded pane cards, default true         */
    int            pane_gap;         /* gap between pane cards in logical px     */
    int            pane_padding;     /* pane card inner padding in logical px    */
    int            pane_radius;      /* pane card corner radius in logical px    */
    int            panel_radius;     /* Lua panel corner radius in logical px    */
    bool           statusbar;        /* show the bottom status bar, default true */
    bool           top_bar;          /* show the top bar, default false          */
    char           language[16];     /* IP-302: "auto" (default) or a tag ("es") */
    uint8_t        high_contrast;    /* IP-301: A11Y_AUTO (default) / OFF / ON   */
    uint8_t        reduced_motion;   /* IP-301: A11Y_AUTO (default) / OFF / ON   */
    bool           copy_on_select;   /* default false                            */
    SettingsShell  shell;            /* default auto                             */
    SettingsOsc52  osc52;            /* default deny                             */
    SettingsOsc52  notifications;    /* OSC 9/777 policy, default deny           */
    bool           program_status_notifications; /* OSC 7501, default true */
    /* $program_status display: icons over the built-in table, message width
     * in columns (0 = no limit) and whether longer text scrolls. */
    SettingsAppIcon program_status_icons[SETTINGS_APP_ICONS_MAX];
    int            program_status_icon_count;
    int            program_status_width;     /* default 32 */
    bool           program_status_marquee;   /* default true */
    /* IP-104: argv template for opening file paths; {path} {line} {column}
     * are replaced. Empty: `code --goto` when on PATH, else the default app. */
    char           editor_command[16][SETTINGS_ARG_MAX];
    int            editor_command_argc;
    SettingsBell   bell;             /* default visual                           */
    SettingsCursor cursor_shape;     /* default auto: follow the program         */
    bool           cursor_fx;                      /* default true: smooth cursor & VFX */
    bool           cursor_antialiasing;            /* default true                      */
    float          cursor_animation_length;        /* 0..5 s, default 0.15              */
    float          cursor_short_animation_length;  /* 0..5 s, default 0.04              */
    float          cursor_trail_size;              /* 0..1, default 1.0                 */
    bool           cursor_animate_in_insert_mode;  /* default true                      */
    float          cursor_unfocused_outline_width; /* 0..0.5 cells, default 0.125       */
    bool           cursor_smooth_blink;            /* default false                     */
    uint8_t        cursor_vfx_mode;                /* SETTINGS_CURSOR_VFX_* bitmask     */
    float          cursor_vfx_opacity;             /* 0..1, default 0.78                */
    float          cursor_vfx_particle_lifetime;   /* 0..10 s, default 0.5              */
    float          cursor_vfx_highlight_lifetime;  /* 0..10 s, default 0.2              */
    float          cursor_vfx_particle_density;    /* 0..100, default 0.7               */
    float          cursor_vfx_particle_speed;      /* 0..2000 px/s, default 10.0        */
    float          cursor_vfx_particle_phase;      /* 0..100, default 1.5               */
    float          cursor_vfx_particle_curl;       /* 0..100, default 1.0               */
    int            scrollback_lines; /* 0..SETTINGS_SCROLLBACK_MAX               */
    bool           ipc;              /* opt-in local IPC server, default false   */
    char           ipc_path[256];    /* custom pipe/socket path, empty = auto    */
    char           copilot_host[256]; /* GHE/GitHub host for auto poller, "" = off */
    int            copilot_poll_seconds; /* 30..86400, default 300                   */
    /* IP-204: autosave the layout and restore it on the next plain launch. */
    bool           autosave;         /* default false                            */
    int            autosave_seconds; /* 5..3600, default 60                      */
    char           attach[64];       /* mux session to attach on launch, "" = off */
    bool           record_input;     /* IP-205: keystrokes in recordings, default false */
    bool           command_blocks;   /* IP-102: block gutter, hover buttons, folding; default false */
    /* IP-306: agent approvals ("ask" gates IPC/MCP commands, "off" only
     * records them), their timeout and the on-disk run ledger. */
    bool           agent_approval;   /* true = "ask" (default), false = "off"  */
    int            agent_approval_timeout; /* 10..3600 seconds, default 120   */
    bool           agent_ledger;     /* keep agent-ledger.jsonl, default true   */

    /* Colour scheme. */
    ColorScheme    colors;
    /* IP-007: config.theme = { light = ..., dark = ... } follows the system
     * appearance. An empty name means the built-in "light" / "dark". */
    bool           theme_follow_system;
    char           theme_light[COLOR_SCHEME_NAME_MAX];
    char           theme_dark[COLOR_SCHEME_NAME_MAX];

    /* Custom shell profile. When command_argc > 0 it wins over `shell`. */
    char           command[SETTINGS_MAX_ARGS][SETTINGS_ARG_MAX];
    int            command_argc;
    char           cwd[512];
    SettingsEnv    env[SETTINGS_MAX_ENV];
    int            env_count;

    /* Key bindings. */
    KeyMap         keys;
} Settings;

void settings_default(Settings *settings);
unsigned settings_diff(const Settings *old, const Settings *next);

/* IP-007: the theme name a light/dark pair uses for an appearance. */
const char *settings_appearance_theme(const Settings *settings, bool light);

/* IP-101: the icon for a program status app: config.program_status.icons
 * first, then the built-in table. nullptr shows the name instead. */
const char *settings_program_status_icon(const Settings *settings, const char *app);

/* Shared string <-> enum parsers used by Lua config and UI overrides. */
bool settings_parse_backdrop(const char *str, int *out);
const char *settings_backdrop_name(int backdrop);
bool settings_parse_background_fit(const char *str, SettingsBackgroundFit *out);
const char *settings_background_fit_name(SettingsBackgroundFit fit);
bool settings_parse_decoration(const char *str, int *out);
bool settings_parse_tab_shape(const char *str, SettingsTabShape *out);
const char *settings_tab_shape_name(SettingsTabShape shape);
bool settings_parse_shell(const char *str, SettingsShell *out);
bool settings_parse_policy(const char *str, SettingsOsc52 *out);
bool settings_parse_bell(const char *str, SettingsBell *out);
bool settings_parse_cursor_shape(const char *str, SettingsCursor *out);
bool settings_parse_cursor_vfx(const char *str, uint8_t *out);
bool settings_parse_font_rendering(const char *str, SettingsFontRendering *out);

/* Config directory and named file paths (termica.lua, statusbar.toml, ...). */
bool config_directory(char *out, size_t capacity);
bool config_path(const char *name, char *out, size_t capacity);
bool settings_path(char *out, size_t capacity);
void config_create_directory(const char *path);

/* Load termica.lua at startup into settings and *engine_out. A missing file
 * is not an error (error[0] stays '\0' and defaults remain in place). If
 * termica.lua fails to parse/validate, defaults remain and error is set. */
bool settings_load_lua(Settings *settings, LuaEngine **engine_out,
                       char *error, size_t error_capacity);

/* Evaluate termica.lua into a fresh LuaEngine and candidate Settings without
 * mutating any existing state. Caller owns *out_engine on success. */
[[nodiscard]] bool settings_evaluate_lua(Settings *out_settings,
                                         LuaEngine **out_engine,
                                         char *error, size_t error_capacity);

/* Transactionally evaluate termica.lua into a fresh LuaEngine and candidate
 * Settings. Unreadable files, Lua errors, or invalid values leave settings
 * and *engine_out untouched. */
[[nodiscard]] bool settings_reload_lua(Settings *settings,
                                       LuaEngine **engine_out,
                                       unsigned *diff,
                                       char *error, size_t error_capacity);

#endif /* TERMICA_SETTINGS_H */
