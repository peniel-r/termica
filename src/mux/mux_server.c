#include "mux_server.h"

#include "mux_ipc.h"
#include "session.h"

#include <ghostty/vt/snapshot.h>
#include <stdio.h>

#define PEER_MAX 8
#define QUEUE_FRAMES 256
#define INPUT_BYTES (4u * 1024u * 1024u)
#define OUTPUT_BYTES (32u * 1024u * 1024u)

bool mux_server_write_tree(MuxBuf *buf, const SplitNode *root)
{
    if (!root || buf->oom)
        return false;
    if (root->kind == SPLIT_NODE_LEAF) {
        mux_buf_u8(buf, 0);
        mux_buf_u32(buf, root->pane_id);
        return !buf->oom;
    }
    mux_buf_u8(buf, root->dir == SPLIT_LEFT_RIGHT ? 1 : 2);
    mux_buf_u16(buf, (uint16_t)(root->ratio * 1000.0f + 0.5f));
    return mux_server_write_tree(buf, root->first) &&
           mux_server_write_tree(buf, root->second);
}

static SplitNode *read_tree(MuxReader *r, SplitNode *parent, int *remaining)
{
    uint8_t tag;
    if (*remaining == 0 || !mux_read_u8(r, &tag) || tag > 2)
        return NULL;
    --*remaining;
    SplitNode *n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    n->parent = parent;
    if (tag == 0) {
        n->kind = SPLIT_NODE_LEAF;
        if (mux_read_u32(r, &n->pane_id) && n->pane_id)
            return n;
    } else {
        uint16_t ratio;
        n->kind = SPLIT_NODE_BRANCH;
        n->dir = tag == 1 ? SPLIT_LEFT_RIGHT : SPLIT_TOP_BOTTOM;
        if (mux_read_u16(r, &ratio) && ratio >= 100 && ratio <= 900) {
            n->ratio = (float)ratio / 1000.0f;
            n->first = read_tree(r, n, remaining);
            if (n->first) {
                n->second = read_tree(r, n, remaining);
                if (n->second)
                    return n;
            }
        }
    }
    layout_free_tree(n);
    return NULL;
}

SplitNode *mux_server_read_tree(MuxReader *reader)
{
    int remaining = 2 * LAYOUT_MAX_PANES - 1;
    return read_tree(reader, NULL, &remaining);
}

typedef struct Frame {
    uint32_t type, len;
    void *data;
} Frame;

typedef struct Queue {
    Frame frames[QUEUE_FRAMES];
    unsigned head, count;
    size_t bytes;
} Queue;

typedef struct Server Server;
typedef struct Peer {
    Server *server;
    MuxConn *conn;
    SDL_Mutex *lock;
    SDL_Condition *writable;
    SDL_Thread *reader, *writer;
    Queue in, out;
    /* Shared fields under lock; attachment/role belong to the owner loop. */
    bool stop, eof, finish, sent;
    uint64_t attach_order;
} Peer;

struct Server {
    const char *name;
    const Settings *settings;
    Layout layout;
    MuxListener *listener;
    SDL_Thread *acceptor;
    SDL_Mutex *lock;
    SDL_Condition *event;
    bool wake, stopping, quit;
    MuxConn *accepts[PEER_MAX];
    unsigned accept_count;
    Peer *peers[PEER_MAX];
    Peer *controller;
    uint64_t next_attach_order;
};

static bool queue_push(Queue *q, Frame f, size_t limit)
{
    if (q->count == QUEUE_FRAMES || f.len > limit - q->bytes)
        return false;
    q->frames[(q->head + q->count) % QUEUE_FRAMES] = f;
    ++q->count;
    q->bytes += f.len;
    return true;
}

static Frame queue_pop(Queue *q)
{
    Frame f = q->frames[q->head];
    q->head = (q->head + 1) % QUEUE_FRAMES;
    --q->count;
    q->bytes -= f.len;
    return f;
}

static void wake_server(Server *s)
{
    SDL_LockMutex(s->lock);
    s->wake = true;
    SDL_SignalCondition(s->event);
    SDL_UnlockMutex(s->lock);
}

static void on_output(void *userdata)
{
    wake_server(userdata);
}

static void peer_stop(Peer *p)
{
    SDL_LockMutex(p->lock);
    p->stop = true;
    SDL_SignalCondition(p->writable);
    SDL_UnlockMutex(p->lock);
    mux_ipc_conn_shutdown(p->conn);
    wake_server(p->server);
}

static int SDLCALL read_peer(void *userdata)
{
    Peer *p = userdata;
    int timeout = MUX_IPC_FRAME_TIMEOUT_MS;
    for (;;) {
        Frame f;
        if (mux_ipc_recv(p->conn, &f.type, &f.data, &f.len, timeout) != 1)
            break;
        timeout = -1;
        SDL_LockMutex(p->lock);
        bool stopping = p->stop || p->finish;
        bool queued = !stopping && queue_push(&p->in, f, INPUT_BYTES);
        SDL_UnlockMutex(p->lock);
        if (!queued) {
            free(f.data);
            if (!stopping)
                peer_stop(p);
            break;
        }
        wake_server(p->server);
    }
    SDL_LockMutex(p->lock);
    p->eof = true;
    SDL_UnlockMutex(p->lock);
    wake_server(p->server);
    return 0;
}

