#include "mux_client.h"

#include "mux_ipc.h"
#include "mux_server.h"

#include <SDL3/SDL.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MUX_CLIENT_QUEUE_CAP 1024u
#define MUX_CLIENT_QUEUE_BYTES (8u * 1024u * 1024u)
#define MUX_CLIENT_INLINE_BYTES 16u
#define MUX_CLIENT_DETACH_MS 500
#define MUX_SPAWN_CWD_CAP 4096u
#define MUX_CLI_LIST_CAP 32

typedef struct MuxOutgoing {
    uint32_t type;
    uint32_t length;
    size_t allocation;
    union {
        void *heap;
        uint8_t small[MUX_CLIENT_INLINE_BYTES];
    } data;
} MuxOutgoing;

struct MuxClient {
    MuxConn *conn;
    SDL_Mutex *lock;
    SDL_Condition *changed;
    SDL_Thread *reader;
    SDL_Thread *writer;
    MuxClientCallback on_event;
    void *userdata;

    /* Mutable connection state and both queues are protected by lock. */
    bool closing;
    bool writer_done;
    bool reader_done;
    bool disconnect_reported;
    const char *failure;
    MuxEvent input[MUX_CLIENT_QUEUE_CAP];
    size_t input_head, input_count, input_bytes;
    MuxOutgoing output[MUX_CLIENT_QUEUE_CAP];
    size_t output_head, output_count, output_bytes;
};

static const char *client_session_name(const char *name)
{
    return name && name[0] ? name : "default";
}

static void fail_locked(MuxClient *c, const char *reason)
{
    if (!c->failure) {
        c->failure = reason;
        mux_ipc_conn_shutdown(c->conn);
        SDL_BroadcastCondition(c->changed);
    }
}

static int SDLCALL reader_main(void *userdata)
{
    MuxClient *c = userdata;
    for (;;) {
        MuxEvent frame;
        int received = mux_ipc_recv(c->conn, &frame.type, &frame.payload, &frame.length, -1);
        if (received < 0)
            break;
        if (received == 0)
            continue;

        SDL_LockMutex(c->lock);
        bool notify = false;
        if (frame.type == MUX_EVENT_DISCONNECTED) {
            fail_locked(c, "mux peer sent a reserved frame type");
        } else if (!c->closing) {
            size_t bytes = MUX_FRAME_HEADER_BYTES + frame.length;
            if (c->input_count == MUX_CLIENT_QUEUE_CAP ||
                bytes > MUX_CLIENT_QUEUE_BYTES - c->input_bytes) {
                fail_locked(c, "mux receive queue overflow; reattach to resynchronize");
            } else {
                size_t tail = (c->input_head + c->input_count) % MUX_CLIENT_QUEUE_CAP;
                c->input[tail] = frame;
                c->input_bytes += bytes;
                notify = c->input_count++ == 0;
                frame.payload = NULL;
            }
        }
        bool failed = c->failure != NULL;
        SDL_UnlockMutex(c->lock);
        free(frame.payload);
        if (failed)
            break;
        if (notify && c->on_event)
            c->on_event(c->userdata);
    }

    SDL_LockMutex(c->lock);
    fail_locked(c, "mux connection closed or receive failed");
    c->reader_done = true;
    bool notify = !c->closing;
    SDL_UnlockMutex(c->lock);
    if (notify && c->on_event)
        c->on_event(c->userdata);
    return 0;
}

