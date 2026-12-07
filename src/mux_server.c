/*
 * termica - persistent headless multiplexer server daemon. See mux_server.h.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "mux_server.h"

#include "layout.h"
#include "mux_ipc.h"
#include "mux_proto.h"
#include "session.h"
#include "session_store.h"
#include "settings.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#define MUX_MAX_CLIENTS       8
#define MUX_PENDING_QUEUE_MAX 512
#define MUX_MAX_PANE_VT_SNAP  (512u * 1024u)

typedef struct ServerClient {
    int        id;
    MuxConn   *conn;
    SDL_Thread *thread;
    bool       attached;     /* received HELLO */
    bool       dead;
    MuxServer *server;
} ServerClient;

typedef struct ServerMsg {
    int       client_id;
    uint32_t  type;
    void     *payload;
    uint32_t  length;
} ServerMsg;

struct MuxServer {
    char          session_name[64];
    MuxListener  *listener;
    Settings      settings;
    Layout        layout;
    bool          spawn_initial_pane;
    bool          restore_saved;
    bool          running;
    bool          state_dirty;
    uint64_t      last_save_ms;

    SDL_Thread   *accept_thread;
    SDL_Thread   *loop_thread;

    SDL_Mutex    *lock;
    ServerClient *clients[MUX_MAX_CLIENTS];
    int           client_count;
    int           next_client_id;

    MuxConn      *pending_accepts[MUX_MAX_CLIENTS];
    int           pending_accept_count;

    ServerMsg     queue[MUX_PENDING_QUEUE_MAX];
    int           queue_count;

#ifdef _WIN32
    HANDLE        wake_event;
#else
    int           wake_pipe[2];
#endif
};

/* ------------------------------------------------------------------------- */
/* Cross-platform wake signal                                                 */
/* ------------------------------------------------------------------------- */