static int SDLCALL write_peer(void *userdata)
{
    Peer *p = userdata;
    for (;;) {
        SDL_LockMutex(p->lock);
        while (!p->stop && !p->finish && !p->out.count)
            SDL_WaitCondition(p->writable, p->lock);
        if (p->stop || !p->out.count) {
            p->sent = true;
            SDL_UnlockMutex(p->lock);
            wake_server(p->server);
            return 0;
        }
        Frame f = queue_pop(&p->out);
        SDL_UnlockMutex(p->lock);
        bool ok = mux_ipc_send(p->conn, f.type, f.data, f.len);
        free(f.data);
        if (!ok) {
            peer_stop(p);
            return 0;
        }
    }
}

static int SDLCALL accept_peers(void *userdata)
{
    Server *s = userdata;
    for (;;) {
        MuxConn *conn = mux_ipc_accept(s->listener, 100);
        SDL_LockMutex(s->lock);
        bool stop = s->stopping;
        if (conn && !stop && s->accept_count < PEER_MAX) {
            s->accepts[s->accept_count++] = conn;
            conn = NULL;
            s->wake = true;
            SDL_SignalCondition(s->event);
        }
        SDL_UnlockMutex(s->lock);
        if (conn)
            mux_ipc_conn_close(conn);
        if (stop)
            return 0;
    }
}

static void free_peer(Peer *p)
{
    mux_ipc_conn_shutdown(p->conn);
    if (p->lock && p->writable) {
        SDL_LockMutex(p->lock);
        p->stop = true;
        SDL_SignalCondition(p->writable);
        SDL_UnlockMutex(p->lock);
    }
    if (p->reader)
        SDL_WaitThread(p->reader, NULL);
    if (p->writer)
        SDL_WaitThread(p->writer, NULL);
    mux_ipc_conn_close(p->conn);
    while (p->in.count)
        free(queue_pop(&p->in).data);
    while (p->out.count)
        free(queue_pop(&p->out).data);
    SDL_DestroyCondition(p->writable);
    SDL_DestroyMutex(p->lock);
    free(p);
}

static void adopt_peers(Server *s)
{
    MuxConn *conns[PEER_MAX];
    SDL_LockMutex(s->lock);
    unsigned count = s->accept_count;
    memcpy(conns, s->accepts, count * sizeof *conns);
    s->accept_count = 0;
    SDL_UnlockMutex(s->lock);
    for (unsigned i = 0; i < count; ++i) {
        unsigned slot = 0;
        while (slot < PEER_MAX && s->peers[slot])
            ++slot;
        Peer *p = slot < PEER_MAX ? calloc(1, sizeof *p) : NULL;
        if (!p) {
            mux_ipc_conn_close(conns[i]);
            continue;
        }
        p->conn = conns[i];
        p->server = s;
        p->lock = SDL_CreateMutex();
        p->writable = SDL_CreateCondition();
        if (p->lock && p->writable) {
            p->reader = SDL_CreateThread(read_peer, "mux receive", p);
            p->writer = SDL_CreateThread(write_peer, "mux send", p);
        }
        if (p->reader && p->writer)
            s->peers[slot] = p;
        else
            free_peer(p);
    }
}

/* Transfers the allocation into the outbound FIFO, or disconnects the peer
 * rather than leaving it with a hole in its terminal stream. */
static bool enqueue(Peer *p, uint32_t type, void *data, uint32_t len)
{
    SDL_LockMutex(p->lock);
    bool queued = !p->stop && !p->finish &&
                  queue_push(&p->out, (Frame){type, len, data}, OUTPUT_BYTES);
    if (queued)
        SDL_SignalCondition(p->writable);
    SDL_UnlockMutex(p->lock);
    if (!queued) {
        free(data);
        peer_stop(p);
    }
    return queued;
}

static bool send_buf(Peer *p, uint32_t type, MuxBuf *buf)
{
    bool ok = false;
    if (buf->oom) {
        mux_buf_free(buf);
        peer_stop(p);
    } else {
        ok = enqueue(p, type, buf->data, (uint32_t)buf->len);
        *buf = (MuxBuf){0};
    }
    return ok;
}

static void broadcast(Server *s, Peer *except, uint32_t type,
                      const void *data, uint32_t len)
{
    for (unsigned i = 0; i < PEER_MAX; ++i) {
        Peer *p = s->peers[i];
        if (!p || !p->attach_order || p == except)
            continue;
        void *copy = malloc(len);
        if (!copy) {
            peer_stop(p);
            continue;
        }
        memcpy(copy, data, len);
        enqueue(p, type, copy, len);
    }
}

static void broadcast_buf(Server *s, Peer *except, uint32_t type, MuxBuf *buf)
{
    if (buf->oom) {
        for (unsigned i = 0; i < PEER_MAX; ++i) {
            Peer *p = s->peers[i];
            if (p && p->attach_order && p != except)
                peer_stop(p);
        }
    } else {
        broadcast(s, except, type, buf->data, (uint32_t)buf->len);
    }
    mux_buf_free(buf);
}

