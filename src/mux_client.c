/*
 * termica - client-side multiplexer connection and CLI subcommands.
 * See mux_client.h.
 */
#include "mux_client.h"

#include "mux_ipc.h"
#include "session_store.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MUX_CLIENT_QUEUE_CAP 1024

struct MuxClient {
    MuxConn          *conn;
    SDL_Thread       *thread;
    SDL_Mutex        *lock;
    MuxClientCallback on_event;
    void             *userdata;
    bool              closing;
    bool              connected;

    MuxEvent          queue[MUX_CLIENT_QUEUE_CAP];
    int               head;
    int               count;
};

static int SDLCALL client_reader_thread(void *userdata)
{
    MuxClient *c = (MuxClient *)userdata;

    for (;;) {
        uint32_t type = 0;
        void *payload = NULL;
        uint32_t length = 0;
        int rc = mux_ipc_recv(c->conn, &type, &payload, &length, -1);

        if (rc <= 0) {
            SDL_LockMutex(c->lock);
            c->connected = false;
            SDL_UnlockMutex(c->lock);
            if (c->on_event && !c->closing)
                c->on_event(c->userdata);
            break;
        }

        SDL_LockMutex(c->lock);
        if (c->count < MUX_CLIENT_QUEUE_CAP) {
            int tail = (c->head + c->count) % MUX_CLIENT_QUEUE_CAP;
            c->queue[tail].type = type;
            c->queue[tail].payload = payload;
            c->queue[tail].length = length;
            c->count++;
            payload = NULL;
        }
        SDL_UnlockMutex(c->lock);
        free(payload);

        if (c->on_event && !c->closing)
            c->on_event(c->userdata);
    }
    return 0;
}

MuxClient *mux_client_connect(const char *session_name, bool auto_spawn,
                              uint16_t cols, uint16_t rows,
                              MuxClientCallback on_event, void *userdata,
                              char *error, size_t error_cap)
{
    const char *name = (session_name && session_name[0]) ? session_name : "default";
    MuxConn *conn;
    MuxClient *c;
    MuxBuf hello;

    if (error && error_cap)
        error[0] = '\0';

    if (!mux_ipc_is_listening(name) && auto_spawn) {
        if (!mux_ipc_spawn_server(name, error, error_cap))
            return NULL;
    }

    conn = mux_ipc_connect(name, 2000);
    if (!conn) {
        if (error && error_cap && !error[0])
            snprintf(error, error_cap, "cannot connect to mux session \"%s\"",
                     name);
        return NULL;
    }

    c = (MuxClient *)calloc(1, sizeof *c);
    if (!c) {
        mux_ipc_conn_close(conn);
        return NULL;
    }
    c->conn = conn;
    c->on_event = on_event;
    c->userdata = userdata;
    c->connected = true;
    c->lock = SDL_CreateMutex();
    if (!c->lock) {
        mux_ipc_conn_close(conn);
        free(c);
        return NULL;
    }

    mux_buf_init(&hello);
    mux_buf_u32(&hello, MUX_PROTO_VERSION);
    mux_buf_u16(&hello, cols > 0 ? cols : 80);
    mux_buf_u16(&hello, rows > 0 ? rows : 24);
    if (hello.oom || !mux_ipc_send(conn, MUX_MSG_HELLO, hello.data,
                                   (uint32_t)hello.len)) {
        mux_buf_free(&hello);
        SDL_DestroyMutex(c->lock);
        mux_ipc_conn_close(conn);
        free(c);
        if (error && error_cap)
            snprintf(error, error_cap, "failed sending HELLO to \"%s\"", name);
        return NULL;
    }
    mux_buf_free(&hello);

    c->thread = SDL_CreateThread(client_reader_thread, "termica-mux-rx", c);
    if (!c->thread) {
        SDL_DestroyMutex(c->lock);
        mux_ipc_conn_close(conn);
        free(c);
        return NULL;
    }
    return c;
}

void mux_client_detach(MuxClient *c)
{
    int i;

    if (!c)
        return;
    c->closing = true;
    if (c->conn) {
        if (mux_client_connected(c))
            mux_ipc_send(c->conn, MUX_MSG_DETACH, NULL, 0);
        mux_ipc_conn_shutdown(c->conn);
    }
    if (c->thread)
        SDL_WaitThread(c->thread, NULL);
    if (c->conn)
        mux_ipc_conn_close(c->conn);

    SDL_LockMutex(c->lock);
    for (i = 0; i < c->count; i++) {
        int idx = (c->head + i) % MUX_CLIENT_QUEUE_CAP;
        free(c->queue[idx].payload);
    }
    c->count = 0;
    SDL_UnlockMutex(c->lock);

    SDL_DestroyMutex(c->lock);
    free(c);
}

bool mux_client_poll(MuxClient *c, MuxEvent *out)
{
    bool have = false;

    if (!c || !out)
        return false;
    SDL_LockMutex(c->lock);
    if (c->count > 0) {
        *out = c->queue[c->head];
        c->head = (c->head + 1) % MUX_CLIENT_QUEUE_CAP;
        c->count--;
        have = true;
    }
    SDL_UnlockMutex(c->lock);
    return have;
}