static int SDLCALL writer_main(void *userdata)
{
    MuxClient *c = userdata;
    SDL_LockMutex(c->lock);
    for (;;) {
        while (!c->failure && !c->closing && !c->output_count)
            SDL_WaitCondition(c->changed, c->lock);
        if (c->failure)
            break;
        if (!c->output_count) {
            SDL_UnlockMutex(c->lock);
            mux_ipc_send_timeout(c->conn, MUX_MSG_DETACH, NULL, 0, MUX_CLIENT_DETACH_MS);
            SDL_LockMutex(c->lock);
            break;
        }

        /* The head remains reserved and charged while the write is in flight. */
        MuxOutgoing *frame = &c->output[c->output_head];
        const void *payload = frame->allocation ? frame->data.heap : frame->data.small;
        SDL_UnlockMutex(c->lock);
        bool sent = mux_ipc_send(c->conn, frame->type, payload, frame->length);
        SDL_LockMutex(c->lock);
        if (frame->allocation)
            free(frame->data.heap);
        c->output_bytes -= MUX_FRAME_HEADER_BYTES +
                           (frame->allocation ? frame->allocation : frame->length);
        c->output_head = (c->output_head + 1) % MUX_CLIENT_QUEUE_CAP;
        --c->output_count;
        if (!sent)
            fail_locked(c, "mux send failed; reattach to resynchronize");
    }
    c->writer_done = true;
    SDL_BroadcastCondition(c->changed);
    SDL_UnlockMutex(c->lock);
    return 0;
}

static void destroy_client(MuxClient *c)
{
    mux_ipc_conn_shutdown(c->conn);
    if (c->writer)
        SDL_WaitThread(c->writer, NULL);
    if (c->reader)
        SDL_WaitThread(c->reader, NULL);
    mux_ipc_conn_close(c->conn);
    while (c->input_count) {
        free(c->input[c->input_head].payload);
        c->input_head = (c->input_head + 1) % MUX_CLIENT_QUEUE_CAP;
        --c->input_count;
    }
    while (c->output_count) {
        MuxOutgoing *frame = &c->output[c->output_head];
        if (frame->allocation)
            free(frame->data.heap);
        c->output_head = (c->output_head + 1) % MUX_CLIENT_QUEUE_CAP;
        --c->output_count;
    }
    if (c->changed)
        SDL_DestroyCondition(c->changed);
    if (c->lock)
        SDL_DestroyMutex(c->lock);
    free(c);
}

MuxClient *mux_client_connect(const char *session_name, uint16_t cols, uint16_t rows,
                              MuxClientCallback on_event, void *userdata,
                              char *error, size_t error_cap)
{
    const char *name = client_session_name(session_name);
    const char *problem = "cannot connect to";
    if (error && error_cap)
        error[0] = '\0';
    MuxConn *conn = mux_ipc_connect(name, MUX_IPC_FRAME_TIMEOUT_MS);
    if (!conn)
        goto failed;

    MuxClient *c = calloc(1, sizeof *c);
    if (!c) {
        problem = "cannot allocate client for";
        mux_ipc_conn_close(conn);
        goto failed;
    }
    c->conn = conn;
    c->on_event = on_event;
    c->userdata = userdata;
    c->lock = SDL_CreateMutex();
    c->changed = SDL_CreateCondition();
    if (!c->lock || !c->changed) {
        problem = "cannot initialize client for";
        goto destroy;
    }

    uint8_t hello[8];
    mux_put_u32(hello, MUX_PROTO_VERSION);
    mux_put_u16(hello + 4, cols ? cols : 80);
    mux_put_u16(hello + 6, rows ? rows : 24);
    if (!mux_ipc_send(conn, MUX_MSG_HELLO, hello, sizeof hello)) {
        problem = "cannot send HELLO to";
        goto destroy;
    }

    c->writer = SDL_CreateThread(writer_main, "termica-mux-tx", c);
    if (c->writer)
        c->reader = SDL_CreateThread(reader_main, "termica-mux-rx", c);
    if (!c->reader) {
        problem = "cannot start client workers for";
        SDL_LockMutex(c->lock);
        c->closing = true;
        fail_locked(c, problem);
        SDL_UnlockMutex(c->lock);
        goto destroy;
    }
    return c;

destroy:
    destroy_client(c);
failed:
    if (error && error_cap)
        snprintf(error, error_cap, "%s mux session '%s'", problem, name);
    return NULL;
}