static void finish_peer(Peer *p)
{
    p->attach_order = 0;
    SDL_LockMutex(p->lock);
    p->finish = true;
    SDL_SignalCondition(p->writable);
    SDL_UnlockMutex(p->lock);
}

static void send_error(Peer *p, const char *text)
{
    MuxBuf b = {0};
    mux_buf_str(&b, text);
    send_buf(p, MUX_MSG_ERROR, &b);
}

static bool send_welcome(Server *s, Peer *p)
{
    MuxBuf b = {0};
    mux_buf_u32(&b, MUX_PROTO_VERSION);
    mux_buf_str(&b, s->name);
    mux_buf_u8(&b, p == s->controller);
    return send_buf(p, MUX_MSG_WELCOME, &b);
}

static void remove_dead_peers(Server *s)
{
    Peer *next = NULL;
    for (unsigned i = 0; i < PEER_MAX; ++i) {
        Peer *p = s->peers[i];
        if (!p)
            continue;
        SDL_LockMutex(p->lock);
        bool dead = p->stop || p->sent || (p->eof && !p->in.count && !p->finish);
        SDL_UnlockMutex(p->lock);
        if (dead) {
            if (p == s->controller)
                s->controller = NULL;
            s->peers[i] = NULL;
            free_peer(p);
        } else if (p->attach_order && (!next || p->attach_order < next->attach_order)) {
            next = p;
        }
    }
    if (!s->controller && next) {
        s->controller = next;
        send_welcome(s, next);
    }
}

static void release_pane(Pane *p, void *ctx)
{
    (void)ctx;
    session_free(p->session);
    free(p->session);
}

typedef struct Spawn {
    uint16_t cols, rows;
    char cwd[4096];
    char args[SETTINGS_MAX_ARGS][SETTINGS_ARG_MAX];
    const char *argv[SETTINGS_MAX_ARGS];
    SettingsEnv env[SETTINGS_MAX_ENV];
    uint16_t argc, envc;
    uint32_t request;
    uint8_t activate;
} Spawn;

static bool read_size(MuxReader *r, uint16_t *cols, uint16_t *rows)
{
    return mux_read_u16(r, cols) && mux_read_u16(r, rows) &&
           *cols && *rows && *cols <= MUX_GRID_MAX && *rows <= MUX_GRID_MAX;
}

static bool read_spawn(MuxReader *r, Spawn *spawn, bool new_tab)
{
    if (!read_size(r, &spawn->cols, &spawn->rows) ||
        !mux_read_str(r, spawn->cwd, sizeof spawn->cwd))
        return false;
    if (r->pos == r->len)
        return true;
    if (!mux_read_u16(r, &spawn->argc) || spawn->argc > SETTINGS_MAX_ARGS)
        return false;
    for (unsigned i = 0; i < spawn->argc; ++i) {
        if (!mux_read_str(r, spawn->args[i], sizeof spawn->args[i]) ||
            (i == 0 && !spawn->args[i][0]))
            return false;
        spawn->argv[i] = spawn->args[i];
    }
    if (!mux_read_u16(r, &spawn->envc) || spawn->envc > SETTINGS_MAX_ENV)
        return false;
    for (unsigned i = 0; i < spawn->envc; ++i) {
        SettingsEnv *e = &spawn->env[i];
        if (!mux_read_str(r, e->key, sizeof e->key) || !e->key[0] ||
            strchr(e->key, '=') || !mux_read_str(r, e->value, sizeof e->value))
            return false;
    }
    if (new_tab && r->pos != r->len &&
        (!mux_read_u32(r, &spawn->request) ||
         !mux_read_u8(r, &spawn->activate) || spawn->activate > 1))
        return false;
    return r->pos == r->len;
}

static bool merge_env(Settings *settings, const Spawn *spawn)
{
    for (unsigned i = 0; i < spawn->envc; ++i) {
        int j = 0;
        while (j < settings->env_count &&
               strcmp(settings->env[j].key, spawn->env[i].key) != 0)
            ++j;
        if (j == SETTINGS_MAX_ENV)
            return false;
        if (j == settings->env_count)
            ++settings->env_count;
        settings->env[j] = spawn->env[i];
    }
    return true;
}

typedef struct Location {
    Workspace *ws;
    Tab *tab;
    int wi, ti;
} Location;

static bool locate_pane(const Layout *l, uint32_t id, Location *out)
{
    for (int w = 0; w < l->workspace_count; ++w) {
        Workspace *ws = l->workspaces[w];
        for (int t = 0; t < ws->tab_count; ++t) {
            Tab *tab = ws->tabs[t];
            Pane *panes[LAYOUT_MAX_PANES];
            int n = layout_collect_tab_panes(l, tab, panes, LAYOUT_MAX_PANES);
            for (int i = 0; i < n; ++i) {
                if (panes[i]->id == id) {
                    *out = (Location){ws, tab, w, t};
                    return true;
                }
            }
        }
    }
    return false;
}

