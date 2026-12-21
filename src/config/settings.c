/*
 * termica - user settings and configuration paths. See settings.h.
 *
 * Strict C23.
 */

#include "settings.h"
#include "lua_engine.h"

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>

#include <stdio.h>
#include <string.h>

#define SETTINGS_APP_DIR "termica"
#define SETTINGS_FILE_NAME "termica.lua"

void settings_default(Settings *settings)
{
    *settings = (Settings){
        .point_size       = 11.0f,
        .cell_height      = 1.0f,
        .cell_width       = 1.0f,
        .font_rendering   = SETTINGS_FONT_RENDERING_GAMMA,
        .ligatures        = true,
        .panel_opacity    = 1.0f,
        .corner_radius    = 18.0f,
        .backdrop         = 1, /* WINDOW_BACKDROP_MICA */
        .background_image_opacity = 0.25f,
        .background_image_fit     = SETTINGS_BG_FIT_COVER,
        .background_image_align_x = 0.5f,
        .background_image_align_y = 0.5f,
        .decoration       = SETTINGS_DECORATION_NATIVE,
        .title_bar        = true,
        .tab_bar          = true,
        .tab_shape        = SETTINGS_TAB_SHAPE_RECT,
        .padding_left     = -1,
        .padding_right    = -1,
        .padding_top      = -1,
        .padding_bottom   = -1,
        .pane_cards       = true,
        .pane_gap         = 10,
        .pane_padding     = 6,
        .pane_radius      = 10,
        .panel_radius     = 10,
        .statusbar        = true,
        .top_bar          = false,
        .language         = "auto",
        .high_contrast    = 0, /* A11Y_AUTO: follow Windows (IP-301) */
        .reduced_motion   = 0, /* A11Y_AUTO */
        .copy_on_select   = false,
    .program_status_notifications = true,
    .program_status_width = 32,
    .program_status_marquee = true,
        .shell            = SETTINGS_SHELL_AUTO,
        .osc52            = SETTINGS_OSC52_DENY,
        .notifications    = SETTINGS_OSC52_DENY,
        .bell             = SETTINGS_BELL_VISUAL,
        .cursor_shape     = SETTINGS_CURSOR_AUTO,
        .cursor_fx                      = true,
        .cursor_antialiasing            = true,
        .cursor_animation_length        = 0.15f,
        .cursor_short_animation_length  = 0.04f,
        .cursor_trail_size              = 1.0f,
        .cursor_animate_in_insert_mode  = true,
        .cursor_unfocused_outline_width = 0.125f,
        .cursor_smooth_blink            = false,
        .cursor_vfx_mode                = SETTINGS_CURSOR_VFX_NONE,
        .cursor_vfx_opacity             = 0.78f,
        .cursor_vfx_particle_lifetime   = 0.5f,
        .cursor_vfx_highlight_lifetime  = 0.2f,
        .cursor_vfx_particle_density    = 0.7f,
        .cursor_vfx_particle_speed      = 10.0f,
        .cursor_vfx_particle_phase      = 1.5f,
        .cursor_vfx_particle_curl       = 1.0f,
        .scrollback_lines = SETTINGS_SCROLLBACK_DEFAULT,
        .ipc              = false,
        .copilot_poll_seconds = 60,
        .autosave         = false,
        .autosave_seconds = 60,
        .record_input     = false,
        .command_blocks   = false,
        .agent_approval   = true,
        .agent_approval_timeout = 120,
        .agent_ledger     = true,
    };
    colors_preset(&settings->colors, "dark");
    keys_default(&settings->keys);
}

bool settings_parse_backdrop(const char *str, int *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "panel") == 0) {
        *out = 0;
        return true;
    }
    if (strcmp(str, "mica") == 0) {
        *out = 1;
        return true;
    }
    if (strcmp(str, "mica_alt") == 0 || strcmp(str, "mica-alt") == 0) {
        *out = 2;
        return true;
    }
    if (strcmp(str, "acrylic") == 0) {
        *out = 3;
        return true;
    }
    if (strcmp(str, "glass") == 0 ||
        strcmp(str, "liquid_glass") == 0 ||
        strcmp(str, "liquid-glass") == 0) {
        *out = 4;
        return true;
    }
    if (strcmp(str, "glass_dark") == 0 ||
        strcmp(str, "glass-dark") == 0 ||
        strcmp(str, "glass_alt") == 0 ||
        strcmp(str, "glass-alt") == 0 ||
        strcmp(str, "glass_obscure") == 0 ||
        strcmp(str, "glass-obscure") == 0 ||
        strcmp(str, "obscure_glass") == 0 ||
        strcmp(str, "obscure-glass") == 0 ||
        strcmp(str, "liquid_glass_dark") == 0 ||
        strcmp(str, "liquid-glass-dark") == 0) {
        *out = 5;
        return true;
    }
    return false;
}