void mux_client_detach(MuxClient *c)
{
    if (!c)
        return;
    uint64_t deadline = SDL_GetTicks() + MUX_CLIENT_DETACH_MS;
    SDL_LockMutex(c->lock);
    c->closing = true;
    SDL_BroadcastCondition(c->changed);
    while (!c->writer_done && !c->failure) {
        uint64_t now = SDL_GetTicks();
        if (now >= deadline)
            break;
        if (!SDL_WaitConditionTimeout(c->changed, c->lock, (int32_t)(deadline - now)))
            break;
    }
    SDL_UnlockMutex(c->lock);
    destroy_client(c);
}

bool mux_client_poll(MuxClient *c, MuxEvent *out)
{
    if (!c || !out)
        return false;
    SDL_LockMutex(c->lock);
    if (c->input_count) {
        *out = c->input[c->input_head];
        c->input_bytes -= MUX_FRAME_HEADER_BYTES + out->length;
        c->input_head = (c->input_head + 1) % MUX_CLIENT_QUEUE_CAP;
        --c->input_count;
        SDL_UnlockMutex(c->lock);
        return true;
    }
    const char *reason = NULL;
    if (c->reader_done && !c->closing && !c->disconnect_reported) {
        c->disconnect_reported = true;
        reason = c->failure;
    }
    SDL_UnlockMutex(c->lock);
    if (!reason)
        return false;

    *out = (MuxEvent){.type = MUX_EVENT_DISCONNECTED};
    size_t length = strlen(reason);
    out->payload = malloc(length + 1);
    if (out->payload) {
        memcpy(out->payload, reason, length + 1);
        out->length = (uint32_t)length;
    }
    return true;
}

void mux_event_free(MuxEvent *event)
{
    if (event) {
        free(event->payload);
        *event = (MuxEvent){0};
    }
}

bool mux_client_connected(MuxClient *c)
{
    if (!c)
        return false;
    SDL_LockMutex(c->lock);
    bool connected = !c->closing && !c->failure;
    SDL_UnlockMutex(c->lock);
    return connected;
}

/* A buffer may transfer ownership; otherwise copy the two pieces in order. */
static bool enqueue(MuxClient *c, uint32_t type, const void *prefix, size_t prefix_len,
                    const void *payload, size_t length, MuxBuf *owned)
{
    if (!c || type == MUX_EVENT_DISCONNECTED || type == MUX_MSG_HELLO || type == MUX_MSG_DETACH ||
        prefix_len > MUX_MAX_MSG_BYTES || length > MUX_MAX_MSG_BYTES - prefix_len ||
        (length && !payload))
        return false;

    const size_t total = prefix_len + length;
    const size_t allocation = owned ? owned->cap : total > MUX_CLIENT_INLINE_BYTES ? total : 0;
    const size_t bytes = MUX_FRAME_HEADER_BYTES + (allocation ? allocation : total);
    SDL_LockMutex(c->lock);
    if (c->closing || c->failure) {
        SDL_UnlockMutex(c->lock);
        return false;
    }
    if (c->output_count == MUX_CLIENT_QUEUE_CAP || bytes > MUX_CLIENT_QUEUE_BYTES - c->output_bytes) {
        fail_locked(c, "mux send queue overflow; reattach to resynchronize");
        SDL_UnlockMutex(c->lock);
        return false;
    }

    size_t tail = (c->output_head + c->output_count) % MUX_CLIENT_QUEUE_CAP;
    MuxOutgoing *frame = &c->output[tail];
    frame->type = type;
    frame->length = (uint32_t)total;
    frame->allocation = allocation;
    if (owned && allocation) {
        frame->data.heap = owned->data;
        *owned = (MuxBuf){0};
    } else {
        uint8_t *dst = frame->data.small;
        if (allocation) {
            dst = malloc(allocation);
            if (!dst) {
                fail_locked(c, "cannot allocate mux send payload; reattach to resynchronize");
                SDL_UnlockMutex(c->lock);
                return false;
            }
            frame->data.heap = dst;
        }
        if (prefix_len)
            memcpy(dst, prefix, prefix_len);
        if (length)
            memcpy(dst + prefix_len, payload, length);
    }
    c->output_bytes += bytes;
    if (c->output_count++ == 0)
        SDL_SignalCondition(c->changed);
    SDL_UnlockMutex(c->lock);
    return true;
}