static Pane *add_pane(Server *s, const Spawn *spawn, const char *inherit_cwd,
                      const char *workspace_name, Workspace *ws, Tab *split,
                      uint32_t target, SplitDir dir, float ratio)
{
    Layout *l = &s->layout;
    if (l->pane_count >= LAYOUT_MAX_PANES || l->next_id > UINT32_MAX - 3 ||
        (workspace_name && l->workspace_count >= LAYOUT_MAX_WORKSPACES) ||
        (ws && !split && ws->tab_count >= LAYOUT_MAX_TABS))
        return NULL;
    const Settings *settings = s->settings;
    Settings merged;
    if (spawn->envc) {
        merged = *settings;
        if (!merge_env(&merged, spawn))
            return NULL;
        settings = &merged;
    }
    Session *session = malloc(sizeof *session);
    if (!session)
        return NULL;
    if (!session_init(session, spawn->cols, spawn->rows, NULL, NULL)) {
        free(session);
        return NULL;
    }
    size_t continuation_limit = 1024u * 1024u;
    if (ghostty_terminal_set(session->term.handle,
                             GHOSTTY_TERMINAL_OPT_CONTINUATION_MAX_BYTES,
                             &continuation_limit) != GHOSTTY_SUCCESS) {
        session_free(session);
        free(session);
        return NULL;
    }
    term_set_scrollback_lines(&session->term, (size_t)settings->scrollback_lines);
    term_resize(&session->term, spawn->cols, spawn->rows, 10, 20);
    Pane *p = layout_create_pane(l, 0, session);
    if (!p) {
        session_free(session);
        free(session);
        return NULL;
    }
    p->columns = spawn->cols;
    p->rows = spawn->rows;
    int old_workspace = l->active_workspace;
    if (workspace_name)
        ws = layout_add_workspace(l, workspace_name);
    Tab *tab = split;
    if (split && !layout_split_pane(l, split, target, dir, ratio, p))
        tab = NULL;
    else if (!split && ws)
        tab = layout_add_tab(l, ws, p);
    if (!tab) {
        layout_discard_unattached_pane(l, p->id, release_pane, NULL);
        if (workspace_name && ws) {
            layout_remove_workspace(l, l->workspace_count - 1, release_pane, NULL);
            l->active_workspace = old_workspace;
        }
        return NULL;
    }
    for (int i = 0; i < l->workspace_count; ++i) {
        if (l->workspaces[i] == ws) {
            l->active_workspace = i;
            break;
        }
    }
    session->tab_id = tab->id;
    SessionSpawnOptions opts = {
        .cwd = spawn->cwd[0] ? spawn->cwd : inherit_cwd,
        .command = spawn->argv,
        .command_argc = spawn->argc,
    };
    session_spawn_shell_ex(session, settings, &opts, spawn->cols, spawn->rows,
                           on_output, s);
    if (!session->pty)
        session->shell_exited = true;
    return p;
}

static void encode_state(const Layout *l, MuxBuf *b)
{
    mux_buf_u32(b, (uint32_t)l->active_workspace);
    mux_buf_u32(b, (uint32_t)l->workspace_count);
    for (int w = 0; w < l->workspace_count; ++w) {
        Workspace *ws = l->workspaces[w];
        mux_buf_u32(b, ws->id);
        mux_buf_str(b, ws->name);
        mux_buf_u32(b, (uint32_t)ws->active_tab);
        mux_buf_u32(b, (uint32_t)ws->tab_count);
        for (int t = 0; t < ws->tab_count; ++t) {
            Tab *tab = ws->tabs[t];
            mux_buf_u32(b, tab->id);
            mux_buf_str(b, tab->title);
            mux_buf_u8(b, tab->color);
            mux_buf_u8(b, tab->pinned ? 1 : 0);
            mux_buf_str(b, tab->icon);
            mux_buf_u32(b, tab->active_pane_id);
            mux_buf_u32(b, tab->zoomed_pane_id);
            if (!mux_server_write_tree(b, tab->root)) {
                b->oom = true;
                return;
            }
        }
    }
    mux_buf_u32(b, (uint32_t)l->pane_count);
    for (int i = 0; i < l->pane_count; ++i) {
        Pane *p = l->panes[i];
        Session *session = p->session;
        const char *cwd = term_pwd(&session->term);
        mux_buf_u32(b, p->id);
        mux_buf_u16(b, (uint16_t)p->columns);
        mux_buf_u16(b, (uint16_t)p->rows);
        mux_buf_u8(b, session->shell_exited);
        mux_buf_str(b, cwd ? cwd : "");
        mux_buf_str(b, session->term.title[0] ? session->term.title : p->title_override);
    }
}

static bool snapshot_write(void *ctx, const uint8_t *data, size_t len)
{
    MuxBuf *b = ctx;
    mux_buf_bytes(b, data, len);
    return !b->oom;
}

static void encode_pane(const Pane *p, MuxBuf *b)
{
    mux_buf_u32(b, p->id);
    mux_buf_u16(b, (uint16_t)p->columns);
    mux_buf_u16(b, (uint16_t)p->rows);
    mux_buf_u8(b, p->session->shell_exited);
    const Term *term = &p->session->term;
    unsigned vars = term_user_var_count(term);
    mux_buf_u16(b, (uint16_t)vars);
    for (unsigned i = 0; i < vars; i++) {
        const TermUserVar *var = term_user_var_at(term, i);
        mux_buf_str(b, var->key);
        mux_buf_str(b, var->value);
    }
    GhosttyWriter writer = {.write = snapshot_write, .userdata = b};
    if (!b->oom && ghostty_snapshot_encode(p->session->term.handle, writer) != GHOSTTY_SUCCESS)
        b->oom = true;
}

