/*
 * termica - persistent UI overrides stored separately from termica.lua.
 *
 * Interactive hotkeys (opacity, backdrop, tab bar, etc.) persist to
 * ui_overrides.toml so user-authored Lua code in termica.lua is never
 * overwritten. When termica.lua explicitly changes one of those keys on
 * reload, reconciliation clears the stale UI override.
 *
 * Strict C23.
 */
#ifndef TERMICA_UI_SETTINGS_H
#define TERMICA_UI_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include "colors.h"

typedef struct App App;
typedef struct Settings Settings;

typedef struct UiOverrides {
    bool  has_opacity;
    float opacity;
    bool  has_backdrop;
    int   backdrop;
    bool  has_statusbar;
    bool  statusbar;
    bool  has_top_bar;
    bool  top_bar;
    bool  has_tab_bar;
    bool  tab_bar;
    bool  has_theme;
    char  theme[COLOR_SCHEME_NAME_MAX];
    bool  has_high_contrast;   /* IP-301: A11Y_ON or A11Y_OFF */
    uint8_t high_contrast;
    bool  has_reduced_motion;
    uint8_t reduced_motion;
} UiOverrides;

/* Path of ui_overrides.toml in the configuration directory. */
bool ui_overrides_path(char *out, size_t capacity);
void ui_overrides_load(UiOverrides *out);
bool ui_overrides_load_path(const char *path, UiOverrides *out);
bool ui_overrides_save(const UiOverrides *ov);
bool ui_overrides_save_path(const char *path, const UiOverrides *ov);

void ui_overrides_apply(const UiOverrides *ov, Settings *settings);

/* Clear any override whose underlying termica.lua base setting changed.
 * Returns true if any override flag was cleared. */
bool ui_overrides_reconcile(UiOverrides *ov, const Settings *prev_base,
                            const Settings *next_base);

/* Update App's UiOverrides from App.settings for `key` and persist atomically. */
void ui_settings_save(App *app, const char *key);

#endif /* TERMICA_UI_SETTINGS_H */