bool mux_client_send(MuxClient *c, uint32_t type, const void *payload, size_t length)
{
    return enqueue(c, type, NULL, 0, payload, length, NULL);
}

bool mux_client_send_input(MuxClient *c, uint32_t pane_id, const void *data, size_t len)
{
    if (!len)
        return false;
    uint8_t prefix[4];
    mux_put_u32(prefix, pane_id);
    return enqueue(c, MUX_MSG_INPUT, prefix, sizeof prefix, data, len, NULL);
}

bool mux_client_send_resize(MuxClient *c, uint32_t pane_id, uint16_t cols, uint16_t rows)
{
    if (!cols || !rows)
        return false;
    uint8_t payload[8];
    mux_put_u32(payload, pane_id);
    mux_put_u16(payload + 4, cols);
    mux_put_u16(payload + 6, rows);
    return mux_client_send(c, MUX_MSG_RESIZE, payload, sizeof payload);
}

static bool send_buf(MuxClient *c, uint32_t type, MuxBuf *buf)
{
    bool queued = !buf->oom && enqueue(c, type, NULL, 0, buf->data, buf->len, buf);
    mux_buf_free(buf);
    return queued;
}

/* A wire string must fit the daemon's destination, including its terminator. */
static void write_string(MuxBuf *buf, const char *value, size_t capacity)
{
    if (buf->oom)
        return;
    size_t length = 0;
    if (value) {
        const char *end = memchr(value, '\0', capacity);
        if (!end) {
            buf->oom = true;
            return;
        }
        length = (size_t)(end - value);
    }
    mux_buf_u16(buf, (uint16_t)length);
    mux_buf_bytes(buf, value, length);
}

static void write_spawn(MuxBuf *buf, const MuxSpawn *spawn)
{
    if (!spawn)
        return;
    if (spawn->argc < 0 || spawn->argc > SETTINGS_MAX_ARGS ||
        spawn->env_count < 0 || spawn->env_count > SETTINGS_MAX_ENV ||
        (spawn->argc && (!spawn->argv || !spawn->argv[0] || !spawn->argv[0][0])) ||
        (spawn->env_count && !spawn->env)) {
        buf->oom = true;
        return;
    }
    mux_buf_u16(buf, (uint16_t)spawn->argc);
    for (int i = 0; i < spawn->argc && !buf->oom; ++i)
        write_string(buf, spawn->argv[i], SETTINGS_ARG_MAX);
    mux_buf_u16(buf, (uint16_t)spawn->env_count);
    for (int i = 0; i < spawn->env_count && !buf->oom; ++i) {
        const char *key = spawn->env[i].key;
        write_string(buf, key, SETTINGS_ENV_KEY_MAX);
        if (buf->oom || !key || !key[0] || strchr(key, '=')) {
            buf->oom = true;
            break;
        }
        write_string(buf, spawn->env[i].value, SETTINGS_ENV_VAL_MAX);
    }
}