static void send_attach(Server *s, Peer *p)
{
    if (!send_welcome(s, p))
        return;
    MuxBuf b = {0};
    encode_state(&s->layout, &b);
    if (!send_buf(p, MUX_MSG_STATE_SNAPSHOT, &b))
        return;
    for (int i = 0; i < s->layout.pane_count; ++i) {
        encode_pane(s->layout.panes[i], &b);
        if (!send_buf(p, MUX_MSG_PANE_SNAPSHOT, &b))
            return;
    }
}

static void broadcast_state(Server *s, Peer *except)
{
    MuxBuf b = {0};
    encode_state(&s->layout, &b);
    broadcast_buf(s, except, MUX_MSG_STATE_SNAPSHOT, &b);
}

static void announce_pane(Server *s, const Pane *p)
{
    broadcast_state(s, NULL);
    MuxBuf b = {0};
    encode_pane(p, &b);
    broadcast_buf(s, NULL, MUX_MSG_PANE_SNAPSHOT, &b);
}

/* IP-202 (protocol v3): LAYOUT_SYNC carries the whole structure, so tabs can
 * be reordered, restyled and pinned, panes can move between tabs and
 * workspaces, and a tab id of 0 asks for a new tab. Every pane must appear
 * exactly once, and the workspaces stay as they are. */
typedef struct TabUpdate {
    Tab       *tab;        /* existing tab, or a fresh one for id 0 */
    bool       fresh;
    SplitNode *root;
    uint32_t   active, zoom;
    char       title[sizeof ((Tab *)0)->title];
    char       icon[LAYOUT_TAB_ICON_MAX];
    uint8_t    color, pinned;
} TabUpdate;

typedef struct SyncCheck {
    const Layout *l;
    uint32_t      seen[LAYOUT_MAX_PANES];
    int           seen_count;
} SyncCheck;

static bool take_leaves(SyncCheck *c, const SplitNode *node, uint32_t active, uint32_t zoom,
                        bool *has_active, bool *has_zoom)
{
    if (node->kind == SPLIT_NODE_BRANCH)
        return take_leaves(c, node->first, active, zoom, has_active, has_zoom) &&
               take_leaves(c, node->second, active, zoom, has_active, has_zoom);
    if (!layout_find_pane(c->l, node->pane_id) || c->seen_count == LAYOUT_MAX_PANES)
        return false;
    for (int i = 0; i < c->seen_count; ++i)
        if (c->seen[i] == node->pane_id)
            return false;
    c->seen[c->seen_count++] = node->pane_id;
    *has_active |= node->pane_id == active;
    *has_zoom |= node->pane_id == zoom;
    return true;
}

static Tab *find_tab(Layout *l, uint32_t id)
{
    for (int w = 0; w < l->workspace_count; ++w)
        for (int t = 0; t < l->workspaces[w]->tab_count; ++t)
            if (l->workspaces[w]->tabs[t]->id == id)
                return l->workspaces[w]->tabs[t];
    return NULL;
}

static void set_tab_ids(Layout *l, const SplitNode *node, uint32_t tab_id)
{
    if (node->kind == SPLIT_NODE_BRANCH) {
        set_tab_ids(l, node->first, tab_id);
        set_tab_ids(l, node->second, tab_id);
        return;
    }
    Pane *pane = layout_find_pane(l, node->pane_id);
    if (pane && pane->session)
        pane->session->tab_id = tab_id;
}

