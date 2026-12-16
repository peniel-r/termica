/* termica - opt-in layout autosave and attach on launch. See autosave.h. */
#include "autosave.h"

#include "app.h"
#include "mux_ipc.h"
#include "session_store.h"
#include "settings.h"
#include "toast.h"
#include "i18n.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* One window per config folder owns the autosave, so two windows never
 * restore the same shells twice or overwrite each other's layout. When the
 * owner exits, the next window to check takes over. */
static bool claim(App *app)
{
    AutosaveState *a = &app->autosave;
    if (a->owner == 1)
        return true;
#ifdef _WIN32
    char dir[1024];
    wchar_t name[64];
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    if (!config_path("sessions", dir, sizeof dir))
        return false;
    for (const unsigned char *p = (const unsigned char *)dir; *p; p++) {
        unsigned char c = (unsigned char)SDL_tolower(*p == '\\' ? '/' : *p);
        hash = (hash ^ c) * UINT64_C(0x100000001b3);
    }
    swprintf(name, sizeof name / sizeof name[0], L"Local\\termica-autosave-%016llx",
             (unsigned long long)hash);
    HANDLE lock = CreateMutexW(nullptr, FALSE, name);
    if (!lock)
        return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        /* Someone holds it; take it only if they are gone. */
        DWORD wait = WaitForSingleObject(lock, 0);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
            CloseHandle(lock);
            a->owner = -1;
            return false;
        }
    } else if (WaitForSingleObject(lock, 0) != WAIT_OBJECT_0) {
        CloseHandle(lock);
        a->owner = -1;
        return false;
    }
    a->lock = lock;
#endif
    /* Other platforms are not gated yet (Windows 11 first): every window
     * owns its autosave there. */
    a->owner = 1;
    return true;
}

static bool write_now(App *app)
{
    AutosaveState *a = &app->autosave;
    uint64_t hash;
    if (!session_store_fingerprint(&app->layout, &hash))
        return false;
    if (a->have_hash && hash == a->last_hash)
        return true;
    if (!session_store_save(&app->layout, nullptr, AUTOSAVE_NAME)) {
        a->failures++;
        return false;
    }
    a->last_hash = hash;
    a->have_hash = true;
    a->saves++;
    return true;
}

const char *autosave_launch_attach(const App *app)
{
    const char *name = app->settings.attach;
    return name[0] && mux_ipc_is_listening(name) ? name : nullptr;
}

bool autosave_restore(App *app)
{
    if (!app->settings.autosave || !claim(app))
        return false;
    SavedSession probe;
    if (!session_store_load(nullptr, AUTOSAVE_NAME, &probe))
        return false;
    session_store_free(&probe);
    if (!app_restore_session(app, AUTOSAVE_NAME)) {
        toast_show(TOAST_ERROR, TR("Could not restore the autosaved layout"));
        return false;
    }
    app->autosave.restored = true;
    return true;
}

void autosave_tick(App *app)
{
    AutosaveState *a = &app->autosave;
    if (!app->settings.autosave || app->mux || app->layout.pane_count == 0)
        return;
    uint64_t now = SDL_GetTicks();
    if (now < a->next_ms)
        return;
    a->next_ms = now + (uint64_t)app->settings.autosave_seconds * 1000u;
    if (claim(app))
        (void)write_now(app);
}

void autosave_exit(App *app)
{
    if (!app->settings.autosave || app->mux || app->mux_failed || !claim(app))
        return;
    if (app->layout.pane_count == 0)
        (void)session_store_remove(nullptr, AUTOSAVE_NAME);
    else
        (void)write_now(app);
}

void autosave_free(App *app)
{
#ifdef _WIN32
    if (app->autosave.lock) {
        ReleaseMutex(app->autosave.lock);
        CloseHandle(app->autosave.lock);
    }
#endif
    app->autosave.lock = nullptr;
    app->autosave.owner = 0;
}