bool mux_client_send_split_with(MuxClient *c, uint32_t target_pane_id, SplitDir dir,
                                float ratio, uint16_t cols, uint16_t rows, const char *cwd,
                                const MuxSpawn *spawn)
{
    if (!c || !cols || !rows || (dir != SPLIT_LEFT_RIGHT && dir != SPLIT_TOP_BOTTOM) ||
        !(ratio >= LAYOUT_MIN_RATIO && ratio <= LAYOUT_MAX_RATIO))
        return false;
    MuxBuf buf = {0};
    mux_buf_u32(&buf, target_pane_id);
    mux_buf_u8(&buf, (uint8_t)dir);
    mux_buf_u32(&buf, (uint32_t)(ratio * 1000.0f + 0.5f));
    mux_buf_u16(&buf, cols);
    mux_buf_u16(&buf, rows);
    write_string(&buf, cwd, MUX_SPAWN_CWD_CAP);
    write_spawn(&buf, spawn);
    return send_buf(c, MUX_MSG_SPLIT_PANE, &buf);
}

bool mux_client_send_split(MuxClient *c, uint32_t target_pane_id, SplitDir dir,
                           float ratio, uint16_t cols, uint16_t rows, const char *cwd)
{
    return mux_client_send_split_with(c, target_pane_id, dir, ratio, cols, rows, cwd, NULL);
}

bool mux_client_send_new_tab_with(MuxClient *c, uint32_t workspace_id,
                                  uint16_t cols, uint16_t rows, const char *cwd,
                                  const MuxSpawn *spawn)
{
    if (!c || !cols || !rows)
        return false;
    MuxBuf buf = {0};
    mux_buf_u32(&buf, workspace_id);
    mux_buf_u16(&buf, cols);
    mux_buf_u16(&buf, rows);
    write_string(&buf, cwd, MUX_SPAWN_CWD_CAP);
    write_spawn(&buf, spawn);
    if (spawn && (spawn->request_id || spawn->background)) {
        mux_buf_u32(&buf, spawn->request_id);
        mux_buf_u8(&buf, !spawn->background);
    }
    return send_buf(c, MUX_MSG_NEW_TAB, &buf);
}

bool mux_client_send_new_tab(MuxClient *c, uint32_t workspace_id,
                             uint16_t cols, uint16_t rows, const char *cwd)
{
    return mux_client_send_new_tab_with(c, workspace_id, cols, rows, cwd, NULL);
}

bool mux_client_send_new_workspace_with(MuxClient *c, const char *name,
                                        uint16_t cols, uint16_t rows, const char *cwd,
                                        const MuxSpawn *spawn)
{
    if (!c || !cols || !rows)
        return false;
    MuxBuf buf = {0};
    write_string(&buf, name, sizeof ((Workspace *)0)->name);
    mux_buf_u16(&buf, cols);
    mux_buf_u16(&buf, rows);
    write_string(&buf, cwd, MUX_SPAWN_CWD_CAP);
    write_spawn(&buf, spawn);
    return send_buf(c, MUX_MSG_NEW_WORKSPACE, &buf);
}

bool mux_client_send_new_workspace(MuxClient *c, const char *name,
                                   uint16_t cols, uint16_t rows, const char *cwd)
{
    return mux_client_send_new_workspace_with(c, name, cols, rows, cwd, NULL);
}

bool mux_client_send_close_pane(MuxClient *c, uint32_t pane_id)
{
    uint8_t payload[4];
    mux_put_u32(payload, pane_id);
    return mux_client_send(c, MUX_MSG_CLOSE_PANE, payload, sizeof payload);
}

bool mux_client_send_layout_sync(MuxClient *c, const Layout *layout)
{
    if (!c || !layout)
        return false;
    MuxBuf buf = {0};
    mux_buf_u32(&buf, (uint32_t)layout->active_workspace);
    mux_buf_u32(&buf, (uint32_t)layout->workspace_count);
    for (int wi = 0; wi < layout->workspace_count && !buf.oom; ++wi) {
        const Workspace *ws = layout->workspaces[wi];
        mux_buf_u32(&buf, ws->id);
        mux_buf_u32(&buf, (uint32_t)ws->active_tab);
        mux_buf_u32(&buf, (uint32_t)ws->tab_count);
        for (int ti = 0; ti < ws->tab_count && !buf.oom; ++ti) {
            const Tab *tab = ws->tabs[ti];
            /* v3: the whole tab; 0 asks the daemon for a new tab. */
            mux_buf_u32(&buf, tab->unsynced ? 0u : tab->id);
            mux_buf_str(&buf, tab->title);
            mux_buf_u8(&buf, tab->color);
            mux_buf_u8(&buf, tab->pinned ? 1 : 0);
            mux_buf_str(&buf, tab->icon);
            mux_buf_u32(&buf, tab->active_pane_id);
            mux_buf_u32(&buf, tab->zoomed_pane_id);
            if (!mux_server_write_tree(&buf, tab->root))
                buf.oom = true;
        }
    }
    return send_buf(c, MUX_MSG_LAYOUT_SYNC, &buf);
}