static bool apply_layout_sync(Layout *l, MuxReader *r)
{
    enum { MAX_UPDATES = LAYOUT_MAX_WORKSPACES * LAYOUT_MAX_TABS };
    static TabUpdate updates[MAX_UPDATES];
    uint32_t active_ws, count;
    uint32_t active_tabs[LAYOUT_MAX_WORKSPACES], tab_counts[LAYOUT_MAX_WORKSPACES];
    SyncCheck check = {.l = l};
    unsigned total = 0;
    bool valid = false;

    if (!mux_read_u32(r, &active_ws) || !mux_read_u32(r, &count) ||
        count != (uint32_t)l->workspace_count || active_ws >= count)
        return false;
    for (unsigned w = 0; w < count; ++w) {
        uint32_t id;
        if (!mux_read_u32(r, &id) || id != l->workspaces[w]->id ||
            !mux_read_u32(r, &active_tabs[w]) || !mux_read_u32(r, &tab_counts[w]) ||
            tab_counts[w] == 0 || tab_counts[w] > LAYOUT_MAX_TABS ||
            active_tabs[w] >= tab_counts[w])
            goto cleanup;
        for (unsigned t = 0; t < tab_counts[w]; ++t) {
            TabUpdate *u = &updates[total++];
            uint32_t tab_id;
            bool has_active = false, has_zoom = false;
            *u = (TabUpdate){0};
            if (!mux_read_u32(r, &tab_id) || !mux_read_str(r, u->title, sizeof u->title) ||
                !mux_read_u8(r, &u->color) || !mux_read_u8(r, &u->pinned) || u->pinned > 1 ||
                !mux_read_str(r, u->icon, sizeof u->icon) ||
                !mux_read_u32(r, &u->active) || !mux_read_u32(r, &u->zoom) ||
                !(u->root = mux_server_read_tree(r)))
                goto cleanup;
            if (tab_id) {
                u->tab = find_tab(l, tab_id);
                if (!u->tab)
                    goto cleanup;
                for (unsigned k = 0; k + 1 < total; ++k)
                    if (updates[k].tab == u->tab)
                        goto cleanup;
            } else {
                if (l->next_id == UINT32_MAX || !(u->tab = calloc(1, sizeof *u->tab)))
                    goto cleanup;
                u->fresh = true;
            }
            if (!take_leaves(&check, u->root, u->active, u->zoom ? u->zoom : u->active,
                             &has_active, &has_zoom) || !has_active || !has_zoom)
                goto cleanup;
        }
    }
    if (r->pos != r->len || check.seen_count != l->pane_count)
        goto cleanup;

    /* Valid: nothing below can fail. Tabs left out are now empty. */
    valid = true;
    for (int w = 0; w < l->workspace_count; ++w) {
        Workspace *ws = l->workspaces[w];
        for (int t = 0; t < ws->tab_count; ++t) {
            bool kept = false;
            for (unsigned k = 0; k < total && !kept; ++k)
                kept = updates[k].tab == ws->tabs[t];
            if (!kept) {
                layout_free_tree(ws->tabs[t]->root);
                free(ws->tabs[t]);
            }
        }
    }
    total = 0;
    for (unsigned w = 0; w < count; ++w) {
        Workspace *ws = l->workspaces[w];
        ws->tab_count = (int)tab_counts[w];
        ws->active_tab = (int)active_tabs[w];
        for (unsigned t = 0; t < tab_counts[w]; ++t) {
            TabUpdate *u = &updates[total++];
            Tab *tab = u->tab;
            if (u->fresh)
                tab->id = l->next_id++;
            else
                layout_free_tree(tab->root);
            tab->root = u->root;
            u->root = NULL;
            u->fresh = false;
            tab->active_pane_id = u->active;
            tab->zoomed_pane_id = u->zoom;
            tab->color = u->color;
            tab->pinned = u->pinned != 0;
            memcpy(tab->title, u->title, sizeof tab->title);
            memcpy(tab->icon, u->icon, sizeof tab->icon);
            ws->tabs[t] = tab;
            set_tab_ids(l, tab->root, tab->id);
        }
        for (int t = ws->tab_count; t < LAYOUT_MAX_TABS; ++t)
            ws->tabs[t] = NULL;
        layout_normalize_pins(ws);
    }
    l->active_workspace = (int)active_ws;
    total = 0;
cleanup:
    for (unsigned i = 0; i < total; ++i) {
        layout_free_tree(updates[i].root);
        if (updates[i].fresh)
            free(updates[i].tab);
    }
    return valid;
}

static void send_list(Server *s, Peer *p)
{
    unsigned tabs = 0, clients = 0;
    for (int w = 0; w < s->layout.workspace_count; ++w)
        tabs += (unsigned)s->layout.workspaces[w]->tab_count;
    for (unsigned i = 0; i < PEER_MAX; ++i)
        clients += s->peers[i] && s->peers[i]->attach_order;
    MuxBuf b = {0};
    mux_buf_str(&b, s->name);
    mux_buf_u32(&b, (uint32_t)s->layout.workspace_count);
    mux_buf_u32(&b, tabs);
    mux_buf_u32(&b, (uint32_t)s->layout.pane_count);
    mux_buf_u32(&b, clients);
    send_buf(p, MUX_MSG_LIST_RESP, &b);
}

static void send_created(Peer *p, uint32_t request, uint32_t tab)
{
    if (!request)
        return;
    MuxBuf b = {0};
    mux_buf_u32(&b, request);
    mux_buf_u32(&b, tab);
    send_buf(p, MUX_MSG_NEW_PANE, &b);
}

static Workspace *find_workspace(Layout *l, uint32_t id)
{
    if (!id)
        return layout_active_workspace(l);
    for (int w = 0; w < l->workspace_count; ++w) {
        if (l->workspaces[w]->id == id)
            return l->workspaces[w];
    }
    return NULL;
}