static bool wake_init(MuxServer *s)
{
#ifdef _WIN32
    s->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    return s->wake_event != NULL;
#else
    if (pipe(s->wake_pipe) != 0) {
        s->wake_pipe[0] = s->wake_pipe[1] = -1;
        return false;
    }
    fcntl(s->wake_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(s->wake_pipe[1], F_SETFL, O_NONBLOCK);
    fcntl(s->wake_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(s->wake_pipe[1], F_SETFD, FD_CLOEXEC);
    return true;
#endif
}

static void wake_free(MuxServer *s)
{
#ifdef _WIN32
    if (s->wake_event) {
        CloseHandle(s->wake_event);
        s->wake_event = NULL;
    }
#else
    if (s->wake_pipe[0] >= 0) close(s->wake_pipe[0]);
    if (s->wake_pipe[1] >= 0) close(s->wake_pipe[1]);
    s->wake_pipe[0] = s->wake_pipe[1] = -1;
#endif
}

static void wake_signal(MuxServer *s)
{
    if (!s)
        return;
#ifdef _WIN32
    if (s->wake_event)
        SetEvent(s->wake_event);
#else
    if (s->wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t r = write(s->wake_pipe[1], &b, 1);
        (void)r;
    }
#endif
}

static void wake_wait(MuxServer *s, int timeout_ms)
{
#ifdef _WIN32
    if (s->wake_event)
        WaitForSingleObject(s->wake_event,
                            timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
#else
    struct pollfd pfd;
    char drain[64];

    pfd.fd = s->wake_pipe[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
        while (read(s->wake_pipe[0], drain, sizeof drain) > 0) {
        }
    }
#endif
}

static void on_server_pty_output(void *userdata)
{
    wake_signal((MuxServer *)userdata);
}

/* ------------------------------------------------------------------------- */
/* Session & Pane helpers                                                     */
/* ------------------------------------------------------------------------- */

static void free_server_pane(Pane *p, void *ctx)
{
    (void)ctx;
    if (p && p->session) {
        session_free(p->session);
        free(p->session);
        p->session = NULL;
    }
}

static Pane *create_server_pane(MuxServer *s, uint32_t forced_id,
                                uint16_t cols, uint16_t rows,
                                const char *cwd_override, bool spawn_shell)
{
    Session *sess;
    Pane *p;

    if (cols < 1) cols = 80;
    if (rows < 1) rows = 24;
    sess = (Session *)calloc(1, sizeof *sess);
    if (!sess)
        return NULL;
    if (!session_init(sess, cols, rows, NULL, NULL)) {
        free(sess);
        return NULL;
    }
    term_set_scrollback_lines(&sess->term,
                              (size_t)s->settings.scrollback_lines);
    term_resize(&sess->term, cols, rows, 10, 20);
    p = layout_create_pane(&s->layout, forced_id, sess);
    if (!p) {
        session_free(sess);
        free(sess);
        return NULL;
    }
    p->columns = cols;
    p->rows = rows;
    if (spawn_shell) {
        session_spawn_shell_in_cwd(sess, &s->settings, cwd_override, cols, rows,
                                   on_server_pty_output, s);
    } else if (cwd_override && cwd_override[0]) {
        term_set_pwd(&sess->term, cwd_override);
    }
    return p;
}

static bool restore_from_store(MuxServer *s)
{
    char store_name[96];
    SavedSession *saved;
    int wi;
    int ti;
    int pi;
    bool ok;

    saved = (SavedSession *)calloc(1, sizeof *saved);
    if (!saved)
        return false;

    snprintf(store_name, sizeof store_name, "mux-%s", s->session_name);
    if (!session_store_load(NULL, store_name, saved)) {
        free(saved);
        return false;
    }

    for (pi = 0; pi < saved->pane_count; pi++) {
        const SavedPane *sp = &saved->panes[pi];
        Pane *p = create_server_pane(s, sp->id, 80, 24, sp->cwd, true);
        if (!p)
            continue;
        if (sp->title[0])
            SDL_strlcpy(p->title_override, sp->title, sizeof p->title_override);
        if (s->settings.restore_scrollback && sp->vt_path[0]) {
            size_t vt_len = 0;
            void *vt = SDL_LoadFile(sp->vt_path, &vt_len);
            if (vt && vt_len > 0)
                term_write(&p->session->term, vt, vt_len);
            if (vt)
                SDL_free(vt);
        }
    }
    if (s->layout.pane_count == 0) {
        free(saved);
        return false;
    }

    for (wi = 0; wi < saved->workspace_count; wi++) {
        Workspace *ws = layout_add_workspace(&s->layout,
                                             saved->workspaces[wi].name);
        if (!ws)
            break;
    }
    for (ti = 0; ti < saved->tab_count; ti++) {
        const SavedTab *st = &saved->tabs[ti];
        Workspace *ws;
        SplitNode *tree;
        Tab *tab;

        if (st->workspace_index < 0 ||
            st->workspace_index >= s->layout.workspace_count)
            continue;
        ws = s->layout.workspaces[st->workspace_index];
        if (!ws || ws->tab_count >= LAYOUT_MAX_TABS)
            continue;
        tree = session_store_parse_tree(st->tree);
        if (!tree)
            continue;
        tab = (Tab *)calloc(1, sizeof *tab);
        if (!tab) {
            layout_free_tree(tree);
            continue;
        }
        tab->id = s->layout.next_id++;
        SDL_strlcpy(tab->title, st->title, sizeof tab->title);
        tab->root = tree;
        tab->active_pane_id = st->active_pane_id;
        tab->zoomed_pane_id = st->zoomed_pane_id;
        ws->tabs[ws->tab_count++] = tab;
    }
    for (wi = 0; wi < s->layout.workspace_count; wi++) {
        Workspace *ws = s->layout.workspaces[wi];
        if (saved->workspaces[wi].active_tab >= 0 &&
            saved->workspaces[wi].active_tab < ws->tab_count)
            ws->active_tab = saved->workspaces[wi].active_tab;
    }
    if (saved->active_workspace >= 0 &&
        saved->active_workspace < s->layout.workspace_count)
        s->layout.active_workspace = saved->active_workspace;

    ok = s->layout.pane_count > 0 && layout_active_pane(&s->layout) != NULL;
    free(saved);
    return ok;
}

static bool find_pane_location(const Layout *l, uint32_t pane_id,
                               int *out_ws, int *out_tab,
                               Workspace **ws_out, Tab **tab_out)
{
    int wi, ti;

    for (wi = 0; wi < l->workspace_count; wi++) {
        Workspace *ws = l->workspaces[wi];
        if (!ws) continue;
        for (ti = 0; ti < ws->tab_count; ti++) {
            Tab *tab = ws->tabs[ti];
            Pane *panes[LAYOUT_MAX_PANES];
            int count, pi;
            if (!tab) continue;
            count = layout_collect_tab_panes(l, tab, panes, LAYOUT_MAX_PANES);
            for (pi = 0; pi < count; pi++) {
                if (panes[pi]->id == pane_id) {
                    if (out_ws) *out_ws = wi;
                    if (out_tab) *out_tab = ti;
                    if (ws_out) *ws_out = ws;
                    if (tab_out) *tab_out = tab;
                    return true;
                }
            }
        }
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Wire serialization & broadcast                                             */
/* ------------------------------------------------------------------------- */

static void encode_state_snapshot(const MuxServer *s, MuxBuf *buf)
{
    int wi, ti, pi;

    mux_buf_init(buf);
    mux_buf_u32(buf, (uint32_t)s->layout.active_workspace);
    mux_buf_u32(buf, (uint32_t)s->layout.workspace_count);
    for (wi = 0; wi < s->layout.workspace_count; wi++) {
        const Workspace *ws = s->layout.workspaces[wi];
        mux_buf_str(buf, ws->name);
        mux_buf_u32(buf, (uint32_t)ws->active_tab);
        mux_buf_u32(buf, (uint32_t)ws->tab_count);
        for (ti = 0; ti < ws->tab_count; ti++) {
            const Tab *tab = ws->tabs[ti];
            char tree[2048] = "";
            session_store_format_tree(tab->root, tree, sizeof tree);
            mux_buf_str(buf, tab->title);
            mux_buf_u32(buf, tab->active_pane_id);
            mux_buf_u32(buf, tab->zoomed_pane_id);
            mux_buf_str(buf, tree);
        }
    }

    mux_buf_u32(buf, (uint32_t)s->layout.pane_count);
    for (pi = 0; pi < s->layout.pane_count; pi++) {
        const Pane *p = s->layout.panes[pi];
        const Session *sess = p->session;
        const char *cwd = sess ? term_pwd(&sess->term) : NULL;
        const char *title = (sess && sess->term.title[0])
                                ? sess->term.title : p->title_override;
        mux_buf_u32(buf, p->id);
        mux_buf_u16(buf, (uint16_t)p->columns);
        mux_buf_u16(buf, (uint16_t)p->rows);
        mux_buf_u8(buf, (uint8_t)(sess && sess->shell_exited ? 1 : 0));
        mux_buf_str(buf, cwd ? cwd : "");
        mux_buf_str(buf, title ? title : "");
    }
}

static void encode_pane_snapshot(const Pane *p, MuxBuf *buf)
{
    const Session *sess = p->session;
    char *vt = NULL;
    size_t vt_len = 0;

    mux_buf_init(buf);
    mux_buf_u32(buf, p->id);
    mux_buf_u16(buf, (uint16_t)p->columns);
    mux_buf_u16(buf, (uint16_t)p->rows);
    mux_buf_u8(buf, (uint8_t)(sess && sess->shell_exited ? 1 : 0));

    if (sess && sess->term.handle) {
        vt = term_format_vt(&sess->term, true, MUX_MAX_PANE_VT_SNAP, &vt_len);
        if (vt && vt_len > 0)
            mux_buf_bytes(buf, vt, vt_len);
        free(vt);
    }
}

static void send_to_client(ServerClient *c, uint32_t type,
                           const void *data, uint32_t len)
{
    if (!c || c->dead || !c->conn)
        return;
    if (!mux_ipc_send(c->conn, type, data, len))
        c->dead = true;
}

static void broadcast_msg(MuxServer *s, int except_client_id, uint32_t type,
                          const void *data, uint32_t len)
{
    int i;

    for (i = 0; i < s->client_count; i++) {
        ServerClient *c = s->clients[i];
        if (c && !c->dead && c->attached && c->id != except_client_id)
            send_to_client(c, type, data, len);
    }
}

static void broadcast_state(MuxServer *s, int except_client_id)
{
    MuxBuf buf;

    encode_state_snapshot(s, &buf);
    if (!buf.oom)
        broadcast_msg(s, except_client_id, MUX_MSG_STATE_SNAPSHOT,
                      buf.data, (uint32_t)buf.len);
    mux_buf_free(&buf);
}

static void send_full_attach_snapshot(MuxServer *s, ServerClient *c)
{
    MuxBuf buf;
    int i;

    mux_buf_init(&buf);
    mux_buf_u32(&buf, MUX_PROTO_VERSION);
    mux_buf_str(&buf, s->session_name);
    if (!buf.oom)
        send_to_client(c, MUX_MSG_WELCOME, buf.data, (uint32_t)buf.len);
    mux_buf_free(&buf);

    encode_state_snapshot(s, &buf);
    if (!buf.oom)
        send_to_client(c, MUX_MSG_STATE_SNAPSHOT, buf.data, (uint32_t)buf.len);
    mux_buf_free(&buf);

    for (i = 0; i < s->layout.pane_count; i++) {
        encode_pane_snapshot(s->layout.panes[i], &buf);
        if (!buf.oom)
            send_to_client(c, MUX_MSG_PANE_SNAPSHOT, buf.data, (uint32_t)buf.len);
        mux_buf_free(&buf);
    }
}

/* ------------------------------------------------------------------------- */
/* Background accept & client reader threads                                  */
/* ------------------------------------------------------------------------- */

static int SDLCALL accept_worker(void *userdata)
{
    MuxServer *s = (MuxServer *)userdata;

    while (s->running) {
        MuxConn *conn = mux_ipc_accept(s->listener, 100);
        if (!conn)
            continue;
        SDL_LockMutex(s->lock);
        if (!s->running || s->pending_accept_count >= MUX_MAX_CLIENTS) {
            SDL_UnlockMutex(s->lock);
            mux_ipc_conn_close(conn);
        } else {
            s->pending_accepts[s->pending_accept_count++] = conn;
            SDL_UnlockMutex(s->lock);
            wake_signal(s);
        }
    }
    return 0;
}

static int SDLCALL client_reader_worker(void *userdata)
{
    ServerClient *c = (ServerClient *)userdata;
    MuxServer *s = c->server;

    for (;;) {
        uint32_t type = 0;
        void *payload = NULL;
        uint32_t len = 0;
        int rc = mux_ipc_recv(c->conn, &type, &payload, &len, -1);

        if (rc <= 0) {
            SDL_LockMutex(s->lock);
            c->dead = true;
            SDL_UnlockMutex(s->lock);
            wake_signal(s);
            break;
        }
        SDL_LockMutex(s->lock);
        if (s->queue_count < MUX_PENDING_QUEUE_MAX) {
            ServerMsg *m = &s->queue[s->queue_count++];
            m->client_id = c->id;
            m->type = type;
            m->payload = payload;
            m->length = len;
            payload = NULL;
        }
        SDL_UnlockMutex(s->lock);
        free(payload);
        wake_signal(s);
    }
    return 0;
}

static void adopt_pending_clients(MuxServer *s)
{
    MuxConn *conns[MUX_MAX_CLIENTS];
    int n = 0;
    int i;

    SDL_LockMutex(s->lock);
    while (s->pending_accept_count > 0 && n < MUX_MAX_CLIENTS) {
        conns[n++] = s->pending_accepts[--s->pending_accept_count];
    }
    SDL_UnlockMutex(s->lock);

    for (i = 0; i < n; i++) {
        ServerClient *c;
        if (s->client_count >= MUX_MAX_CLIENTS) {
            mux_ipc_conn_close(conns[i]);
            continue;
        }
        c = (ServerClient *)calloc(1, sizeof *c);
        if (!c) {
            mux_ipc_conn_close(conns[i]);
            continue;
        }
        c->id = ++s->next_client_id;
        c->conn = conns[i];
        c->server = s;
        c->attached = false;
        c->dead = false;
        s->clients[s->client_count++] = c;
        c->thread = SDL_CreateThread(client_reader_worker, "termica-mux-cli", c);
        if (!c->thread) {
            s->client_count--;
            s->clients[s->client_count] = NULL;
            mux_ipc_conn_close(conns[i]);
            free(c);
            continue;
        }
    }
}

static void reap_dead_clients(MuxServer *s)
{
    int i = 0;

    while (i < s->client_count) {
        if (s->clients[i]->dead) {
            ServerClient *dead = s->clients[i];
            int j;

            mux_ipc_conn_shutdown(dead->conn);
            if (dead->thread)
                SDL_WaitThread(dead->thread, NULL);
            mux_ipc_conn_close(dead->conn);
            free(dead);
            for (j = i; j + 1 < s->client_count; j++)
                s->clients[j] = s->clients[j + 1];
            s->client_count--;
            s->clients[s->client_count] = NULL;
            continue;
        }
        i++;
    }
}

/* ------------------------------------------------------------------------- */
/* Message handlers                                                           */
/* ------------------------------------------------------------------------- */

static ServerClient *find_client(MuxServer *s, int id)
{
    int i;

    for (i = 0; i < s->client_count; i++) {
        if (s->clients[i] && s->clients[i]->id == id)
            return s->clients[i];
    }
    return NULL;
}

static void handle_layout_sync(MuxServer *s, int client_id, MuxReader *r)
{
    uint32_t active_ws = 0;
    uint32_t ws_count = 0;
    uint32_t wi;

    if (!mux_read_u32(r, &active_ws) || !mux_read_u32(r, &ws_count))
        return;
    if ((int)ws_count != s->layout.workspace_count)
        return;
    if ((int)active_ws < s->layout.workspace_count)
        s->layout.active_workspace = (int)active_ws;

    for (wi = 0; wi < ws_count; wi++) {
        Workspace *ws = s->layout.workspaces[wi];
        uint32_t active_tab = 0, tab_count = 0, ti;

        if (!mux_read_u32(r, &active_tab) || !mux_read_u32(r, &tab_count))
            return;
        if (!ws || (int)tab_count != ws->tab_count)
            return;
        if ((int)active_tab < ws->tab_count)
            ws->active_tab = (int)active_tab;

        for (ti = 0; ti < tab_count; ti++) {
            Tab *tab = ws->tabs[ti];
            uint32_t active_pane = 0, zoomed_pane = 0;
            char tree_str[2048];
            SplitNode *parsed;

            if (!mux_read_u32(r, &active_pane) ||
                !mux_read_u32(r, &zoomed_pane) ||
                !mux_read_str(r, tree_str, sizeof tree_str))
                return;
            if (!tab)
                continue;
            parsed = session_store_parse_tree(tree_str);
            if (parsed) {
                layout_free_tree(tab->root);
                tab->root = parsed;
            }
            if (layout_find_pane(&s->layout, active_pane))
                tab->active_pane_id = active_pane;
            tab->zoomed_pane_id =
                (zoomed_pane != 0 && layout_find_pane(&s->layout, zoomed_pane))
                    ? zoomed_pane : 0;
        }
    }
    s->state_dirty = true;
    broadcast_state(s, client_id);
}

static void handle_message(MuxServer *s, const ServerMsg *m)
{
    MuxReader r;
    ServerClient *c = find_client(s, m->client_id);

    r.data = (const uint8_t *)m->payload;
    r.len = m->length;
    r.pos = 0;

    switch (m->type) {
    case MUX_MSG_HELLO: {
        uint32_t proto = 0;
        uint16_t cols = 80, rows = 24;
        if (!c) return;
        mux_read_u32(&r, &proto);
        mux_read_u16(&r, &cols);
        mux_read_u16(&r, &rows);
        (void)proto;
        if (s->layout.workspace_count == 0) {
            Workspace *ws = layout_add_workspace(&s->layout, "main");
            Pane *p = create_server_pane(s, 0, cols, rows, NULL, true);
            if (ws && p)
                layout_add_tab(&s->layout, ws, p);
        }
        c->attached = true;
        send_full_attach_snapshot(s, c);
        break;
    }
    case MUX_MSG_LIST_REQ: {
        MuxBuf buf;
        int ti, total_tabs = 0;
        if (!c) return;
        for (ti = 0; ti < s->layout.workspace_count; ti++)
            total_tabs += s->layout.workspaces[ti]->tab_count;
        mux_buf_init(&buf);
        mux_buf_str(&buf, s->session_name);
        mux_buf_u32(&buf, (uint32_t)s->layout.workspace_count);
        mux_buf_u32(&buf, (uint32_t)total_tabs);
        mux_buf_u32(&buf, (uint32_t)s->layout.pane_count);
        mux_buf_u32(&buf, (uint32_t)s->client_count);
        if (!buf.oom)
            send_to_client(c, MUX_MSG_LIST_RESP, buf.data, (uint32_t)buf.len);
        mux_buf_free(&buf);
        break;
    }
    case MUX_MSG_INPUT: {
        uint32_t pane_id = 0;
        Pane *p;
        if (!mux_read_u32(&r, &pane_id))
            return;
        p = layout_find_pane(&s->layout, pane_id);
        if (p && p->session && r.pos < r.len)
            session_send(p->session, r.data + r.pos, r.len - r.pos);
        break;
    }
    case MUX_MSG_RESIZE: {
        uint32_t pane_id = 0;
        uint16_t cols = 0, rows = 0;
        Pane *p;
        if (!mux_read_u32(&r, &pane_id) || !mux_read_u16(&r, &cols) ||
            !mux_read_u16(&r, &rows))
            return;
        p = layout_find_pane(&s->layout, pane_id);
        if (p && p->session && cols > 0 && rows > 0) {
            p->columns = cols;
            p->rows = rows;
            session_resize(p->session, cols, rows, 10, 20);
        }
        break;
    }
    case MUX_MSG_SPLIT_PANE: {
        uint32_t target_id = 0, ratio_milli = 500;
        uint8_t dir_u8 = 0;
        uint16_t cols = 80, rows = 24;
        char cwd[512] = "";
        Tab *tab = NULL;
        Pane *target, *np;
        MuxBuf snap;

        if (!mux_read_u32(&r, &target_id) || !mux_read_u8(&r, &dir_u8) ||
            !mux_read_u32(&r, &ratio_milli) || !mux_read_u16(&r, &cols) ||
            !mux_read_u16(&r, &rows) || !mux_read_str(&r, cwd, sizeof cwd))
            return;
        if (!find_pane_location(&s->layout, target_id, NULL, NULL, NULL, &tab))
            return;
        target = layout_find_pane(&s->layout, target_id);
        if (!cwd[0] && target && target->session) {
            const char *tp = term_pwd(&target->session->term);
            if (tp)
                SDL_strlcpy(cwd, tp, sizeof cwd);
        }
        np = create_server_pane(s, 0, cols, rows, cwd[0] ? cwd : NULL, true);
        if (!np)
            return;
        if (!layout_split_pane(&s->layout, tab, target_id,
                               dir_u8 ? SPLIT_TOP_BOTTOM : SPLIT_LEFT_RIGHT,
                               (float)ratio_milli / 1000.0f, np)) {
            free_server_pane(np, NULL);
            return;
        }
        s->state_dirty = true;
        broadcast_state(s, 0);
        encode_pane_snapshot(np, &snap);
        if (!snap.oom)
            broadcast_msg(s, 0, MUX_MSG_PANE_SNAPSHOT, snap.data,
                          (uint32_t)snap.len);
        mux_buf_free(&snap);
        break;
    }
    case MUX_MSG_NEW_TAB: {
        uint32_t ws_idx = 0;
        uint16_t cols = 80, rows = 24;
        char cwd[512] = "";
        Workspace *ws;
        Pane *np;
        MuxBuf snap;

        if (!mux_read_u32(&r, &ws_idx) || !mux_read_u16(&r, &cols) ||
            !mux_read_u16(&r, &rows) || !mux_read_str(&r, cwd, sizeof cwd))
            return;
        if ((int)ws_idx >= s->layout.workspace_count)
            ws = layout_active_workspace(&s->layout);
        else
            ws = s->layout.workspaces[ws_idx];
        if (!ws)
            ws = layout_add_workspace(&s->layout, "main");
        if (!ws)
            return;
        np = create_server_pane(s, 0, cols, rows, cwd[0] ? cwd : NULL, true);
        if (!np)
            return;
        if (!layout_add_tab(&s->layout, ws, np))
            return;
        s->state_dirty = true;
        broadcast_state(s, 0);
        encode_pane_snapshot(np, &snap);
        if (!snap.oom)
            broadcast_msg(s, 0, MUX_MSG_PANE_SNAPSHOT, snap.data,
                          (uint32_t)snap.len);
        mux_buf_free(&snap);
        break;
    }
    case MUX_MSG_NEW_WORKSPACE: {
        char name[64] = "";
        char cwd[512] = "";
        uint16_t cols = 80, rows = 24;
        Workspace *ws;
        Pane *np;
        MuxBuf snap;

        if (!mux_read_str(&r, name, sizeof name) || !mux_read_u16(&r, &cols) ||
            !mux_read_u16(&r, &rows) || !mux_read_str(&r, cwd, sizeof cwd))
            return;
        ws = layout_add_workspace(&s->layout, name);
        if (!ws)
            return;
        np = create_server_pane(s, 0, cols, rows, cwd[0] ? cwd : NULL, true);
        if (!np)
            return;
        layout_add_tab(&s->layout, ws, np);
        s->state_dirty = true;
        broadcast_state(s, 0);
        encode_pane_snapshot(np, &snap);
        if (!snap.oom)
            broadcast_msg(s, 0, MUX_MSG_PANE_SNAPSHOT, snap.data,
                          (uint32_t)snap.len);
        mux_buf_free(&snap);
        break;
    }
    case MUX_MSG_CLOSE_PANE: {
        uint32_t pane_id = 0;
        int wi = 0, ti = 0;
        Workspace *ws = NULL;
        Tab *tab = NULL;

        if (!mux_read_u32(&r, &pane_id))
            return;
        if (!find_pane_location(&s->layout, pane_id, &wi, &ti, &ws, &tab))
            return;
        if (!layout_close_pane(&s->layout, tab, pane_id, free_server_pane, NULL)) {
            layout_remove_tab(&s->layout, ws, ti, free_server_pane, NULL);
            if (ws->tab_count == 0)
                layout_remove_workspace(&s->layout, wi, free_server_pane, NULL);
        }
        s->state_dirty = true;
        if (s->layout.pane_count == 0) {
            s->running = false;
        } else {
            broadcast_state(s, 0);
        }
        break;
    }
    case MUX_MSG_LAYOUT_SYNC:
        handle_layout_sync(s, m->client_id, &r);
        break;
    case MUX_MSG_DETACH:
        if (c)
            c->dead = true;
        break;
    case MUX_MSG_KILL_SERVER:
        s->running = false;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------- */
/* Server main loop                                                           */
/* ------------------------------------------------------------------------- */

static bool pump_server_ptys(MuxServer *s)
{
    bool any = false;
    int i;
    uint8_t buffer[32768];

    for (i = 0; i < s->layout.pane_count; i++) {
        Pane *p = s->layout.panes[i];
        Session *sess = p ? p->session : NULL;
        size_t bytes = 0;
        bool drained = false;

        if (!sess || !sess->pty)
            continue;
        while (bytes < 65536) {
            size_t got = pty_read(sess->pty, buffer, sizeof buffer);
            MuxBuf out;
            if (got == 0) {
                drained = true;
                break;
            }
            term_write(&sess->term, buffer, got);
            mux_buf_init(&out);
            mux_buf_u32(&out, p->id);
            mux_buf_bytes(&out, buffer, got);
            if (!out.oom)
                broadcast_msg(s, 0, MUX_MSG_OUTPUT, out.data, (uint32_t)out.len);
            mux_buf_free(&out);
            bytes += got;
            any = true;
        }
#ifndef _WIN32
        if (!drained && pty_output_drained(sess->pty))
            drained = true;
#endif
        if (drained && !sess->shell_exited) {
            uint32_t code = 0;
#ifdef _WIN32
            if (pty_exit_code(sess->pty, &code)) {
#else
            if (pty_output_drained(sess->pty) && pty_exit_code(sess->pty, &code)) {
#endif
                MuxBuf ex;
                sess->shell_exited = true;
                mux_buf_init(&ex);
                mux_buf_u32(&ex, p->id);
                mux_buf_u32(&ex, code);
                if (!ex.oom)
                    broadcast_msg(s, 0, MUX_MSG_PANE_EXITED,
                                  ex.data, (uint32_t)ex.len);
                mux_buf_free(&ex);
                s->state_dirty = true;
            }
        }
    }
    return any;
}

static void server_loop(MuxServer *s)
{
    s->last_save_ms = SDL_GetTicks();

    while (s->running) {
        ServerMsg msgs[MUX_PENDING_QUEUE_MAX];
        int msg_count = 0;
        bool more_pty;
        int i;

        adopt_pending_clients(s);
        reap_dead_clients(s);

        SDL_LockMutex(s->lock);
        while (msg_count < s->queue_count) {
            msgs[msg_count] = s->queue[msg_count];
            msg_count++;
        }
        s->queue_count = 0;
        SDL_UnlockMutex(s->lock);

        for (i = 0; i < msg_count; i++) {
            handle_message(s, &msgs[i]);
            free(msgs[i].payload);
        }
        reap_dead_clients(s);
        if (!s->running)
            break;

        more_pty = pump_server_ptys(s);

        if (s->restore_saved && s->state_dirty &&
            SDL_GetTicks() - s->last_save_ms > 5000) {
            char store_name[96];
            snprintf(store_name, sizeof store_name, "mux-%s", s->session_name);
            session_store_save(&s->layout, NULL, store_name,
                               s->settings.restore_scrollback, 0, 0);
            s->state_dirty = false;
            s->last_save_ms = SDL_GetTicks();
        }

        if (!more_pty)
            wake_wait(s, 200);
    }
}

static void server_cleanup(MuxServer *s)
{
    int i;

    s->running = false;
    wake_signal(s);

    if (s->accept_thread) {
        SDL_WaitThread(s->accept_thread, NULL);
        s->accept_thread = NULL;
    }
    mux_ipc_listener_close(s->listener);
    s->listener = NULL;
    for (i = 0; i < s->client_count; i++) {
        ServerClient *c = s->clients[i];
        if (!c) continue;
        mux_ipc_conn_shutdown(c->conn);
        if (c->thread)
            SDL_WaitThread(c->thread, NULL);
        mux_ipc_conn_close(c->conn);
        free(c);
        s->clients[i] = NULL;
    }
    s->client_count = 0;

    for (i = 0; i < s->pending_accept_count; i++)
        mux_ipc_conn_close(s->pending_accepts[i]);
    s->pending_accept_count = 0;

    for (i = 0; i < s->queue_count; i++)
        free(s->queue[i].payload);
    s->queue_count = 0;

    layout_free(&s->layout, free_server_pane, NULL);
    wake_free(s);
    if (s->lock) {
        SDL_DestroyMutex(s->lock);
        s->lock = NULL;
    }
}

static MuxServer *server_create(const char *session_name,
                                const Settings *settings_opt,
                                bool restore_saved, bool spawn_initial_pane)
{
    MuxServer *s = (MuxServer *)calloc(1, sizeof *s);

    if (!s)
        return NULL;
    SDL_strlcpy(s->session_name,
                (session_name && session_name[0]) ? session_name : "default",
                sizeof s->session_name);
    s->restore_saved = restore_saved;
    s->spawn_initial_pane = spawn_initial_pane;
    s->running = true;
    layout_init(&s->layout);
    if (settings_opt)
        s->settings = *settings_opt;
    else
        settings_load(&s->settings);

    s->lock = SDL_CreateMutex();
    if (!s->lock || !wake_init(s)) {
        server_cleanup(s);
        free(s);
        return NULL;
    }
    s->listener = mux_ipc_listen(s->session_name);
    if (!s->listener) {
        server_cleanup(s);
        free(s);
        return NULL;
    }

    if (s->restore_saved)
        restore_from_store(s);
    if (s->spawn_initial_pane && s->layout.workspace_count == 0) {
        Workspace *ws = layout_add_workspace(&s->layout, "main");
        Pane *p = create_server_pane(s, 0, 80, 24, NULL, true);
        if (ws && p)
            layout_add_tab(&s->layout, ws, p);
    }

    s->accept_thread = SDL_CreateThread(accept_worker, "termica-mux-acc", s);
    if (!s->accept_thread) {
        server_cleanup(s);
        free(s);
        return NULL;
    }
    return s;
}

int mux_server_run(const char *session_name, bool restore_saved)
{
    MuxServer *s = server_create(session_name, NULL, restore_saved, true);

    if (!s)
        return 1;
    server_loop(s);
    server_cleanup(s);
    free(s);
    return 0;
}

static int SDLCALL loop_worker(void *userdata)
{
    server_loop((MuxServer *)userdata);
    return 0;
}

MuxServer *mux_server_start_thread(const char *session_name,
                                   const Settings *settings_opt,
                                   bool spawn_initial_pane)
{
    MuxServer *s = server_create(session_name, settings_opt, false,
                                 spawn_initial_pane);

    if (!s)
        return NULL;
    s->loop_thread = SDL_CreateThread(loop_worker, "termica-mux-srv", s);
    if (!s->loop_thread) {
        server_cleanup(s);
        free(s);
        return NULL;
    }
    return s;
}

void mux_server_stop_thread(MuxServer *s)
{
    if (!s)
        return;
    s->running = false;
    wake_signal(s);
    if (s->loop_thread) {
        SDL_WaitThread(s->loop_thread, NULL);
        s->loop_thread = NULL;
    }
    server_cleanup(s);
    free(s);
}