const char *settings_backdrop_name(int backdrop)
{
    static const char *const names[] = {
        "panel", "mica", "mica_alt", "acrylic", "glass", "glass_dark"
    };
    if (backdrop >= 0 && backdrop < (int)SDL_arraysize(names))
        return names[backdrop];
    return "panel";
}

bool settings_parse_background_fit(const char *str, SettingsBackgroundFit *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "cover") == 0) {
        *out = SETTINGS_BG_FIT_COVER;
        return true;
    }
    if (strcmp(str, "contain") == 0) {
        *out = SETTINGS_BG_FIT_CONTAIN;
        return true;
    }
    if (strcmp(str, "stretch") == 0 || strcmp(str, "fill") == 0) {
        *out = SETTINGS_BG_FIT_STRETCH;
        return true;
    }
    if (strcmp(str, "tile") == 0 || strcmp(str, "repeat") == 0) {
        *out = SETTINGS_BG_FIT_TILE;
        return true;
    }
    if (strcmp(str, "center") == 0) {
        *out = SETTINGS_BG_FIT_CENTER;
        return true;
    }
    return false;
}

const char *settings_background_fit_name(SettingsBackgroundFit fit)
{
    switch (fit) {
    case SETTINGS_BG_FIT_COVER:   return "cover";
    case SETTINGS_BG_FIT_CONTAIN: return "contain";
    case SETTINGS_BG_FIT_STRETCH: return "stretch";
    case SETTINGS_BG_FIT_TILE:    return "tile";
    case SETTINGS_BG_FIT_CENTER:  return "center";
    }
    return "cover";
}

bool settings_parse_decoration(const char *str, int *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "rounded") == 0) {
        *out = SETTINGS_DECORATION_ROUNDED;
        return true;
    }
    if (strcmp(str, "square") == 0) {
        *out = SETTINGS_DECORATION_SQUARE;
        return true;
    }
    if (strcmp(str, "compact") == 0) {
        *out = SETTINGS_DECORATION_COMPACT;
        return true;
    }
    if (strcmp(str, "native") == 0) {
        *out = SETTINGS_DECORATION_NATIVE;
        return true;
    }
    return false;
}

bool settings_parse_tab_shape(const char *str, SettingsTabShape *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "rect") == 0 || strcmp(str, "rectangle") == 0 ||
        strcmp(str, "flat") == 0) {
        *out = SETTINGS_TAB_SHAPE_RECT;
        return true;
    }
    if (strcmp(str, "squircle") == 0 || strcmp(str, "pill") == 0) {
        *out = SETTINGS_TAB_SHAPE_SQUIRCLE;
        return true;
    }
    return false;
}

const char *settings_tab_shape_name(SettingsTabShape shape)
{
    return shape == SETTINGS_TAB_SHAPE_SQUIRCLE ? "squircle" : "rect";
}

bool settings_parse_shell(const char *str, SettingsShell *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "auto") == 0) {
        *out = SETTINGS_SHELL_AUTO;
        return true;
    }
    if (strcmp(str, "pwsh") == 0) {
        *out = SETTINGS_SHELL_PWSH;
        return true;
    }
    if (strcmp(str, "powershell") == 0) {
        *out = SETTINGS_SHELL_WINDOWS_POWERSHELL;
        return true;
    }
    if (strcmp(str, "cmd") == 0) {
        *out = SETTINGS_SHELL_CMD;
        return true;
    }
    return false;
}

bool settings_parse_policy(const char *str, SettingsOsc52 *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "ask") == 0) {
        *out = SETTINGS_OSC52_ASK;
        return true;
    }
    if (strcmp(str, "allow") == 0) {
        *out = SETTINGS_OSC52_ALLOW;
        return true;
    }
    if (strcmp(str, "deny") == 0) {
        *out = SETTINGS_OSC52_DENY;
        return true;
    }
    return false;
}