bool mux_client_send_kill_server(MuxClient *c)
{
    return mux_client_send(c, MUX_MSG_KILL_SERVER, NULL, 0);
}

static bool print_session_details(const char *name)
{
    MuxConn *conn = mux_ipc_connect(name, 300);
    if (!conn)
        return false;
    MuxEvent reply = {0};
    bool ok = mux_ipc_send_timeout(conn, MUX_MSG_LIST_REQ, NULL, 0, 300) &&
              mux_ipc_recv(conn, &reply.type, &reply.payload, &reply.length, 500) == 1 &&
              reply.type == MUX_MSG_LIST_RESP;
    mux_ipc_conn_close(conn);
    if (ok) {
        MuxReader r = {.data = reply.payload, .len = reply.length};
        char session[MUX_IPC_NAME_CAP];
        uint32_t ws, tabs, panes, clients;
        ok = mux_read_str(&r, session, sizeof session) && mux_read_u32(&r, &ws) &&
             mux_read_u32(&r, &tabs) && mux_read_u32(&r, &panes) &&
             mux_read_u32(&r, &clients) && r.pos == r.len;
        if (ok)
            printf("%-16s  workspaces=%" PRIu32 "  tabs=%" PRIu32
                   "  panes=%" PRIu32 "  clients=%" PRIu32 "\n",
                   session, ws, tabs, panes, clients);
    }
    mux_event_free(&reply);
    return ok;
}

int mux_cli_list(void)
{
    char names[MUX_CLI_LIST_CAP][MUX_IPC_NAME_CAP];
    int count = mux_ipc_list_sessions(names, MUX_CLI_LIST_CAP);
    if (count < 0) {
        fprintf(stderr, "cannot enumerate mux sessions\n");
        return 1;
    }
    if (!count)
        puts("no active mux sessions");
    for (int i = 0; i < count; ++i)
        if (!print_session_details(names[i]))
            printf("%-16s  (details unavailable)\n", names[i]);
    return 0;
}

int mux_cli_kill(const char *session_name)
{
    const char *name = client_session_name(session_name);
    MuxConn *conn = mux_ipc_connect(name, 500);
    if (!conn) {
        fprintf(stderr, "cannot connect to mux session '%s'\n", name);
        return 1;
    }
    if (!mux_ipc_send_timeout(conn, MUX_MSG_KILL_SERVER, NULL, 0, 500)) {
        mux_ipc_conn_close(conn);
        fprintf(stderr, "cannot send kill to mux session '%s'\n", name);
        return 1;
    }
    uint64_t deadline = SDL_GetTicks() + MUX_IPC_FRAME_TIMEOUT_MS;
    mux_ipc_recv(conn, NULL, NULL, NULL, MUX_IPC_FRAME_TIMEOUT_MS);
    mux_ipc_conn_close(conn);
    do {
        if (!mux_ipc_is_listening(name)) {
            printf("killed mux session '%s'\n", name);
            return 0;
        }
        if (SDL_GetTicks() >= deadline)
            break;
        SDL_Delay(20);
    } while (true);
    fprintf(stderr, "sent kill but mux session '%s' is still listening\n", name);
    return 1;
}
