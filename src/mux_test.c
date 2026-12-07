/*
 * termica - self tests for native splits, VT snapshots, session store,
 * multiplexer settings, IPC named pipes / sockets, and mux server/client.
 */
#include "keys.h"
#include "layout.h"
#include "mux_client.h"
#include "mux_ipc.h"
#include "mux_proto.h"
#include "mux_server.h"
#include "session.h"
#include "session_store.h"
#include "settings.h"
#include "statusbar.h"
#include "term.h"

#include <SDL3/SDL.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static void mux_check(bool condition, const char *description, int *failures)
{
    printf("%s  %s\n", condition ? "PASS" : "FAIL", description);
    fflush(stdout);
    if (!condition)
        (*failures)++;
}

static unsigned long test_pid(void)
{
#ifdef _WIN32
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

static void test_layout(int *failures)
{
    Layout l;
    Workspace *ws1, *ws2;
    Pane *p1, *p2, *p3;
    Tab *tab;
    Pane *collected[8];
    SplitNode *div;

    layout_init(&l);
    ws1 = layout_add_workspace(&l, "work");
    p1 = layout_create_pane(&l, 0, NULL);
    tab = layout_add_tab(&l, ws1, p1);
    mux_check(ws1 && p1 && tab && layout_active_pane(&l) == p1,
              "mux: workspace, tab, and initial pane created", failures);

    p2 = layout_create_pane(&l, 0, NULL);
    mux_check(layout_split_pane(&l, tab, p1->id, SPLIT_LEFT_RIGHT, 0.5f, p2) &&
              tab->active_pane_id == p2->id &&
              layout_tab_pane_count(tab) == 2,
              "mux: horizontal split creates second pane and focuses it",
              failures);

    p3 = layout_create_pane(&l, 0, NULL);
    mux_check(layout_split_pane(&l, tab, p2->id, SPLIT_TOP_BOTTOM, 0.5f, p3) &&
              layout_tab_pane_count(tab) == 3,
              "mux: nested vertical split yields 3 panes", failures);

    layout_compute(&l, tab, 10, 20, 802, 602, 2, 10, 20);
    mux_check(p1->visible && p2->visible && p3->visible &&
              p1->x == 10 && p1->w == 400 &&
              p2->x == 412 && p2->y == 20 &&
              p3->x == 412 && p3->y > p2->y &&
              p1->columns > 0 && p1->rows > 0,
              "mux: layout_compute computes split rects and divider gaps",
              failures);

    mux_check(layout_pane_at(&l, tab, p1->x + 5, p1->y + 5) == p1 &&
              layout_pane_at(&l, tab, p3->x + 5, p3->y + 5) == p3,
              "mux: layout_pane_at hit-tests panes accurately", failures);

    div = layout_divider_at(tab, 410, 100, 2);
    mux_check(div && div->dir == SPLIT_LEFT_RIGHT,
              "mux: layout_divider_at finds vertical split divider", failures);

    tab->active_pane_id = p1->id;
    mux_check(layout_focus_direction(&l, tab, FOCUS_RIGHT) != 0 &&
              (tab->active_pane_id == p2->id || tab->active_pane_id == p3->id),
              "mux: directional focus moves right across divider", failures);

    tab->active_pane_id = p2->id;
    mux_check(layout_focus_direction(&l, tab, FOCUS_DOWN) == p3->id &&
              layout_focus_direction(&l, tab, FOCUS_LEFT) == p1->id,
              "mux: directional focus navigates down and left", failures);

    {
        float before = tab->root->ratio;
        mux_check(layout_resize_pane(tab, p1->id, FOCUS_RIGHT, 0.10f) &&
                  fabsf(tab->root->ratio - (before + 0.10f)) < 0.001f,
                  "mux: layout_resize_pane shifts ancestor divider ratio",
                  failures);
        tab->root->ratio = 0.88f;
        layout_resize_pane(tab, p1->id, FOCUS_RIGHT, 0.20f);
        mux_check(fabsf(tab->root->ratio - LAYOUT_MAX_RATIO) < 0.001f,
                  "mux: layout_resize_pane clamps ratio at max", failures);
    }

    tab->active_pane_id = p2->id;
    mux_check(layout_toggle_zoom(tab) && tab->zoomed_pane_id == p2->id,
              "mux: layout_toggle_zoom activates zoom on active pane",
              failures);
    layout_compute(&l, tab, 10, 20, 802, 602, 2, 10, 20);
    mux_check(p2->visible && p2->w == 802 && p2->h == 602 &&
              !p1->visible && !p3->visible &&
              layout_focus_direction(&l, tab, FOCUS_LEFT) == 0,
              "mux: zoomed pane occupies full area and locks directional focus",
              failures);
    mux_check(!layout_toggle_zoom(tab) && tab->zoomed_pane_id == 0,
              "mux: second zoom toggle restores split panes", failures);
    layout_compute(&l, tab, 10, 20, 802, 602, 2, 10, 20);

    mux_check(layout_swap_pane(tab, p1->id, 1) &&
              layout_collect_tab_panes(&l, tab, collected, 8) == 3 &&
              collected[0] == p2 && collected[1] == p1,
              "mux: layout_swap_pane swaps leaf positions", failures);

    mux_check(layout_close_pane(&l, tab, p2->id, NULL, NULL) &&
              layout_tab_pane_count(tab) == 2 &&
              layout_find_pane(&l, p2->id) == NULL,
              "mux: closing pane promotes sibling cleanly", failures);

    ws2 = layout_add_workspace(&l, "ops");
    mux_check(ws2 && l.workspace_count == 2 &&
              layout_active_workspace(&l) == ws2,
              "mux: second workspace created and activated", failures);

    layout_free(&l, NULL, NULL);
}

static void test_vt_format_and_session_store(int *failures)
{
    Term t1, t2;
    size_t vt_len = 0;
    char *vt = NULL;
    char *plain = NULL;
    Layout l;
    Workspace *ws;
    Pane *p1, *p2;
    Tab *tab;
    Session *s1, *s2;
    char tmp_dir[512];
    char tree_buf[256];
    SplitNode *parsed_tree;
    SavedSession *loaded;
    bool ok;

    ok = term_init(&t1, 40, 10);
    mux_check(ok, "mux: initialize source Term for VT snapshot", failures);
    if (ok) {
        const char *seq = "\x1b[32mHello Mux\x1b[0m\r\nSecond Line\x1b]7;file:///C:/sandbox/termica\x07";
        term_write(&t1, seq, strlen(seq));
        vt = term_format_vt(&t1, false, 0, &vt_len);
        mux_check(vt != NULL && vt_len > 0,
                  "mux: term_format_vt emits VT sequence snapshot", failures);

        if (vt && term_init(&t2, 40, 10)) {
            term_write(&t2, vt, vt_len);
            term_selection_cells(&t2, 0, 0, 39, 1, false);
            plain = term_selection_text(&t2, NULL);
            mux_check(plain && strstr(plain, "Hello Mux") &&
                      strstr(plain, "Second Line"),
                      "mux: VT replay restores visible terminal text", failures);
#ifdef _WIN32
            mux_check(term_pwd(&t2) &&
                      strcmp(term_pwd(&t2), "C:\\sandbox\\termica") == 0,
                      "mux: VT replay preserves OSC 7 PWD", failures);
#else
            mux_check(term_pwd(&t2) &&
                      strcmp(term_pwd(&t2), "C:/sandbox/termica") == 0,
                      "mux: VT replay preserves OSC 7 PWD", failures);
#endif
            free(plain);
            term_free(&t2);
        }
        free(vt);
        term_free(&t1);
    }

    parsed_tree = session_store_parse_tree("LR:0.4000(P1,TB:0.6500(P2,P3))");
    mux_check(parsed_tree &&
              session_store_format_tree(parsed_tree, tree_buf, sizeof tree_buf) &&
              strcmp(tree_buf, "LR:0.4000(P1,TB:0.6500(P2,P3))") == 0,
              "mux: session_store tree serialize/parse round-trip", failures);
    layout_free_tree(parsed_tree);

    snprintf(tmp_dir, sizeof tmp_dir, "termica_selftest_sess_%lu", test_pid());
    layout_init(&l);
    ws = layout_add_workspace(&l, "dev");
    s1 = (Session *)calloc(1, sizeof *s1);
    s2 = (Session *)calloc(1, sizeof *s2);
    if (ws && s1 && s2 && session_init(s1, 40, 10, NULL, NULL) &&
        session_init(s2, 40, 10, NULL, NULL)) {
        term_set_pwd(&s1->term, "C:/work/alpha");
        term_write(&s1->term, "Pane One Scrollback\r\n", 21);
        term_set_pwd(&s2->term, "C:/work/beta");
        term_write(&s2->term, "Pane Two Scrollback\r\n", 21);

        p1 = layout_create_pane(&l, 0, s1);
        p2 = layout_create_pane(&l, 0, s2);
        tab = layout_add_tab(&l, ws, p1);
        layout_split_pane(&l, tab, p1->id, SPLIT_LEFT_RIGHT, 0.35f, p2);
        SDL_strlcpy(tab->title, "build", sizeof tab->title);

        mux_check(session_store_save(&l, tmp_dir, "unit", true, 1024, 720),
                  "mux: session_store_save writes TOML and VT snapshots",
                  failures);

        loaded = (SavedSession *)calloc(1, sizeof *loaded);
        mux_check(loaded && session_store_load(tmp_dir, "unit", loaded) &&
                  loaded->workspace_count == 1 &&
                  strcmp(loaded->workspaces[0].name, "dev") == 0 &&
                  loaded->tab_count == 1 &&
                  strcmp(loaded->tabs[0].title, "build") == 0 &&
                  loaded->pane_count == 2 &&
                  strcmp(loaded->panes[0].cwd, "C:/work/alpha") == 0 &&
                  loaded->panes[0].vt_path[0] != '\0',
                  "mux: session_store_load recovers workspaces, trees, CWDs, VT paths",
                  failures);
        if (loaded && loaded->panes[0].vt_path[0]) {
            size_t rlen = 0;
            char *rdata = (char *)SDL_LoadFile(loaded->panes[0].vt_path, &rlen);
            mux_check(rdata && rlen > 0 && strstr(rdata, "Pane One") != NULL,
                      "mux: saved scrollback VT file contains pane output",
                      failures);
            SDL_free(rdata);
        }
        free(loaded);

        /* Clean up test files and directories. */
        {
            char pbuf[640];
            snprintf(pbuf, sizeof pbuf, "%s/unit.d/pane-%u.vt",
                     tmp_dir, (unsigned)p1->id);
            SDL_RemovePath(pbuf);
            snprintf(pbuf, sizeof pbuf, "%s/unit.d/pane-%u.vt",
                     tmp_dir, (unsigned)p2->id);
            SDL_RemovePath(pbuf);
            snprintf(pbuf, sizeof pbuf, "%s/unit.d", tmp_dir);
            SDL_RemovePath(pbuf);
            snprintf(pbuf, sizeof pbuf, "%s/unit.toml", tmp_dir);
            SDL_RemovePath(pbuf);
            SDL_RemovePath(tmp_dir);
        }
    }
    session_free(s1);
    session_free(s2);
    free(s1);
    free(s2);
    if (l.pane_count > 0) {
        int pi;
        for (pi = 0; pi < l.pane_count; pi++)
            if (l.panes[pi]) l.panes[pi]->session = NULL;
    }
    layout_free(&l, NULL, NULL);
}

static void test_mux_settings_and_statusbar(int *failures)
{
    Settings s;
    unsigned diff = 0;
    bool changed = false;
    char error[256];
    char out[4096];
    KeyAction act = KEY_ACTION_NONE;
    Statusbar sb;
    StatusbarState st;
    StatusbarRun runs[8];
    char line[256];

    const char *good =
        "[multiplexer]\n"
        "leader = \"Ctrl+A\"\n"
        "leader_timeout_ms = 1500\n"
        "restore_session = false\n"
        "restore_scrollback = false\n"
        "mux_mode = \"daemon\"\n"
        "split_divider_width = 4\n"
        "inactive_pane_dim = 0.25\n";

    settings_default(&s);
    mux_check(settings_reload_text(&s, good, strlen(good), &diff,
                                   error, sizeof error) &&
              (diff & SETTINGS_DIFF_MULTIPLEXER) != 0 &&
              s.mux_leader_scancode == SDL_SCANCODE_A &&
              s.mux_leader_mods == KEY_MOD_CTRL &&
              s.mux_leader_timeout_ms == 1500 &&
              !s.restore_session && !s.restore_scrollback &&
              s.mux_mode == SETTINGS_MUX_DAEMON &&
              s.split_divider_width == 4 &&
              fabsf(s.inactive_pane_dim - 0.25f) < 0.001f,
              "mux: [multiplexer] settings reload and parse", failures);

    settings_format(&s, out, sizeof out);
    {
        Settings s2;
        settings_default(&s2);
        mux_check(settings_reload_text(&s2, out, strlen(out), &diff,
                                       error, sizeof error) &&
                  s2.mux_leader_scancode == SDL_SCANCODE_A &&
                  s2.mux_mode == SETTINGS_MUX_DAEMON &&
                  s2.split_divider_width == 4,
                  "mux: [multiplexer] survives settings_format round-trip",
                  failures);
    }

    {
        const char *bad = "[multiplexer]\nsplit_divider_width = 99\n";
        mux_check(!settings_reload_text(&s, bad, strlen(bad), &diff,
                                        error, sizeof error),
                  "mux: invalid [multiplexer] value refused on reload",
                  failures);
    }

    mux_check(keys_parse_action("split_horizontal", &act) &&
              act == KEY_ACTION_SPLIT_HORIZONTAL &&
              keys_parse_action("mux_detach", &act) &&
              act == KEY_ACTION_MUX_DETACH &&
              keys_parse_action("toggle_pane_zoom", &act) &&
              act == KEY_ACTION_TOGGLE_PANE_ZOOM,
              "mux: new multiplexer key actions parse cleanly", failures);

    statusbar_default(&sb);
    {
        const char *mux_cfg = "right_format = \"$mux $time\"\n";
        mux_check(statusbar_reload_text(&sb, mux_cfg, strlen(mux_cfg),
                                        &changed, error, sizeof error),
                  "mux: statusbar accepts $mux module", failures);
    }
    memset(&st, 0, sizeof st);
    st.mux.value = "LEADER";
    mux_check(statusbar_render(&sb, &st, "$mux", line, sizeof line, runs, 8) == 1 &&
              strcmp(line, "LEADER") == 0,
              "mux: $mux renders state when active", failures);
    st.mux.value = NULL;
    mux_check(statusbar_render(&sb, &st, "$mux", line, sizeof line, runs, 8) == 0,
              "mux: $mux collapses when empty", failures);
}

typedef struct BigSendArgs {
    MuxConn       *conn;
    const uint8_t *data;
    uint32_t       len;
    bool           ok;
} BigSendArgs;

static int SDLCALL ipc_big_sender(void *userdata)
{
    BigSendArgs *args = (BigSendArgs *)userdata;

    args->ok = mux_ipc_send(args->conn, MUX_MSG_OUTPUT, args->data, args->len);
    return 0;
}

static void test_mux_ipc_transport(int *failures)
{
    char sess[64];
    MuxListener *lst;
    MuxConn *cli;
    MuxConn *srv;
    uint32_t rtype = 0, rlen = 0;
    void *rpayload = NULL;
    const uint32_t big_len = 80000u;
    uint8_t *big;
    bool match = true;
    uint32_t i;

    snprintf(sess, sizeof sess, "selftest-ipc-%lu", test_pid());
    lst = mux_ipc_listen(sess);
    mux_check(lst != NULL && mux_ipc_is_listening(sess),
              "mux: IPC listener binds unique session pipe/socket", failures);
    if (!lst)
        return;

    cli = mux_ipc_connect(sess, 500);
    srv = mux_ipc_accept(lst, 500);
    mux_check(cli != NULL && srv != NULL,
              "mux: IPC client connects and server accepts", failures);

    if (cli && srv) {
        mux_check(mux_ipc_recv(srv, &rtype, &rpayload, &rlen, 25) == 0,
                  "mux: IPC non-blocking/timed recv returns 0 on timeout",
                  failures);

        big = (uint8_t *)malloc(big_len);
        if (big) {
            BigSendArgs args;
            SDL_Thread *sender;
            int recv_rc;

            for (i = 0; i < big_len; i++)
                big[i] = (uint8_t)(i & 0xFFu);

            args.conn = cli;
            args.data = big;
            args.len = big_len;
            args.ok = false;
            sender = SDL_CreateThread(ipc_big_sender, "ipc-big-tx", &args);
            recv_rc = mux_ipc_recv(srv, &rtype, &rpayload, &rlen, 2000);
            if (sender)
                SDL_WaitThread(sender, NULL);
            mux_check(args.ok && recv_rc == 1 &&
                      rtype == MUX_MSG_OUTPUT && rlen == big_len,
                      "mux: IPC transfers >64 KiB framed message", failures);
            if (rpayload && rlen == big_len) {
                if (memcmp(rpayload, big, big_len) != 0)
                    match = false;
            } else {
                match = false;
            }
            mux_check(match, "mux: IPC large payload bytes match identically",
                      failures);
            free(rpayload);
            free(big);
        }
    }
    mux_ipc_conn_close(srv);
    mux_ipc_conn_close(cli);
    mux_ipc_listener_close(lst);
}

static void test_mux_server_end_to_end(int *failures)
{
    char sess[64];
    Settings s;
    MuxServer *server;
    MuxClient *c1, *c2;
    MuxEvent ev;
    bool got_welcome = false;
    bool got_state = false;
    bool got_pane_snap = false;
    bool got_split = false;
    bool got_reattach_2_panes = false;
    uint32_t first_pane_id = 0;
    uint64_t deadline;
    char err[256];

    snprintf(sess, sizeof sess, "selftest-srv-%lu", test_pid());
    settings_default(&s);
#ifdef _WIN32
    SDL_strlcpy(s.command[0], "cmd.exe", SETTINGS_ARG_MAX);
    SDL_strlcpy(s.command[1], "/k", SETTINGS_ARG_MAX);
    SDL_strlcpy(s.command[2], "echo mux_selftest_ready", SETTINGS_ARG_MAX);
    s.command_argc = 3;
#else
    SDL_strlcpy(s.command[0], "/bin/sh", SETTINGS_ARG_MAX);
    s.command_argc = 1;
#endif

    server = mux_server_start_thread(sess, &s, false);
    mux_check(server != NULL,
              "mux: headless mux_server starts background thread", failures);
    if (!server)
        return;

    c1 = mux_client_connect(sess, false, 80, 24, NULL, NULL, err, sizeof err);
    mux_check(c1 != NULL, "mux: client 1 connects and sends HELLO", failures);
    if (c1) {
        deadline = SDL_GetTicks() + 3000;
        while (SDL_GetTicks() < deadline &&
               (!got_welcome || !got_state || !got_pane_snap)) {
            while (mux_client_poll(c1, &ev)) {
                if (ev.type == MUX_MSG_WELCOME)
                    got_welcome = true;
                else if (ev.type == MUX_MSG_STATE_SNAPSHOT) {
                    MuxStateSnapshot *snap =
                        (MuxStateSnapshot *)calloc(1, sizeof *snap);
                    if (snap && mux_client_decode_state(ev.payload, ev.length,
                                                        snap) &&
                        snap->pane_count >= 1) {
                        got_state = true;
                        first_pane_id = snap->panes[0].id;
                    }
                    free(snap);
                } else if (ev.type == MUX_MSG_PANE_SNAPSHOT) {
                    got_pane_snap = true;
                }
                free(ev.payload);
            }
            SDL_Delay(10);
        }
        mux_check(got_welcome && got_state && got_pane_snap &&
                  first_pane_id > 0,
                  "mux: client 1 receives WELCOME, STATE_SNAPSHOT, PANE_SNAPSHOT",
                  failures);

        if (first_pane_id > 0) {
            mux_client_send_split(c1, first_pane_id, SPLIT_LEFT_RIGHT, 0.5f,
                                  40, 24, NULL);
            deadline = SDL_GetTicks() + 3000;
            while (SDL_GetTicks() < deadline && !got_split) {
                while (mux_client_poll(c1, &ev)) {
                    if (ev.type == MUX_MSG_STATE_SNAPSHOT) {
                        MuxStateSnapshot *snap =
                            (MuxStateSnapshot *)calloc(1, sizeof *snap);
                        if (snap && mux_client_decode_state(ev.payload,
                                                            ev.length, snap) &&
                            snap->pane_count == 2) {
                            got_split = true;
                        }
                        free(snap);
                    }
                    free(ev.payload);
                }
                SDL_Delay(10);
            }
            mux_check(got_split,
                      "mux: split pane updates server state to 2 panes",
                      failures);
        }
        mux_client_detach(c1);
    }

    /* Reattach with client 2 and confirm both panes & snapshots persist. */
    c2 = mux_client_connect(sess, false, 80, 24, NULL, NULL, err, sizeof err);
    mux_check(c2 != NULL, "mux: client 2 reattaches after detach", failures);
    if (c2) {
        int snap_panes = 0;
        deadline = SDL_GetTicks() + 3000;
        while (SDL_GetTicks() < deadline &&
               (!got_reattach_2_panes || snap_panes < 2)) {
            while (mux_client_poll(c2, &ev)) {
                if (ev.type == MUX_MSG_STATE_SNAPSHOT) {
                    MuxStateSnapshot *snap =
                        (MuxStateSnapshot *)calloc(1, sizeof *snap);
                    if (snap && mux_client_decode_state(ev.payload, ev.length,
                                                        snap) &&
                        snap->pane_count == 2) {
                        got_reattach_2_panes = true;
                    }
                    free(snap);
                } else if (ev.type == MUX_MSG_PANE_SNAPSHOT) {
                    snap_panes++;
                }
                free(ev.payload);
            }
            SDL_Delay(10);
        }
        mux_check(got_reattach_2_panes && snap_panes >= 2,
                  "mux: client 2 recovers 2-pane layout and snapshots",
                  failures);
        mux_client_send_kill_server(c2);
        mux_client_detach(c2);
    }

    mux_server_stop_thread(server);
    mux_check(!mux_ipc_is_listening(sess),
              "mux: server stops and tears down endpoint cleanly", failures);
}

int mux_selftest(void)
{
    int failures = 0;

    test_layout(&failures);
    test_vt_format_and_session_store(&failures);
    test_mux_settings_and_statusbar(&failures);
    test_mux_ipc_transport(&failures);
    test_mux_server_end_to_end(&failures);
    return failures;
}