bool settings_parse_bell(const char *str, SettingsBell *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "visual") == 0) {
        *out = SETTINGS_BELL_VISUAL;
        return true;
    }
    if (strcmp(str, "taskbar") == 0) {
        *out = SETTINGS_BELL_TASKBAR;
        return true;
    }
    if (strcmp(str, "none") == 0) {
        *out = SETTINGS_BELL_NONE;
        return true;
    }
    return false;
}

bool settings_parse_cursor_shape(const char *str, SettingsCursor *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "auto") == 0) {
        *out = SETTINGS_CURSOR_AUTO;
        return true;
    }
    if (strcmp(str, "block") == 0) {
        *out = SETTINGS_CURSOR_BLOCK;
        return true;
    }
    if (strcmp(str, "bar") == 0 || strcmp(str, "beam") == 0) {
        *out = SETTINGS_CURSOR_BAR;
        return true;
    }
    if (strcmp(str, "underline") == 0 || strcmp(str, "underscore") == 0) {
        *out = SETTINGS_CURSOR_UNDERLINE;
        return true;
    }
    if (strcmp(str, "block_hollow") == 0 ||
        strcmp(str, "hollow") == 0 ||
        strcmp(str, "outline") == 0) {
        *out = SETTINGS_CURSOR_BLOCK_HOLLOW;
        return true;
    }
    return false;
}

bool settings_parse_cursor_vfx(const char *str, uint8_t *out)
{
    if (!str || !out)
        return false;
    if (str[0] == '\0' || strcmp(str, "none") == 0 ||
        strcmp(str, "disabled") == 0 || strcmp(str, "off") == 0) {
        *out = SETTINGS_CURSOR_VFX_NONE;
        return true;
    }
    if (strcmp(str, "sonicboom") == 0 || strcmp(str, "sonic_boom") == 0 ||
        strcmp(str, "sonic-boom") == 0) {
        *out = SETTINGS_CURSOR_VFX_SONIC_BOOM;
        return true;
    }
    if (strcmp(str, "ripple") == 0) {
        *out = SETTINGS_CURSOR_VFX_RIPPLE;
        return true;
    }
    if (strcmp(str, "wireframe") == 0) {
        *out = SETTINGS_CURSOR_VFX_WIREFRAME;
        return true;
    }
    if (strcmp(str, "railgun") == 0) {
        *out = SETTINGS_CURSOR_VFX_RAILGUN;
        return true;
    }
    if (strcmp(str, "torpedo") == 0) {
        *out = SETTINGS_CURSOR_VFX_TORPEDO;
        return true;
    }
    if (strcmp(str, "pixiedust") == 0 || strcmp(str, "pixie_dust") == 0 ||
        strcmp(str, "pixie-dust") == 0) {
        *out = SETTINGS_CURSOR_VFX_PIXIE_DUST;
        return true;
    }
    return false;
}

bool settings_parse_font_rendering(const char *str, SettingsFontRendering *out)
{
    if (!str || !out)
        return false;
    if (strcmp(str, "gamma") == 0 || strcmp(str, "crisp") == 0) {
        *out = SETTINGS_FONT_RENDERING_GAMMA;
        return true;
    }
    if (strcmp(str, "standard") == 0 || strcmp(str, "classic") == 0 ||
        strcmp(str, "oled") == 0) {
        *out = SETTINGS_FONT_RENDERING_STANDARD;
        return true;
    }
    if (strcmp(str, "hidpi") == 0 || strcmp(str, "hi-dpi") == 0 ||
        strcmp(str, "smooth") == 0 || strcmp(str, "retina") == 0) {
        *out = SETTINGS_FONT_RENDERING_HIDPI;
        return true;
    }
    return false;
}