static bool handle_controller(Server *s, Peer *p, uint32_t type, MuxReader *r)
{
    Layout *l = &s->layout;
    uint32_t id;
    uint16_t cols, rows;
    Location loc;
    Pane *pane;
    switch (type) {
    case MUX_MSG_INPUT:
        if (!mux_read_u32(r, &id) || r->pos == r->len)
            return false;
        pane = layout_find_pane(l, id);
        if (!pane || !pane->session->pty || pane->session->shell_exited ||
            !pty_write(pane->session->pty, r->data + r->pos, r->len - r->pos))
            send_error(p, "pane is not accepting input");
        return true;

    case MUX_MSG_RESIZE:
        if (!mux_read_u32(r, &id) || !read_size(r, &cols, &rows) || r->pos != r->len)
            return false;
        pane = layout_find_pane(l, id);
        if (!pane) {
            send_error(p, "unknown pane");
        } else if (pane->columns != cols || pane->rows != rows) {
            session_resize(pane->session, cols, rows, 10, 20);
            pane->columns = cols;
            pane->rows = rows;
            broadcast(s, NULL, MUX_MSG_RESIZE, r->data, (uint32_t)r->len);
        }
        return true;

    case MUX_MSG_NEW_TAB:
    case MUX_MSG_NEW_WORKSPACE:
    case MUX_MSG_SPLIT_PANE: {
        Spawn spawn = {.activate = 1};
        Workspace *ws = NULL;
        Tab *tab = NULL;
        const char *cwd = NULL, *name = NULL;
        char label[sizeof ((Workspace *)0)->name];
        uint8_t dir = 0;
        uint32_t ratio = 500;
        id = 0;
        if (type == MUX_MSG_NEW_WORKSPACE) {
            if (!mux_read_str(r, label, sizeof label))
                return false;
            name = label;
        } else if (!mux_read_u32(r, &id)) {
            return false;
        }
        if (type == MUX_MSG_SPLIT_PANE &&
            (!mux_read_u8(r, &dir) || dir > 1 || !mux_read_u32(r, &ratio) ||
             ratio < 100 || ratio > 900))
            return false;
        if (!read_spawn(r, &spawn, type == MUX_MSG_NEW_TAB))
            return false;
        if (type == MUX_MSG_NEW_TAB) {
            ws = find_workspace(l, id);
            if (!ws) {
                send_error(p, "unknown workspace");
                send_created(p, spawn.request, 0);
                return true;
            }
        } else if (type == MUX_MSG_SPLIT_PANE) {
            if (!locate_pane(l, id, &loc)) {
                send_error(p, "unknown pane");
                return true;
            }
            ws = loc.ws;
            tab = loc.tab;
            cwd = term_pwd(&layout_find_pane(l, id)->session->term);
        }
        int old_workspace = l->active_workspace;
        int old_tab = ws ? ws->active_tab : 0;
        pane = add_pane(s, &spawn, cwd, name, ws, tab, id,
                        dir ? SPLIT_TOP_BOTTOM : SPLIT_LEFT_RIGHT,
                        (float)ratio / 1000.0f);
        if (!pane) {
            send_error(p, "unable to create pane");
            send_created(p, spawn.request, 0);
            return true;
        }
        if (type == MUX_MSG_SPLIT_PANE)
            ws->active_tab = loc.ti;
        if (!spawn.activate) {
            l->active_workspace = old_workspace;
            ws->active_tab = old_tab;
        }
        announce_pane(s, pane);
        send_created(p, spawn.request, (uint32_t)pane->session->tab_id);
        return true;
    }

    case MUX_MSG_CLOSE_PANE:
        if (!mux_read_u32(r, &id) || r->pos != r->len)
            return false;
        if (!locate_pane(l, id, &loc)) {
            send_error(p, "unknown pane");
            return true;
        }
        if (!layout_close_pane(l, loc.tab, id, release_pane, NULL)) {
            layout_remove_tab(l, loc.ws, loc.ti, release_pane, NULL);
            if (loc.ws->tab_count == 0)
                layout_remove_workspace(l, loc.wi, release_pane, NULL);
        }
        if (!l->pane_count)
            s->quit = true;
        else
            broadcast_state(s, NULL);
        return true;

    case MUX_MSG_USER_VAR: {
        char key[TERM_USER_VAR_KEY_MAX], value[TERM_USER_VAR_VAL_MAX];
        if (!mux_read_u32(r, &id) || !mux_read_str(r, key, sizeof key) ||
            !mux_read_str(r, value, sizeof value) || r->pos != r->len)
            return false;
        pane = layout_find_pane(l, id);
        if (!pane || !term_set_user_var(&pane->session->term, key, value))
            send_error(p, "could not set user variable");
        else
            broadcast(s, NULL, MUX_MSG_USER_VAR, r->data, (uint32_t)r->len);
        return true;
    }

    case MUX_MSG_LAYOUT_SYNC:
        if (!apply_layout_sync(l, r)) {
            send_error(p, "invalid or stale layout update");
            return true;
        }
        broadcast_state(s, NULL);
        return true;

    default:
        return false;
    }
}

static void handle_frame(Server *s, Peer *p, Frame f)
{
    MuxReader r = {.data = f.data, .len = f.len};
    switch (f.type) {
    case MUX_MSG_HELLO: {
        uint32_t version;
        uint16_t cols, rows;
        if (p->attach_order || !mux_read_u32(&r, &version) ||
            version != MUX_PROTO_VERSION || !read_size(&r, &cols, &rows) ||
            r.pos != r.len)
            break;
        p->attach_order = ++s->next_attach_order;
        if (!s->controller)
            s->controller = p;
        send_attach(s, p);
        return;
    }

    case MUX_MSG_LIST_REQ:
        if (f.len)
            break;
        send_list(s, p);
        if (!p->attach_order)
            finish_peer(p);
        return;

    case MUX_MSG_KILL_SERVER:
        if (f.len)
            break;
        /* The transport authenticates the local account; this is a CLI
         * operation, not a terminal write reserved to the controller. */
        s->quit = true;
        return;

    case MUX_MSG_DETACH:
        if (f.len || !p->attach_order)
            break;
        p->attach_order = 0;
        peer_stop(p);
        return;

    default:
        if (p->attach_order && p != s->controller) {
            send_error(p, "only the controller can change the session");
            return;
        }
        if (p == s->controller && handle_controller(s, p, f.type, &r))
            return;
        break;
    }
    send_error(p, "invalid multiplexer message");
    finish_peer(p);
}

