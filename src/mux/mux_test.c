#include "mux_ipc.h"
#include "mux_server.h"
#include "mux_view.h"
#include "session.h"
#include "session_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    return !ok;
}

static void release_session(Pane *pane, void *unused)
{
    (void)unused;
    if (pane->session) {
        session_free(pane->session);
        free(pane->session);
    }
}

static int store_test(const char *dir)
{
    Layout layout;
    SavedSession saved = {0};
    layout_init(&layout);
    Workspace *workspace = layout_add_workspace(&layout, "work");
    Pane *first = layout_create_pane(&layout, 0, NULL);
    Tab *tab = workspace && first ? layout_add_tab(&layout, workspace, first) : NULL;
    Pane *second = layout_create_pane(&layout, 0, NULL);
    if (tab) {
        tab->color = 6;
        tab->pinned = true;
        SDL_strlcpy(tab->icon, "\xEF\x84\xB5", sizeof tab->icon);
        SDL_strlcpy(tab->title, "logs", sizeof tab->title);
    }
    bool ok = tab && second && layout_split_pane(&layout, tab, first->id, SPLIT_TOP_BOTTOM, 0.65f, second) &&
              layout_toggle_zoom(tab) && session_store_save(&layout, dir, "layout") &&
              session_store_load(dir, "layout", &saved);
    Tab *loaded = ok ? layout_active_tab(&saved.layout) : NULL;
    int failures = check(loaded && loaded->id == tab->id && loaded->active_pane_id == second->id &&
                         loaded->zoomed_pane_id == second->id && loaded->root->dir == SPLIT_TOP_BOTTOM &&
                         loaded->root->ratio > 0.64f && loaded->root->ratio < 0.66f &&
                         saved.layout.pane_count == 2,
                         "saved split layout round-trips pane IDs, ratio and focus");
    failures += check(loaded && loaded->color == 6 && loaded->pinned &&
                      strcmp(loaded->icon, "\xEF\x84\xB5") == 0 && strcmp(loaded->title, "logs") == 0,
                      "store v2 keeps a tab's name, colour, icon and pin");
    session_store_free(&saved);
    if (ok) {
        tab->active_pane_id = 0;
        failures += check(!session_store_save(&layout, dir, "layout") &&
                          session_store_load(dir, "layout", &saved) &&
                          layout_active_tab(&saved.layout)->active_pane_id == second->id,
                          "invalid save cannot replace the last valid generation");
        session_store_free(&saved);
        uint64_t none;
        failures += check(!session_store_fingerprint(&layout, &none),
                          "autosave: an unsaveable layout has no fingerprint");
        tab->active_pane_id = second->id;
        uint64_t a = 0, b = 0, c = 0;
        bool hashed = session_store_fingerprint(&layout, &a) && session_store_fingerprint(&layout, &b);
        SDL_strlcpy(tab->title, "logs2", sizeof tab->title);
        hashed = hashed && session_store_fingerprint(&layout, &c);
        failures += check(hashed && a == b && a != c,
                          "autosave: the fingerprint is stable and changes with the layout");
        failures += check(session_store_remove(dir, "layout") &&
                          !session_store_load(dir, "layout", &saved) &&
                          session_store_remove(dir, "layout"),
                          "autosave: removing a snapshot deletes it, and removing it again succeeds");
    }
    layout_free(&layout, NULL, NULL);
    char path[128];
    SDL_snprintf(path, sizeof path, "%s/session-layout.bin", dir);
    SDL_RemovePath(path);
    SDL_RemovePath(dir);
    return failures;
}

typedef struct TestDaemon {
    const char *name;
    Settings settings;
} TestDaemon;

static int SDLCALL server_thread(void *arg)
{
    TestDaemon *fixture = arg;
    return mux_server_run(fixture->name, &fixture->settings);
}

typedef struct TestView {
    Layout layout;
    MuxClient *client;
    int role;
} TestView;

