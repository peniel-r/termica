/* termica - security and privacy dashboard and secure input. See policy_ui.h. */
#include "policy_ui.h"

#include "app.h"
#include "chrome.h"
#include "glyph.h"
#include "i18n.h"
#include "json.h"
#include "layout.h"
#include "lua_engine.h"
#include "palette.h"
#include "palette_ui.h"
#include "project_ui.h"
#include "toast.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

static const char *policy_name(SettingsOsc52 p)
{
    switch (p) {
    case SETTINGS_OSC52_ASK:   return "ask";
    case SETTINGS_OSC52_ALLOW: return "allow";
    case SETTINGS_OSC52_DENY:  return "deny";
    }
    return "deny";
}

static const char *policy_label(SettingsOsc52 p)
{
    switch (p) {
    case SETTINGS_OSC52_ASK:   return TR("ask");
    case SETTINGS_OSC52_ALLOW: return TR("allow");
    case SETTINGS_OSC52_DENY:  return TR("deny");
    }
    return TR("deny");
}

static const char *on_off(bool on)
{
    return on ? TR("on") : TR("off");
}

static const char *state_label(const char *state)
{
    if (!strcmp(state, "loaded"))   return TR("loaded");
    if (!strcmp(state, "disabled")) return TR("disabled");
    if (!strcmp(state, "blocked"))  return TR("blocked");
    if (!strcmp(state, "failed"))   return TR("failed");
    return state;
}

static void row(Palette *p, const char *key, const char *label, const char *detail)
{
    (void)palette_add(p, PALETTE_POLICY, 0, label, detail, key);
}

static void fill(App *app)
{
    Palette *p = &app->palette;
    const Settings *s = &app->settings;
    char label[PALETTE_LABEL_MAX], detail[PALETTE_DETAIL_MAX];
    int trusted = 0, refused = 0;

    snprintf(label, sizeof label, TR("Secure input: %s"), on_off(app->secure_input));
    row(p, "policy:secure", label, TR("Enter turns it on or off"));

    snprintf(label, sizeof label, TR("Programs reading the clipboard (OSC 52): %s"), policy_label(s->osc52));
    row(p, "policy:osc52", label, "terminal.osc52");
    snprintf(label, sizeof label, TR("Copy on select: %s"), on_off(s->copy_on_select));
    row(p, "policy:copy", label, "terminal.copy_on_select");
    snprintf(label, sizeof label, TR("Desktop notifications from programs (OSC 9/777): %s"),
             policy_label(s->notifications));
    row(p, "policy:notify", label, "terminal.notifications");
    snprintf(label, sizeof label, TR("Agent status notifications (OSC 7501): %s"),
             on_off(s->program_status_notifications));
    row(p, "policy:status", label, "terminal.program_status_notifications");
    snprintf(label, sizeof label, TR("Approve agent commands before they run: %s"), on_off(s->agent_approval));
    row(p, "policy:approval", label, "terminal.agent_approval");
    snprintf(label, sizeof label, TR("Control pipe for scripts and agents (IPC): %s"), on_off(s->ipc));
    row(p, "policy:ipc", label, "terminal.ipc");
    snprintf(label, sizeof label, "%s",
             app->recording.active ? TR("Recording: this window is recording a pane") : TR("Recording: off"));
    row(p, "policy:record", label,
        s->record_input ? TR("keystrokes included (terminal.record_input)")
                        : TR("keystrokes left out (terminal.record_input)"));

    project_ui_trust_counts(app, &trusted, &refused);
    snprintf(label, sizeof label, TR("Project folders: %d trusted, %d refused"), trusted, refused);
    row(p, "policy:projects", label, TR("Enter forgets the answer for this project"));

    if (lua_engine_plugin_count(app->lua) == 0) {
        row(p, "policy:plugins", TR("Plugins: none installed"), "termica plugin install");
    }
    for (int i = 0; i < lua_engine_plugin_count(app->lua); i++) {
        LuaPluginInfo info;
        char key[PALETTE_KEY_MAX];
        if (!lua_engine_plugin_info(app->lua, i, &info))
            continue;
        snprintf(label, sizeof label, TR("Plugin %s %s: %s"), info.name, info.version, state_label(info.state));
        snprintf(detail, sizeof detail, "%s", info.granted[0] ? info.granted : TR("no capabilities"));
        snprintf(key, sizeof key, "policy:plugin:%s", info.name);
        row(p, key, label, detail);
    }
}

void policy_ui_open(App *app)
{
    palette_ui_open(app, "");
    palette_clear(&app->palette);
    app->palette_policy = true;     /* typing filters; rows are never in the MRU */
    fill(app);
    palette_set_query(&app->palette, "");
}

