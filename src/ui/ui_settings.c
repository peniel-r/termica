/*
 * termica - persistent UI overrides stored separately in ui_overrides.toml.
 *
 * Strict C23.
 */

#include "ui_settings.h"

#include "app.h"
#include "settings.h"
#include "toast.h"
#include "i18n.h"
#include "theme.h"
#include "a11y.h"
#include "tomlc17.h"

#include <SDL3/SDL.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define UI_OVERRIDES_FILE_NAME "ui_overrides.toml"
constexpr size_t UI_OVERRIDES_MAX_BYTES = 16384;

static bool overrides_empty(const UiOverrides *ov)
{
    return !ov->has_opacity && !ov->has_backdrop && !ov->has_statusbar &&
           !ov->has_top_bar && !ov->has_tab_bar && !ov->has_theme &&
           !ov->has_high_contrast && !ov->has_reduced_motion;
}

static bool toml_number(toml_datum_t value, double *out)
{
    if (value.type == TOML_FP64) {
        *out = value.u.fp64;
        return true;
    }
    if (value.type == TOML_INT64) {
        *out = (double)value.u.int64;
        return true;
    }
    return false;
}

bool ui_overrides_load_path(const char *path, UiOverrides *out)
{
    SDL_PathInfo info;
    char *text;
    size_t length = 0;
    toml_result_t doc;
    toml_datum_t window;

    if (!out)
        return false;
    *out = (UiOverrides){};
    if (!path || !SDL_GetPathInfo(path, &info) ||
        info.type != SDL_PATHTYPE_FILE)
        return false;

    text = (char *)SDL_LoadFile(path, &length);
    if (!text)
        return false;
    if (length > UI_OVERRIDES_MAX_BYTES || length > (size_t)INT_MAX) {
        SDL_free(text);
        return false;
    }

    doc = toml_parse(text, (int)length);
    SDL_free(text);
    if (!doc.ok || doc.toptab.type != TOML_TABLE) {
        toml_free(doc);
        return false;
    }

    window = toml_get(doc.toptab, "window");
    if (window.type == TOML_TABLE) {
        for (int i = 0; i < window.u.tab.size; i++) {
            const char *key = window.u.tab.key[i];
            toml_datum_t val = window.u.tab.value[i];

            if (strcmp(key, "opacity") == 0) {
                double num;
                if (toml_number(val, &num) && isfinite(num) &&
                    num >= 0.0 && num <= 1.0) {
                    out->has_opacity = true;
                    out->opacity = (float)num;
                }
            } else if (strcmp(key, "backdrop") == 0 &&
                       val.type == TOML_STRING) {
                int backdrop = 0;
                if (settings_parse_backdrop(val.u.s, &backdrop)) {
                    out->has_backdrop = true;
                    out->backdrop = backdrop;
                }
            } else if (strcmp(key, "statusbar") == 0 &&
                       val.type == TOML_BOOLEAN) {
                out->has_statusbar = true;
                out->statusbar = val.u.boolean;
            } else if (strcmp(key, "top_bar") == 0 &&
                       val.type == TOML_BOOLEAN) {
                out->has_top_bar = true;
                out->top_bar = val.u.boolean;
            } else if (strcmp(key, "tab_bar") == 0 &&
                       val.type == TOML_BOOLEAN) {
                out->has_tab_bar = true;
                out->tab_bar = val.u.boolean;
            } else if (strcmp(key, "high_contrast") == 0 &&
                       val.type == TOML_BOOLEAN) {
                out->has_high_contrast = true;
                out->high_contrast = val.u.boolean ? A11Y_ON : A11Y_OFF;
            } else if (strcmp(key, "reduced_motion") == 0 &&
                       val.type == TOML_BOOLEAN) {
                out->has_reduced_motion = true;
                out->reduced_motion = val.u.boolean ? A11Y_ON : A11Y_OFF;
            }
        }
    }
    {
        toml_datum_t colors = toml_get(doc.toptab, "colors");
        if (colors.type == TOML_TABLE) {
            toml_datum_t theme = toml_get(colors, "theme");
            if (theme.type == TOML_STRING && theme.u.s[0] &&
                strlen(theme.u.s) < sizeof out->theme) {
                out->has_theme = true;
                SDL_strlcpy(out->theme, theme.u.s, sizeof out->theme);
            }
        }
    }
    toml_free(doc);
    return true;
}

