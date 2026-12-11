#ifndef TERMICA_MUX_CLIENT_H
#define TERMICA_MUX_CLIENT_H

#include "layout.h"
#include "mux_proto.h"
#include "pty.h"

#define MUX_EVENT_DISCONNECTED 0u

typedef struct MuxClient MuxClient;
typedef void (*MuxClientCallback)(void *userdata);

typedef struct MuxEvent {
    uint32_t type;
    void *payload;
    uint32_t length;
} MuxEvent;

typedef struct MuxSpawn {
    const char *const *argv;
    int argc;
    const PtyEnvEntry *env;
    int env_count;
    uint32_t request_id; /* NEW_TAB only; zero skips acknowledgment. */
    bool background;     /* NEW_TAB only; do not activate the new tab. */
} MuxSpawn;

/* Open a named transport and send HELLO; WELCOME or ERROR arrives via poll.
 * A callback is an optional, coalesced wakeup from the reader worker and
 * may run before connect returns. It must not call back into the client or
 * block on its owning thread. */
MuxClient *mux_client_connect(const char *session_name, uint16_t cols, uint16_t rows,
                              MuxClientCallback on_event, void *userdata,
                              char *error, size_t error_cap);

/* Stop accepting sends, give the writer a bounded chance to drain and send
 * DETACH, then cancel I/O, join both workers, and free. The owning thread
 * must ensure that no other API calls are in progress or can start. */
void mux_client_detach(MuxClient *client);

/* Drain in FIFO order, even after connected() becomes false. On failure the
 * last event is MUX_EVENT_DISCONNECTED with an optional NUL-terminated local
 * diagnostic (length excludes NUL). Free each event independently of client. */
bool mux_client_poll(MuxClient *client, MuxEvent *out);
void mux_event_free(MuxEvent *event);
bool mux_client_connected(MuxClient *client);

/* Copies payload before returning. True means queued, not acknowledged.
 * Queue overflow disconnects explicitly instead of skipping a frame. */
bool mux_client_send(MuxClient *client, uint32_t type, const void *payload, size_t length);
bool mux_client_send_input(MuxClient *client, uint32_t pane_id, const void *data, size_t len);
bool mux_client_send_resize(MuxClient *client, uint32_t pane_id, uint16_t cols, uint16_t rows);
bool mux_client_send_split(MuxClient *client, uint32_t target_pane_id, SplitDir dir,
                           float ratio, uint16_t cols, uint16_t rows, const char *cwd);
bool mux_client_send_new_tab(MuxClient *client, uint32_t workspace_id,
                             uint16_t cols, uint16_t rows, const char *cwd);
bool mux_client_send_new_workspace(MuxClient *client, const char *name,
                                   uint16_t cols, uint16_t rows, const char *cwd);
bool mux_client_send_split_with(MuxClient *client, uint32_t target_pane_id, SplitDir dir,
                                float ratio, uint16_t cols, uint16_t rows, const char *cwd,
                                const MuxSpawn *spawn);
bool mux_client_send_new_tab_with(MuxClient *client, uint32_t workspace_id,
                                  uint16_t cols, uint16_t rows, const char *cwd,
                                  const MuxSpawn *spawn);
bool mux_client_send_new_workspace_with(MuxClient *client, const char *name,
                                        uint16_t cols, uint16_t rows, const char *cwd,
                                        const MuxSpawn *spawn);
bool mux_client_send_close_pane(MuxClient *client, uint32_t pane_id);
bool mux_client_send_layout_sync(MuxClient *client, const Layout *layout);
bool mux_client_send_kill_server(MuxClient *client);

int mux_cli_list(void);
int mux_cli_kill(const char *session_name);

#endif