unsigned settings_diff(const Settings *old, const Settings *next)
{
    unsigned diff = 0;

    if (strcmp(old->font, next->font) || old->point_size != next->point_size ||
        old->cell_height != next->cell_height ||
        old->cell_width != next->cell_width ||
        old->font_rendering != next->font_rendering ||
        old->font_fallback_count != next->font_fallback_count) {
        diff |= SETTINGS_DIFF_FONT;
    } else {
        for (int i = 0; i < old->font_fallback_count; i++) {
            if (strcmp(old->font_fallback[i], next->font_fallback[i])) {
                diff |= SETTINGS_DIFF_FONT;
                break;
            }
        }
    }
    if (old->ligatures != next->ligatures)
        diff |= SETTINGS_DIFF_LIGATURES;
    if (memcmp(&old->colors, &next->colors, sizeof old->colors) ||
        old->theme_follow_system != next->theme_follow_system ||
        strcmp(old->theme_light, next->theme_light) != 0 ||
        strcmp(old->theme_dark, next->theme_dark) != 0)
        diff |= SETTINGS_DIFF_COLORS;
    if (memcmp(&old->keys, &next->keys, sizeof old->keys))
        diff |= SETTINGS_DIFF_KEYS;
    if (old->panel_opacity != next->panel_opacity ||
        old->corner_radius != next->corner_radius ||
        old->backdrop != next->backdrop ||
        strcmp(old->background_image, next->background_image) != 0 ||
        old->background_image_opacity != next->background_image_opacity ||
        old->background_image_fit != next->background_image_fit ||
        old->background_image_align_x != next->background_image_align_x ||
        old->background_image_align_y != next->background_image_align_y ||
        old->decoration != next->decoration ||
        old->title_bar != next->title_bar ||
        old->tab_bar != next->tab_bar ||
        old->tab_shape != next->tab_shape ||
        old->padding_left != next->padding_left ||
        old->padding_right != next->padding_right ||
        old->padding_top != next->padding_top ||
        old->padding_bottom != next->padding_bottom ||
        old->pane_cards != next->pane_cards ||
        old->pane_gap != next->pane_gap ||
        old->pane_padding != next->pane_padding ||
        old->pane_radius != next->pane_radius ||
        old->panel_radius != next->panel_radius ||
        old->statusbar != next->statusbar ||
        old->top_bar != next->top_bar ||
        strcmp(old->language, next->language) != 0 ||
        old->high_contrast != next->high_contrast ||
        old->reduced_motion != next->reduced_motion ||
        old->program_status_width != next->program_status_width ||
        old->program_status_marquee != next->program_status_marquee ||
        old->program_status_icon_count != next->program_status_icon_count ||
        memcmp(old->program_status_icons, next->program_status_icons,
               sizeof old->program_status_icons) != 0)
        diff |= SETTINGS_DIFF_WINDOW;
    if (old->copy_on_select != next->copy_on_select ||
        old->shell != next->shell ||
        old->osc52 != next->osc52 ||
        old->notifications != next->notifications ||
        old->program_status_notifications != next->program_status_notifications ||
        old->bell != next->bell ||
        old->scrollback_lines != next->scrollback_lines ||
        old->cursor_shape != next->cursor_shape ||
        old->command_argc != next->command_argc ||
        strcmp(old->cwd, next->cwd) != 0 ||
        old->env_count != next->env_count ||
        old->ipc != next->ipc ||
        strcmp(old->ipc_path, next->ipc_path) != 0 ||
        strcmp(old->copilot_host, next->copilot_host) != 0 ||
        old->copilot_poll_seconds != next->copilot_poll_seconds ||
        old->agent_approval != next->agent_approval ||
        old->agent_approval_timeout != next->agent_approval_timeout ||
        old->agent_ledger != next->agent_ledger)
        diff |= SETTINGS_DIFF_TERMINAL;
    for (int i = 0; i < old->command_argc && i < next->command_argc; i++) {
        if (strcmp(old->command[i], next->command[i]))
            diff |= SETTINGS_DIFF_TERMINAL;
    }
    for (int i = 0; i < old->env_count && i < next->env_count; i++) {
        if (strcmp(old->env[i].key, next->env[i].key) ||
            strcmp(old->env[i].value, next->env[i].value))
            diff |= SETTINGS_DIFF_TERMINAL;
    }
    if (old->cursor_fx != next->cursor_fx ||
        old->cursor_antialiasing != next->cursor_antialiasing ||
        old->cursor_animation_length != next->cursor_animation_length ||
        old->cursor_short_animation_length != next->cursor_short_animation_length ||
        old->cursor_trail_size != next->cursor_trail_size ||
        old->cursor_animate_in_insert_mode != next->cursor_animate_in_insert_mode ||
        old->cursor_unfocused_outline_width != next->cursor_unfocused_outline_width ||
        old->cursor_smooth_blink != next->cursor_smooth_blink ||
        old->cursor_vfx_mode != next->cursor_vfx_mode ||
        old->cursor_vfx_opacity != next->cursor_vfx_opacity ||
        old->cursor_vfx_particle_lifetime != next->cursor_vfx_particle_lifetime ||
        old->cursor_vfx_highlight_lifetime != next->cursor_vfx_highlight_lifetime ||
        old->cursor_vfx_particle_density != next->cursor_vfx_particle_density ||
        old->cursor_vfx_particle_speed != next->cursor_vfx_particle_speed ||
        old->cursor_vfx_particle_phase != next->cursor_vfx_particle_phase ||
        old->cursor_vfx_particle_curl != next->cursor_vfx_particle_curl)
        diff |= SETTINGS_DIFF_CURSOR;
    return diff;
}