bool ui_overrides_path(char *out, size_t capacity)
{
    return config_path(UI_OVERRIDES_FILE_NAME, out, capacity);
}

void ui_overrides_load(UiOverrides *out)
{
    char path[512];

    if (!out)
        return;
    *out = (UiOverrides){};
    if (!config_path(UI_OVERRIDES_FILE_NAME, path, sizeof path))
        return;
    (void)ui_overrides_load_path(path, out);
}

bool ui_overrides_save_path(const char *path, const UiOverrides *ov)
{
    char buf[1024];
    char temporary[640];
    static unsigned serial = 0;
    size_t used = 0;
    SDL_IOStream *stream = nullptr;

    if (!path || !ov)
        return false;

    if (overrides_empty(ov)) {
        SDL_PathInfo info;
        if (SDL_GetPathInfo(path, &info))
            return SDL_RemovePath(path);
        return true;
    }

    used += (size_t)snprintf(buf + used, sizeof buf - used,
                             "# Machine-managed UI overrides (do not edit; edit termica.lua instead)\n"
                             "[window]\n");
    if (ov->has_opacity && used < sizeof buf) {
        int hundredths = (int)(ov->opacity * 100.0f + 0.5f);
        if (hundredths < 0)
            hundredths = 0;
        if (hundredths > 100)
            hundredths = 100;
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "opacity = %d.%02d\n",
                                 hundredths / 100, hundredths % 100);
    }
    if (ov->has_backdrop && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "backdrop = \"%s\"\n",
                                 settings_backdrop_name(ov->backdrop));
    }
    if (ov->has_statusbar && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "statusbar = %s\n",
                                 ov->statusbar ? "true" : "false");
    }
    if (ov->has_top_bar && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "top_bar = %s\n",
                                 ov->top_bar ? "true" : "false");
    }
    if (ov->has_tab_bar && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "tab_bar = %s\n",
                                 ov->tab_bar ? "true" : "false");
    }
    if (ov->has_high_contrast && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "high_contrast = %s\n",
                                 ov->high_contrast == A11Y_ON ? "true" : "false");
    }
    if (ov->has_reduced_motion && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "reduced_motion = %s\n",
                                 ov->reduced_motion == A11Y_ON ? "true" : "false");
    }
    if (ov->has_theme && ov->theme[0] && used < sizeof buf) {
        used += (size_t)snprintf(buf + used, sizeof buf - used,
                                 "\n[colors]\ntheme = \"%s\"\n",
                                 ov->theme);
    }
    if (used >= sizeof buf)
        return false;

    config_create_directory(path);
    if (snprintf(temporary, sizeof temporary, "%s.termica-%llu-%u.tmp", path,
                 (unsigned long long)SDL_GetTicks(), ++serial) >=
        (int)sizeof temporary)
        return false;

    stream = SDL_IOFromFile(temporary, "wb");
    if (!stream)
        return false;
    if (SDL_WriteIO(stream, buf, used) != used) {
        SDL_CloseIO(stream);
        SDL_RemovePath(temporary);
        return false;
    }
    if (!SDL_CloseIO(stream)) {
        SDL_RemovePath(temporary);
        return false;
    }
    if (!SDL_RenamePath(temporary, path)) {
        SDL_RemovePath(temporary);
        return false;
    }
    return true;
}

bool ui_overrides_save(const UiOverrides *ov)
{
    char path[512];

    if (!ov || !config_path(UI_OVERRIDES_FILE_NAME, path, sizeof path))
        return false;
    return ui_overrides_save_path(path, ov);
}

