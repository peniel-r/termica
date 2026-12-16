/*
 * termica - drag-and-drop path insertion (IP-004). See drop.h.
 */

#include "drop.h"

#include "app.h"
#include "session.h"
#include "settings.h"
#include "toast.h"
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Room for SHELL_PATH_MAX_DROP long quoted paths. */
constexpr size_t DROP_TEXT_MAX = 64 * 1024;

void drop_reset(DropState *drop)
{
    if (!drop)
        return;
    for (int i = 0; i < drop->count; i++)
        free(drop->paths[i]);
    memset(drop, 0, sizeof *drop);
}

static void drop_add(DropState *drop, const char *path)
{
    char *copy;
    size_t length;

    if (!path || !path[0])
        return;
    if (drop->count >= SHELL_PATH_MAX_DROP) {
        drop->overflow++;
        return;
    }
    length = strlen(path);
    copy = malloc(length + 1);
    if (!copy) {
        drop->overflow++;
        return;
    }
    memcpy(copy, path, length + 1);
    drop->paths[drop->count++] = copy;
}

/* The shell a mux replica runs is chosen by the daemon from the same
 * settings, so classify what those settings would start. */
static ShellKind kind_from_settings(const Settings *settings)
{
    if (settings->command_argc > 0)
        return shell_kind_of(settings->command[0]);
    switch (settings->shell) {
    case SETTINGS_SHELL_PWSH:
        return SHELL_KIND_PWSH;
    case SETTINGS_SHELL_WINDOWS_POWERSHELL:
        return SHELL_KIND_WINDOWS_POWERSHELL;
    case SETTINGS_SHELL_CMD:
        return SHELL_KIND_CMD;
    default:
        break;
    }
#ifdef _WIN32
    {
        wchar_t *line = pty_shell_for(0);
        ShellKind kind = SHELL_KIND_UNKNOWN;

        if (line) {
            char *utf8 = SDL_iconv_string("UTF-8", "WCHAR_T",
                                          (const char *)line,
                                          (wcslen(line) + 1) *
                                              sizeof(wchar_t));
            kind = shell_kind_of(utf8);
            SDL_free(utf8);
            free(line);
        }
        return kind;
    }
#else
    return shell_kind_of(SDL_getenv("SHELL"));
#endif
}

static const char *reason_text(ShellQuoteResult reason)
{
    switch (reason) {
    case SHELL_QUOTE_CONTROL:
        return TR("names with control or text-direction characters are never "
                  "inserted");
    case SHELL_QUOTE_UNMAPPABLE:
        return TR("this shell cannot address that path");
    case SHELL_QUOTE_TOO_LONG:
        return TR("too many or too long");
    default:
        return "";
    }
}

static bool is_directory(const char *path)
{
    SDL_PathInfo info;

    return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

/* Ctrl+drop: a new tab in the dropped folder, or in a file's folder. */
static void open_tab_at(App *app, const char *path)
{
    char parent[1024];
    const char *folder = path;
    SessionSpawnOptions opts = { 0 };

    if (!is_directory(path)) {
        if (!shell_path_parent(path, parent, sizeof parent) ||
            !is_directory(parent)) {
            toast_show(TOAST_WARNING, TR("Dropped item has no folder to open"));
            return;
        }
        folder = parent;
    }
    opts.cwd = folder;
    if (!app_new_tab_ex(app, &opts, true, nullptr))
        toast_show(TOAST_WARNING, TR("Could not open a tab in the dropped folder"));
}

static void insert_paths(App *app, DropState *drop, float x, float y)
{
    Tab *tab = layout_active_tab(&app->layout);
    Pane *pane = nullptr;
    Session *s;
    ShellKind kind;
    ShellQuoteResult reason = SHELL_QUOTE_OK;
    int skipped = 0;
    int written;
    char *text;
#ifdef _WIN32
    const bool windows = true;
#else
    const bool windows = false;
#endif

    /* The pane under the drop point is the target, as with a click. */
    if (tab)
        pane = layout_pane_at(&app->layout, tab,
                              (int)(x * app->display_scale),
                              (int)(y * app->display_scale));
    if (pane && pane->session != app_active_session(app))
        app_focus_pane(app, pane->id);
    s = app_active_session(app);
    if (!s || s->shell_exited || (!s->pty && !s->remote_send)) {
        toast_show(TOAST_WARNING, TR("No running program to receive the paths"));
        return;
    }

    kind = s->shell_kind;
    if (kind == SHELL_KIND_UNKNOWN && s->remote_send)
        kind = kind_from_settings(&app->settings);

    text = malloc(DROP_TEXT_MAX);
    if (!text) {
        toast_show(TOAST_ERROR, TR("Out of memory"));
        return;
    }
    written = shell_format_paths(kind, windows,
                                 (const char *const *)drop->paths,
                                 drop->count, text, DROP_TEXT_MAX, &skipped,
                                 &reason);
    if (drop->overflow > 0) {
        skipped += drop->overflow;
        reason = SHELL_QUOTE_TOO_LONG;
    }
    if (written > 0 && !session_paste_text(s, text, strlen(text))) {
        skipped += written;
        written = 0;
    }
    free(text);

    if (skipped > 0) {
        char message[200];

        snprintf(message, sizeof message,
                 TRN(skipped, "Skipped %d dropped item: %s", "Skipped %d dropped items: %s"),
                 skipped, reason_text(reason));
        toast_show(TOAST_WARNING, message);
    }
    if (written > 0)
        SDL_RaiseWindow(app->window);
    app->needs_redraw = true;
}

void drop_handle_event(App *app, const SDL_DropEvent *event)
{
    DropState *drop = &app->drop;

    switch (event->type) {
    case SDL_EVENT_DROP_BEGIN:
        drop_reset(drop);
        drop->active = true;
        break;
    case SDL_EVENT_DROP_FILE:
        /* Some backends send files without a BEGIN. */
        if (!drop->active) {
            drop_reset(drop);
            drop->active = true;
        }
        drop_add(drop, event->data);
        break;
    case SDL_EVENT_DROP_COMPLETE:
        if (drop->count > 0) {
            if (SDL_GetModState() & SDL_KMOD_CTRL)
                open_tab_at(app, drop->paths[0]);
            else
                insert_paths(app, drop, event->x, event->y);
        } else if (drop->overflow > 0) {
            toast_show(TOAST_WARNING, TR("Dropped items could not be read"));
        }
        drop_reset(drop);
        break;
    default:
        /* DROP_POSITION needs no action; DROP_TEXT is not handled yet. */
        break;
    }
}