bool config_directory(char *out, size_t capacity)
{
    const char *base = nullptr;
    int written;

    if (!out || capacity == 0)
        return false;

#ifdef _WIN32
    base = SDL_getenv("APPDATA");
    if (base && base[0]) {
        written = snprintf(out, capacity, "%s\\%s", base, SETTINGS_APP_DIR);
        return written >= 0 && (size_t)written < capacity;
    }
    base = SDL_getenv("XDG_CONFIG_HOME");
    if (base && base[0]) {
        written = snprintf(out, capacity, "%s\\%s", base, SETTINGS_APP_DIR);
        return written >= 0 && (size_t)written < capacity;
    }
    base = SDL_getenv("USERPROFILE");
    if (!base || !base[0])
        base = SDL_getenv("HOME");
    if (!base || !base[0])
        return false;
    written = snprintf(out, capacity, "%s\\.config\\%s", base, SETTINGS_APP_DIR);
#else
    base = SDL_getenv("XDG_CONFIG_HOME");
    if (base && base[0]) {
        written = snprintf(out, capacity, "%s/%s", base, SETTINGS_APP_DIR);
    } else {
        const char *home = SDL_getenv("HOME");
        if (!home || !home[0])
            return false;
        written = snprintf(out, capacity, "%s/.config/%s", home,
                           SETTINGS_APP_DIR);
    }
#endif
    return written >= 0 && (size_t)written < capacity;
}

bool config_path(const char *name, char *out, size_t capacity)
{
    char directory[512];
    int written;

    if (!name || !out || capacity == 0)
        return false;
    if (!config_directory(directory, sizeof directory))
        return false;
    written = snprintf(out, capacity, "%s/%s", directory, name);
    return written >= 0 && (size_t)written < capacity;
}

bool settings_path(char *out, size_t capacity)
{
    return config_path(SETTINGS_FILE_NAME, out, capacity);
}

void config_create_directory(const char *path)
{
    char directory[512];
    char *slash;
    size_t length = strlen(path);

    if (length >= sizeof directory)
        return;
    memcpy(directory, path, length + 1);
    slash = strrchr(directory, '/');
    if (!slash)
        slash = strrchr(directory, '\\');
    if (!slash)
        return;
    *slash = '\0';
    SDL_CreateDirectory(directory);
}

bool settings_load_lua(Settings *settings, LuaEngine **engine_out,
                       char *error, size_t error_capacity)
{
    char dir[512] = "";
    char path[512] = "";
    SDL_PathInfo info;
    LuaEngine *engine;

    if (error && error_capacity)
        error[0] = '\0';
    if (!settings)
        return false;

    settings_default(settings);
    if (!config_directory(dir, sizeof dir) || !settings_path(path, sizeof path)) {
        if (engine_out)
            *engine_out = lua_engine_create("", error, error_capacity);
        return false;
    }

    config_create_directory(path);
    engine = lua_engine_create(dir, error, error_capacity);
    if (!engine) {
        if (engine_out)
            *engine_out = nullptr;
        return false;
    }

    if (!SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE) {
        if (engine_out) {
            lua_engine_load_plugins(engine);   /* IP-303: plugins need no termica.lua */
            *engine_out = engine;
        } else
            lua_engine_destroy(engine);
        return false;
    }

    if (!lua_engine_load_file(engine, path, settings, error, error_capacity)) {
        settings_default(settings);
        if (error && error[0])
            fprintf(stderr, "settings: %s: %s\n", path, error);
        /* Keep a clean VM without broken half-registered hooks. */
        lua_engine_destroy(engine);
        engine = lua_engine_create(dir, nullptr, 0);
        if (engine_out)
            *engine_out = engine;
        else
            lua_engine_destroy(engine);
        return false;
    }

    if (engine_out) {
        lua_engine_load_plugins(engine);
        *engine_out = engine;
    } else
        lua_engine_destroy(engine);
    return true;
}