static bool process_messages(Server *s)
{
    bool pending = false;
    for (unsigned i = 0; i < PEER_MAX && !s->quit; ++i) {
        Peer *p = s->peers[i];
        if (!p)
            continue;
        /* Yield to PTYs and other peers under sustained command traffic. */
        for (unsigned n = 0; n < 16 && !s->quit; ++n) {
            SDL_LockMutex(p->lock);
            if (p->stop || p->finish || !p->in.count) {
                SDL_UnlockMutex(p->lock);
                break;
            }
            Frame f = queue_pop(&p->in);
            SDL_UnlockMutex(p->lock);
            handle_frame(s, p, f);
            free(f.data);
        }
        SDL_LockMutex(p->lock);
        pending |= !p->stop && !p->finish && p->in.count != 0;
        SDL_UnlockMutex(p->lock);
        if (s->controller && !s->controller->attach_order) {
            s->controller = NULL;
            remove_dead_peers(s);
        }
    }
    return pending;
}

/* Session's normal pump has no raw-byte tap. Keep the same drain and exit
 * ordering here so every byte parsed by the headless terminal is forwarded. */
static bool pump_ptys(Server *s)
{
    uint8_t frame[4 + 32768];
    bool more = false;
    for (int i = 0; i < s->layout.pane_count; ++i) {
        Pane *p = s->layout.panes[i];
        Session *session = p->session;
        if (!session->pty)
            continue;
        mux_put_u32(frame, p->id);
        size_t bytes = 0;
        bool drained = false;
        while (bytes < 65536) {
            size_t got = pty_read(session->pty, frame + 4, sizeof frame - 4);
            if (!got) {
                drained = true;
                break;
            }
            term_write(&session->term, frame + 4, got);
            broadcast(s, NULL, MUX_MSG_OUTPUT, frame, (uint32_t)got + 4);
            bytes += got;
        }
        if (!drained)
            more |= pty_pending(session->pty) != 0;
#ifndef _WIN32
        drained = drained || pty_output_drained(session->pty);
#endif
        uint32_t code;
        if (drained && !session->shell_exited &&
#ifndef _WIN32
            pty_output_drained(session->pty) &&
#endif
            pty_exit_code(session->pty, &code)) {
            session->shell_exited = true;
            mux_put_u32(frame + 4, code);
            broadcast(s, NULL, MUX_MSG_PANE_EXITED, frame, 8);
        }
    }
    return more;
}

int mux_server_run(const char *name, const Settings *settings)
{
    if (!name || !settings)
        return 1;
    Server s = {.name = name, .settings = settings};
    layout_init(&s.layout);
    s.lock = SDL_CreateMutex();
    s.event = SDL_CreateCondition();
    if (s.lock && s.event)
        s.listener = mux_ipc_listen(name);
    if (s.listener)
        s.acceptor = SDL_CreateThread(accept_peers, "mux accept", &s);
    Spawn initial = {.cols = 80, .rows = 24};
    int result = 1;
    if (s.acceptor && add_pane(&s, &initial, NULL, "main", NULL, NULL,
                               0, SPLIT_LEFT_RIGHT, 0.5f)) {
        result = 0;
        while (!s.quit) {
            remove_dead_peers(&s);
            adopt_peers(&s);
            bool pending = process_messages(&s);
            remove_dead_peers(&s);
            if (s.quit)
                break;
            bool more = pump_ptys(&s);
            SDL_LockMutex(s.lock);
            if (!pending && !more && !s.wake)
                SDL_WaitConditionTimeout(s.event, s.lock, 100);
            s.wake = false;
            SDL_UnlockMutex(s.lock);
        }
    }

    if (s.listener) {
        SDL_LockMutex(s.lock);
        s.stopping = true;
        SDL_UnlockMutex(s.lock);
        mux_ipc_listener_shutdown(s.listener);
        if (s.acceptor)
            SDL_WaitThread(s.acceptor, NULL);
        mux_ipc_listener_close(s.listener);
    }
    for (unsigned i = 0; i < s.accept_count; ++i)
        mux_ipc_conn_close(s.accepts[i]);
    for (unsigned i = 0; i < PEER_MAX; ++i) {
        if (s.peers[i])
            peer_stop(s.peers[i]);
    }
    for (unsigned i = 0; i < PEER_MAX; ++i) {
        if (s.peers[i])
            free_peer(s.peers[i]);
    }
    layout_free(&s.layout, release_pane, NULL);
    SDL_DestroyCondition(s.event);
    SDL_DestroyMutex(s.lock);
    if (result)
        fprintf(stderr, "mux: unable to start session '%s'\n", name);
    return result;
}