void policy_ui_pick(App *app, const char *key)
{
    char message[512];

    if (!strcmp(key, "policy:secure")) {
        policy_ui_set_secure_input(app, !app->secure_input);
        policy_ui_open(app);
        return;
    }
    if (!strcmp(key, "policy:projects")) {
        project_ui_revoke(app);
        return;
    }
    if (!strncmp(key, "policy:plugin:", 14)) {
        const char *name = key + 14;
        for (int i = 0; i < lua_engine_plugin_count(app->lua); i++) {
            LuaPluginInfo info;
            if (lua_engine_plugin_info(app->lua, i, &info) && !strcmp(info.name, name)) {
                if (info.reason[0])
                    snprintf(message, sizeof message, "%s: %s", name, info.reason);
                else
                    snprintf(message, sizeof message,
                             TR("Change what %s may do with `termica plugin revoke %s` or `termica plugin disable %s`"),
                             name, name, name);
                toast_show(TOAST_INFO, message);
                return;
            }
        }
        return;
    }
    if (!strcmp(key, "policy:plugins")) {
        toast_show(TOAST_INFO, TR("Install plugins with `termica plugin install`; see docs/plugins.md"));
        return;
    }
    {
        static const struct { const char *key, *setting; } SETTINGS[] = {
            { "policy:osc52", "terminal.osc52" },
            { "policy:copy", "terminal.copy_on_select" },
            { "policy:notify", "terminal.notifications" },
            { "policy:status", "terminal.program_status_notifications" },
            { "policy:approval", "terminal.agent_approval" },
            { "policy:ipc", "terminal.ipc" },
            { "policy:record", "terminal.record_input" },
        };
        for (size_t i = 0; i < sizeof SETTINGS / sizeof SETTINGS[0]; i++) {
            if (!strcmp(key, SETTINGS[i].key)) {
                snprintf(message, sizeof message, TR("Change %s in termica.lua; it reloads by itself"),
                         SETTINGS[i].setting);
                toast_show(TOAST_INFO, message);
                return;
            }
        }
    }
}

void policy_ui_set_secure_input(App *app, bool on)
{
    if (app->secure_input == on)
        return;
    app->secure_input = on;
    if (app->recording.active)
        app->recording.cast.input_paused = on;
    toast_show(TOAST_INFO, on ? TR("Secure input on: keystrokes are not recorded, and Lua key bindings, "
                                   "plugins and IPC cannot read the terminal")
                              : TR("Secure input off"));
    app->needs_redraw = true;
}

void policy_ui_draw_badge(App *app)
{
    const Pane *pane;
    const char *label;
    size_t n;
    float s, cw, ch, w, h, x, y;

    if (!app->secure_input)
        return;
    pane = layout_active_pane(&app->layout);
    if (!pane || !pane->visible)
        return;
    label = TR("Secure input");
    n = strlen(label);
    s = app->display_scale;
    cw = (float)app->glyphs.cell_width;
    ch = (float)app->glyphs.cell_height;
    w = (float)(SDL_utf8strlen(label) + 2) * cw;
    h = ch + 6.0f * s;
    x = (float)(pane->x + pane->w) - w - 8.0f * s;
    y = (float)pane->y + 6.0f * s;
    if (app->recording.active && app->recording.pane_id == pane->id)
        y += h + 4.0f * s;                     /* below the REC badge */
    chrome_fill_rect(app->renderer, x, y, w, h, (SDL_Color){ 176, 112, 0, 240 });
    glyphs_draw_text(&app->glyphs, label, n, x + cw, y + 3.0f * s, false, false,
                     (SDL_Color){ 255, 255, 255, 255 });
}

void policy_ui_state_json(App *app, JsonBuf *out)
{
    const Settings *s = &app->settings;
    int trusted = 0, refused = 0;

    project_ui_trust_counts(app, &trusted, &refused);
    jbuf_append(out, ",\"policy\":{\"open\":");
    jbuf_append_bool(out, app->palette.open && app->palette_policy);
    jbuf_append(out, ",\"secure_input\":");
    jbuf_append_bool(out, app->secure_input);
    jbuf_append(out, ",\"osc52\":");
    jbuf_append_cstr(out, policy_name(s->osc52));
    jbuf_append(out, ",\"copy_on_select\":");
    jbuf_append_bool(out, s->copy_on_select);
    jbuf_append(out, ",\"notifications\":");
    jbuf_append_cstr(out, policy_name(s->notifications));
    jbuf_append(out, ",\"program_status_notifications\":");
    jbuf_append_bool(out, s->program_status_notifications);
    jbuf_append(out, ",\"agent_approval\":");
    jbuf_append_bool(out, s->agent_approval);
    jbuf_append(out, ",\"ipc\":");
    jbuf_append_bool(out, s->ipc);
    jbuf_append(out, ",\"recording\":");
    jbuf_append_bool(out, app->recording.active);
    jbuf_append(out, ",\"record_input\":");
    jbuf_append_bool(out, s->record_input);
    jbuf_append(out, ",\"recording_input_paused\":");
    jbuf_append_bool(out, app->recording.active && app->recording.cast.input_paused);
    jbuf_append(out, ",\"trusted_projects\":");
    jbuf_append_int(out, trusted);
    jbuf_append(out, ",\"refused_projects\":");
    jbuf_append_int(out, refused);
    jbuf_append(out, "}");
}