bool settings_evaluate_lua(Settings *out_settings, LuaEngine **out_engine,
                           char *error, size_t error_capacity)
{
    char dir[512] = "";
    char path[512] = "";
    SDL_PathInfo info;
    LuaEngine *candidate_engine;

    if (error && error_capacity)
        error[0] = '\0';
    if (!out_settings || !out_engine)
        return false;

    if (!config_directory(dir, sizeof dir) || !settings_path(path, sizeof path)) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "cannot locate configuration directory");
        return false;
    }
    if (!SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE) {
        if (error && error_capacity)
            snprintf(error, error_capacity, "cannot read termica.lua");
        return false;
    }

    candidate_engine = lua_engine_create(dir, error, error_capacity);
    if (!candidate_engine)
        return false;

    settings_default(out_settings);
    if (!lua_engine_load_file(candidate_engine, path, out_settings,
                              error, error_capacity)) {
        lua_engine_destroy(candidate_engine);
        return false;
    }

    lua_engine_load_plugins(candidate_engine);
    *out_engine = candidate_engine;
    return true;
}

bool settings_reload_lua(Settings *settings, LuaEngine **engine_out,
                         unsigned *diff, char *error, size_t error_capacity)
{
    LuaEngine *candidate_engine = nullptr;
    Settings candidate_settings;

    if (diff)
        *diff = 0;
    if (!settings || !engine_out)
        return false;
    if (!settings_evaluate_lua(&candidate_settings, &candidate_engine,
                               error, error_capacity))
        return false;

    if (diff)
        *diff = settings_diff(settings, &candidate_settings);
    lua_engine_destroy(*engine_out);
    *engine_out = candidate_engine;
    *settings = candidate_settings;
    return true;
}

const char *settings_appearance_theme(const Settings *settings, bool light)
{
    const char *name = light ? settings->theme_light : settings->theme_dark;
    return name[0] ? name : (light ? "light" : "dark");
}

/* Nerd Font icons for common programs that report OSC 7501 status. Every
 * glyph is present in the bundled Lilex Nerd Font. */
static const struct { const char *app; const char *icon; } builtin_app_icons[] = {
    { "cargo",       "" }, { "rustc",      "" },
    { "npm",         "" }, { "pnpm",       "" },
    { "node",        "" }, { "yarn",       "" },
    { "docker",      "" }, { "podman",     "" },
    { "git",         "" }, { "go",         "" },
    { "python",      "" }, { "pip",        "" },
    { "uv",          "" }, { "pytest",     "" },
    { "java",        "" }, { "gradle",     "" },
    { "mvn",         "" }, { "zig",        "" },
    { "brew",        "" }, { "terraform",  "\U000F1062" },
    { "tofu",        "\U000F1062" }, { "kubectl", "\U000F10FE" },
    { "helm",        "\U000F10FE" }, { "dotnet",  "\U000F0AAE" },
    { "msbuild",     "\U000F0AAE" }, { "code",    "" },
    { "make",        "" }, { "cmake",      "" },
    { "ninja",       "" }, { "just",       "" },
    { "claude-code", "\U000F06A9" }, { "claude", "\U000F06A9" },
    { "codex",       "\U000F06A9" }, { "gemini", "\U000F06A9" },
    { "aider",       "\U000F06A9" }, { "opencode", "\U000F06A9" },
    { "copilot",     "" }, { "demo",       "\U000F0093" },
};

const char *settings_program_status_icon(const Settings *settings, const char *app)
{
    if (!app || !app[0])
        return nullptr;
    for (int i = 0; settings && i < settings->program_status_icon_count; i++)
        if (strcmp(settings->program_status_icons[i].app, app) == 0)
            return settings->program_status_icons[i].icon[0]
                 ? settings->program_status_icons[i].icon : nullptr;
    for (size_t i = 0; i < SDL_arraysize(builtin_app_icons); i++)
        if (strcmp(builtin_app_icons[i].app, app) == 0)
            return builtin_app_icons[i].icon;
    return nullptr;
}