static bool wait_for(TestView *view, int role, const char *text)
{
    uint64_t until = SDL_GetTicks() + 4000;
    while (SDL_GetTicks() < until) {
        MuxEvent ev;
        while (mux_client_poll(view->client, &ev)) {
            bool ok = true;
            if (ev.type == MUX_MSG_WELCOME) {
                MuxReader r = {ev.payload, ev.length, 0};
                uint32_t version;
                uint8_t actual;
                ok = mux_read_u32(&r, &version) && version == MUX_PROTO_VERSION &&
                     mux_read_str(&r, NULL, 0) && mux_read_u8(&r, &actual) && r.pos == r.len;
                if (ok)
                    view->role = actual;
            } else {
                ok = mux_view_apply(&view->layout, view->client, &ev);
            }
            mux_event_free(&ev);
            if (!ok)
                return false;
        }
        Pane *active = layout_active_pane(&view->layout);
        if (active && active->session->remote_synced && view->role == role) {
            if (!text)
                return true;
            char *actual = term_visible_text(&active->session->term, NULL);
            bool found = actual && strstr(actual, text);
            free(actual);
            if (found)
                return true;
        }
        SDL_Delay(5);
    }
    return false;
}

static bool connect_view(TestView *view, const char *name)
{
    char error[256];
    layout_init(&view->layout);
    view->role = -1;
    view->client = mux_client_connect(name, 80, 24, NULL, NULL, error, sizeof error);
    return view->client != NULL;
}

static void close_view(TestView *view)
{
    mux_client_detach(view->client);
    view->client = NULL;
    layout_free(&view->layout, release_session, NULL);
}

static bool enter(TestView *view, const char *text)
{
    const Pane *p = layout_active_pane(&view->layout);
    return p && mux_client_send_input(view->client, p->id, text, strlen(text));
}

typedef bool (*LayoutDone)(const Layout *l);

static bool pump_until(TestView *view, LayoutDone done)
{
    uint64_t until = SDL_GetTicks() + 4000;
    while (SDL_GetTicks() < until) {
        MuxEvent ev;
        while (mux_client_poll(view->client, &ev)) {
            bool ok = ev.type == MUX_MSG_WELCOME || ev.type == MUX_MSG_ERROR ||
                      ev.type == MUX_MSG_NEW_PANE || mux_view_apply(&view->layout, view->client, &ev);
            mux_event_free(&ev);
            if (!ok)
                return false;
        }
        if (done(&view->layout))
            return true;
        SDL_Delay(5);
    }
    return false;
}

static bool has_two_panes(const Layout *l)
{
    return l->pane_count == 2 && layout_active_tab(l) &&
           layout_tab_pane_count(layout_active_tab(l)) == 2;
}

static bool has_styled_tabs(const Layout *l)
{
    const Workspace *ws = layout_active_workspace(l);
    return ws && ws->tab_count == 2 && ws->tabs[0]->pinned && ws->tabs[0]->color == 3 &&
           strcmp(ws->tabs[0]->title, "build") == 0 && strcmp(ws->tabs[0]->icon, "*") == 0 &&
           !ws->tabs[1]->pinned && ws->tabs[1]->id != 0 &&
           layout_tab_pane_count(ws->tabs[0]) == 1 && layout_tab_pane_count(ws->tabs[1]) == 1;
}