bool mux_client_connected(MuxClient *c)
{
    bool ok;

    if (!c)
        return false;
    SDL_LockMutex(c->lock);
    ok = c->connected;
    SDL_UnlockMutex(c->lock);
    return ok;
}

static bool send_buf(MuxClient *c, uint32_t type, MuxBuf *b)
{
    bool ok = false;

    if (c && !b->oom && mux_client_connected(c))
        ok = mux_ipc_send(c->conn, type, b->data, (uint32_t)b->len);
    mux_buf_free(b);
    return ok;
}

bool mux_client_send_input(MuxClient *c, uint32_t pane_id,
                           const void *data, size_t len)
{
    MuxBuf b;

    if (!c || len == 0 || !data)
        return false;
    mux_buf_init(&b);
    mux_buf_u32(&b, pane_id);
    mux_buf_bytes(&b, data, len);
    return send_buf(c, MUX_MSG_INPUT, &b);
}

bool mux_client_send_resize(MuxClient *c, uint32_t pane_id,
                            uint16_t cols, uint16_t rows)
{
    MuxBuf b;

    if (!c || cols == 0 || rows == 0)
        return false;
    mux_buf_init(&b);
    mux_buf_u32(&b, pane_id);
    mux_buf_u16(&b, cols);
    mux_buf_u16(&b, rows);
    return send_buf(c, MUX_MSG_RESIZE, &b);
}

bool mux_client_send_split(MuxClient *c, uint32_t target_pane_id,
                           SplitDir dir, float ratio,
                           uint16_t cols, uint16_t rows, const char *cwd)
{
    MuxBuf b;
    uint32_t milli = (uint32_t)(ratio * 1000.0f + 0.5f);

    mux_buf_init(&b);
    mux_buf_u32(&b, target_pane_id);
    mux_buf_u8(&b, (uint8_t)(dir == SPLIT_TOP_BOTTOM ? 1 : 0));
    mux_buf_u32(&b, milli);
    mux_buf_u16(&b, cols);
    mux_buf_u16(&b, rows);
    mux_buf_str(&b, cwd ? cwd : "");
    return send_buf(c, MUX_MSG_SPLIT_PANE, &b);
}

bool mux_client_send_new_tab(MuxClient *c, uint32_t workspace_idx,
                             uint16_t cols, uint16_t rows, const char *cwd)
{
    MuxBuf b;

    mux_buf_init(&b);
    mux_buf_u32(&b, workspace_idx);
    mux_buf_u16(&b, cols);
    mux_buf_u16(&b, rows);
    mux_buf_str(&b, cwd ? cwd : "");
    return send_buf(c, MUX_MSG_NEW_TAB, &b);
}

bool mux_client_send_new_workspace(MuxClient *c, const char *name,
                                   uint16_t cols, uint16_t rows,
                                   const char *cwd)
{
    MuxBuf b;

    mux_buf_init(&b);
    mux_buf_str(&b, name ? name : "");
    mux_buf_u16(&b, cols);
    mux_buf_u16(&b, rows);
    mux_buf_str(&b, cwd ? cwd : "");
    return send_buf(c, MUX_MSG_NEW_WORKSPACE, &b);
}

bool mux_client_send_close_pane(MuxClient *c, uint32_t pane_id)
{
    MuxBuf b;

    mux_buf_init(&b);
    mux_buf_u32(&b, pane_id);
    return send_buf(c, MUX_MSG_CLOSE_PANE, &b);
}

bool mux_client_send_layout_sync(MuxClient *c, const Layout *l)
{
    MuxBuf b;
    int wi, ti;

    if (!c || !l)
        return false;
    mux_buf_init(&b);
    mux_buf_u32(&b, (uint32_t)l->active_workspace);
    mux_buf_u32(&b, (uint32_t)l->workspace_count);
    for (wi = 0; wi < l->workspace_count; wi++) {
        const Workspace *ws = l->workspaces[wi];
        mux_buf_u32(&b, (uint32_t)ws->active_tab);
        mux_buf_u32(&b, (uint32_t)ws->tab_count);
        for (ti = 0; ti < ws->tab_count; ti++) {
            const Tab *tab = ws->tabs[ti];
            char tree[2048] = "";
            session_store_format_tree(tab->root, tree, sizeof tree);
            mux_buf_u32(&b, tab->active_pane_id);
            mux_buf_u32(&b, tab->zoomed_pane_id);
            mux_buf_str(&b, tree);
        }
    }
    return send_buf(c, MUX_MSG_LAYOUT_SYNC, &b);
}

bool mux_client_send_kill_server(MuxClient *c)
{
    if (!c || !mux_client_connected(c))
        return false;
    return mux_ipc_send(c->conn, MUX_MSG_KILL_SERVER, NULL, 0);
}