void ui_overrides_apply(const UiOverrides *ov, Settings *settings)
{
    if (!ov || !settings)
        return;
    if (ov->has_opacity)
        settings->panel_opacity = ov->opacity;
    if (ov->has_backdrop)
        settings->backdrop = ov->backdrop;
    if (ov->has_statusbar)
        settings->statusbar = ov->statusbar;
    if (ov->has_top_bar)
        settings->top_bar = ov->top_bar;
    if (ov->has_tab_bar)
        settings->tab_bar = ov->tab_bar;
    if (ov->has_high_contrast)
        settings->high_contrast = ov->high_contrast;
    if (ov->has_reduced_motion)
        settings->reduced_motion = ov->reduced_motion;
    /* A light/dark pair follows the system; a saved pick would fight it. */
    if (ov->has_theme && ov->theme[0] && !settings->theme_follow_system) {
        ColorScheme loaded = {};
        if (theme_load(ov->theme, &loaded, nullptr, nullptr, 0))
            settings->colors = loaded;
    }
}

bool ui_overrides_reconcile(UiOverrides *ov, const Settings *prev_base,
                            const Settings *next_base)
{
    bool cleared = false;

    if (!ov || !prev_base || !next_base)
        return false;
    if (ov->has_opacity &&
        fabsf(prev_base->panel_opacity - next_base->panel_opacity) > 0.0001f) {
        ov->has_opacity = false;
        cleared = true;
    }
    if (ov->has_backdrop && prev_base->backdrop != next_base->backdrop) {
        ov->has_backdrop = false;
        cleared = true;
    }
    if (ov->has_statusbar && prev_base->statusbar != next_base->statusbar) {
        ov->has_statusbar = false;
        cleared = true;
    }
    if (ov->has_top_bar && prev_base->top_bar != next_base->top_bar) {
        ov->has_top_bar = false;
        cleared = true;
    }
    if (ov->has_tab_bar && prev_base->tab_bar != next_base->tab_bar) {
        ov->has_tab_bar = false;
        cleared = true;
    }
    if (ov->has_high_contrast && prev_base->high_contrast != next_base->high_contrast) {
        ov->has_high_contrast = false;
        cleared = true;
    }
    if (ov->has_reduced_motion && prev_base->reduced_motion != next_base->reduced_motion) {
        ov->has_reduced_motion = false;
        cleared = true;
    }
    if (ov->has_theme &&
        strcmp(prev_base->colors.scheme_name, next_base->colors.scheme_name) != 0) {
        ov->has_theme = false;
        ov->theme[0] = '\0';
        cleared = true;
    }
    return cleared;
}

void ui_settings_save(App *app, const char *key)
{
    if (!app || !key)
        return;
    if (strcmp(key, "opacity") == 0) {
        app->ui_overrides.has_opacity = true;
        app->ui_overrides.opacity = app->settings.panel_opacity;
    } else if (strcmp(key, "backdrop") == 0) {
        app->ui_overrides.has_backdrop = true;
        app->ui_overrides.backdrop = app->settings.backdrop;
    } else if (strcmp(key, "statusbar") == 0) {
        app->ui_overrides.has_statusbar = true;
        app->ui_overrides.statusbar = app->settings.statusbar;
    } else if (strcmp(key, "top_bar") == 0) {
        app->ui_overrides.has_top_bar = true;
        app->ui_overrides.top_bar = app->settings.top_bar;
    } else if (strcmp(key, "tab_bar") == 0) {
        app->ui_overrides.has_tab_bar = true;
        app->ui_overrides.tab_bar = app->settings.tab_bar;
    } else if (strcmp(key, "theme") == 0) {
        /* Following the system: the pick lasts until the next appearance
         * change or restart, so it is not written. */
        if (app->settings.theme_follow_system)
            return;
        app->ui_overrides.has_theme = true;
        SDL_strlcpy(app->ui_overrides.theme, app->settings.colors.scheme_name,
                    sizeof app->ui_overrides.theme);
    } else {
        return;
    }
    if (!ui_overrides_save(&app->ui_overrides))
        toast_show(TOAST_ERROR, TR("Could not save window override; change applies to this session only"));
}