/* IP-202: protocol v3 syncs tab state and moves panes between tabs. */
static int sync_test(TestView *view)
{
    Pane *first = layout_active_pane(&view->layout);
    int failures = check(first && mux_client_send_split(view->client, first->id, SPLIT_LEFT_RIGHT,
                                                        0.5f, 40, 24, NULL) &&
                         pump_until(view, has_two_panes),
                         "mux: a split reaches the controller");
    if (failures)
        return failures;
    Workspace *ws = layout_active_workspace(&view->layout);
    Tab *tab = ws->tabs[0];
    uint32_t moving = tab->active_pane_id;
    Pane *pane = layout_find_pane(&view->layout, moving);
    bool local = layout_detach_pane(&view->layout, tab, moving);
    Tab *fresh = local ? layout_add_tab(&view->layout, ws, pane) : NULL;
    if (fresh)
        fresh->unsynced = true;
    snprintf(tab->title, sizeof tab->title, "build");
    snprintf(tab->icon, sizeof tab->icon, "*");
    tab->color = 3;
    layout_set_tab_pinned(ws, 0, true);
    failures += check(fresh && mux_client_send_layout_sync(view->client, &view->layout) &&
                      pump_until(view, has_styled_tabs),
                      "mux v3: a pane moves to a new tab and tab name, colour, icon and pin sync");
    /* A sync that drops a pane is refused and changes nothing. */
    ws = layout_active_workspace(&view->layout);
    if (ws && ws->tab_count == 2) {
        Layout *l = &view->layout;
        Tab *gone = ws->tabs[1];
        ws->tabs[1] = NULL;
        ws->tab_count = 1;
        bool sent = mux_client_send_layout_sync(view->client, l);
        ws->tabs[1] = gone;
        ws->tab_count = 2;
        SDL_Delay(200);
        failures += check(sent && pump_until(view, has_styled_tabs),
                          "mux v3: a sync that loses a pane is refused");
    }
    return failures;
}

static int attach_test(const char *name)
{
#ifdef _WIN32
    const char *shell = "cmd.exe";
    const char *set = "set MUX_TEST_VAR=retained_shell_state\recho mux_ready\r";
    const char *show = "echo %MUX_TEST_VAR%\r";
#else
    const char *shell = "/bin/sh";
    const char *set = "MUX_TEST_VAR=retained_shell_state\nprintf 'mux_%s\\n' ready\n";
    const char *show = "printf '%s\\n' \"$MUX_TEST_VAR\"\n";
#endif
    TestDaemon fixture = {.name = name};
    settings_default(&fixture.settings);
    SDL_strlcpy(fixture.settings.command[0], shell, sizeof fixture.settings.command[0]);
    fixture.settings.command_argc = 1;
    SDL_Thread *thread = SDL_CreateThread(server_thread, "mux selftest", &fixture);
    if (!thread)
        return check(false, "start mux daemon fixture");
    uint64_t until = SDL_GetTicks() + 4000;
    while (!mux_ipc_is_listening(name) && SDL_GetTicks() < until)
        SDL_Delay(5);
    TestView first = {0}, second = {0};
    bool controller = connect_view(&first, name) && wait_for(&first, 1, NULL);
    int failures = check(controller, "mux controller attaches to a binary checkpoint");
    Pane *active = layout_active_pane(&first.layout);
    MuxBuf var = {0};
    if (active) {
        mux_buf_u32(&var, active->id);
        mux_buf_str(&var, "AGENT_STATE");
        mux_buf_str(&var, "working");
    }
    bool ready = controller && active && !var.oom &&
                 mux_client_send(first.client, MUX_MSG_USER_VAR, var.data, var.len) &&
                 enter(&first, set) && wait_for(&first, 1, "mux_ready");
    mux_buf_free(&var);
    bool observing = ready && connect_view(&second, name) && wait_for(&second, 0, "mux_ready");
    const char *value = observing ? term_get_user_var(&layout_active_pane(&second.layout)->session->term,
                                                     "AGENT_STATE") : NULL;
    failures += check(observing && value && strcmp(value, "working") == 0,
                      "second mux client checkpoints live output and user variables");
    close_view(&first);
    failures += check(observing && wait_for(&second, 1, NULL) && enter(&second, show) &&
                      wait_for(&second, 1, "retained_shell_state"),
                      "detach promotes an observer and preserves live shell state");
    if (second.role == 1)
        failures += sync_test(&second);
    close_view(&second);
    int killed = mux_cli_kill(name);
    SDL_WaitThread(thread, NULL);
    failures += check(killed == 0 && !mux_ipc_is_listening(name), "mux shutdown removes endpoint after joining I/O");
    return failures;
}

int mux_selftest(void)
{
    char unique[48];
    SDL_snprintf(unique, sizeof unique, "mux-test-%llu", (unsigned long long)SDL_GetTicksNS());
    return store_test(unique) + attach_test(unique);
}