bool mux_client_decode_state(const void *payload, uint32_t length,
                             MuxStateSnapshot *out)
{
    MuxReader r;
    uint32_t wi, ti, pi;

    if (!payload || !out)
        return false;
    memset(out, 0, sizeof *out);
    r.data = (const uint8_t *)payload;
    r.len = length;
    r.pos = 0;

    if (!mux_read_u32(&r, &out->active_workspace) ||
        !mux_read_u32(&r, &out->workspace_count))
        return false;
    if (out->workspace_count > LAYOUT_MAX_WORKSPACES)
        return false;

    for (wi = 0; wi < out->workspace_count; wi++) {
        MuxSnapshotWorkspace *ws = &out->workspaces[wi];
        if (!mux_read_str(&r, ws->name, sizeof ws->name) ||
            !mux_read_u32(&r, &ws->active_tab) ||
            !mux_read_u32(&r, &ws->tab_count))
            return false;
        if (ws->tab_count > LAYOUT_MAX_TABS)
            return false;
        for (ti = 0; ti < ws->tab_count; ti++) {
            MuxSnapshotTab *tab = &ws->tabs[ti];
            if (!mux_read_str(&r, tab->title, sizeof tab->title) ||
                !mux_read_u32(&r, &tab->active_pane_id) ||
                !mux_read_u32(&r, &tab->zoomed_pane_id) ||
                !mux_read_str(&r, tab->tree, sizeof tab->tree))
                return false;
        }
    }

    if (!mux_read_u32(&r, &out->pane_count))
        return false;
    if (out->pane_count > LAYOUT_MAX_PANES)
        return false;
    for (pi = 0; pi < out->pane_count; pi++) {
        MuxSnapshotPane *p = &out->panes[pi];
        uint8_t exited = 0;
        if (!mux_read_u32(&r, &p->id) ||
            !mux_read_u16(&r, &p->cols) ||
            !mux_read_u16(&r, &p->rows) ||
            !mux_read_u8(&r, &exited) ||
            !mux_read_str(&r, p->cwd, sizeof p->cwd) ||
            !mux_read_str(&r, p->title, sizeof p->title))
            return false;
        p->exited = exited != 0;
    }
    return true;
}

int mux_cli_start(const char *session_name)
{
    const char *name = (session_name && session_name[0]) ? session_name : "default";
    char err[256] = "";

    if (mux_ipc_is_listening(name)) {
        printf("mux session '%s' is already running\n", name);
        return 0;
    }
    if (!mux_ipc_spawn_server(name, err, sizeof err)) {
        fprintf(stderr, "mux start '%s' failed: %s\n", name,
                err[0] ? err : "unknown error");
        return 1;
    }
    printf("started mux session '%s'\n", name);
    return 0;
}

int mux_cli_list(void)
{
    char names[32][64];
    int count = mux_ipc_list_sessions(names, 32);
    int i;

    if (count == 0) {
        printf("no active mux sessions\n");
        return 0;
    }
    for (i = 0; i < count; i++) {
        MuxConn *conn = mux_ipc_connect(names[i], 300);
        uint32_t rtype = 0, rlen = 0;
        void *payload = NULL;

        if (conn && mux_ipc_send(conn, MUX_MSG_LIST_REQ, NULL, 0) &&
            mux_ipc_recv(conn, &rtype, &payload, &rlen, 500) == 1 &&
            rtype == MUX_MSG_LIST_RESP) {
            MuxReader r;
            char sname[64] = "";
            uint32_t ws = 0, tabs = 0, panes = 0, clients = 0;

            r.data = (const uint8_t *)payload;
            r.len = rlen;
            r.pos = 0;
            mux_read_str(&r, sname, sizeof sname);
            mux_read_u32(&r, &ws);
            mux_read_u32(&r, &tabs);
            mux_read_u32(&r, &panes);
            mux_read_u32(&r, &clients);
            printf("%-16s  workspaces=%u  tabs=%u  panes=%u  clients=%u\n",
                   sname[0] ? sname : names[i], ws, tabs, panes, clients);
            free(payload);
        } else {
            printf("%-16s  (active)\n", names[i]);
            free(payload);
        }
        if (conn)
            mux_ipc_conn_close(conn);
    }
    return 0;
}

int mux_cli_kill(const char *session_name)
{
    const char *name = (session_name && session_name[0]) ? session_name : "default";
    MuxConn *conn = mux_ipc_connect(name, 500);
    uint64_t deadline;

    if (!conn) {
        fprintf(stderr, "no running mux session '%s'\n", name);
        return 1;
    }
    mux_ipc_send(conn, MUX_MSG_KILL_SERVER, NULL, 0);
    mux_ipc_conn_close(conn);

    deadline = SDL_GetTicks() + 2000;
    while (SDL_GetTicks() < deadline) {
        if (!mux_ipc_is_listening(name)) {
            printf("killed mux session '%s'\n", name);
            return 0;
        }
        SDL_Delay(20);
    }
    printf("sent kill to mux session '%s'\n", name);
    return 0;
}
