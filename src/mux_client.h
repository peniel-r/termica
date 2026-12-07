/*
 * termica - client-side multiplexer connection and CLI subcommands.
 *
 * Strict C99.
 */

#ifndef TERMICA_MUX_CLIENT_H
#define TERMICA_MUX_CLIENT_H

#include "layout.h"
#include "mux_proto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct MuxClient MuxClient;

typedef void (*MuxClientCallback)(void *userdata);

typedef struct MuxEvent {
    uint32_t type;
    void    *payload;
    uint32_t length;
} MuxEvent;

typedef struct MuxSnapshotPane {
    uint32_t id;
    uint16_t cols;
    uint16_t rows;
    bool     exited;
    char     cwd[4096];
    char     title[128];
} MuxSnapshotPane;

typedef struct MuxSnapshotTab {
    char     title[128];
    uint32_t active_pane_id;
    uint32_t zoomed_pane_id;
    char     tree[2048];
} MuxSnapshotTab;

typedef struct MuxSnapshotWorkspace {
    char           name[64];
    uint32_t       active_tab;
    uint32_t       tab_count;
    MuxSnapshotTab tabs[LAYOUT_MAX_TABS];
} MuxSnapshotWorkspace;

typedef struct MuxStateSnapshot {
    uint32_t             active_workspace;
    uint32_t             workspace_count;
    MuxSnapshotWorkspace workspaces[LAYOUT_MAX_WORKSPACES];
    uint32_t             pane_count;
    MuxSnapshotPane      panes[LAYOUT_MAX_PANES];
} MuxStateSnapshot;

/* Connect to `session_name` (spawning a detached daemon first if `auto_spawn`
 * is true and no server is listening), send HELLO, and start the reader thread. */
MuxClient *mux_client_connect(const char *session_name, bool auto_spawn,
                              uint16_t cols, uint16_t rows,
                              MuxClientCallback on_event, void *userdata,
                              char *error, size_t error_cap);

/* Detach cleanly from the server (leaving daemon & PTYs running) and free. */
void mux_client_detach(MuxClient *client);

/* Pop the next incoming server message (caller frees `out->payload`). */
bool mux_client_poll(MuxClient *client, MuxEvent *out);
bool mux_client_connected(MuxClient *client);

bool mux_client_send_input(MuxClient *client, uint32_t pane_id,
                           const void *data, size_t len);
bool mux_client_send_resize(MuxClient *client, uint32_t pane_id,
                            uint16_t cols, uint16_t rows);
bool mux_client_send_split(MuxClient *client, uint32_t target_pane_id,
                           SplitDir dir, float ratio,
                           uint16_t cols, uint16_t rows, const char *cwd);
bool mux_client_send_new_tab(MuxClient *client, uint32_t workspace_idx,
                             uint16_t cols, uint16_t rows, const char *cwd);
bool mux_client_send_new_workspace(MuxClient *client, const char *name,
                                   uint16_t cols, uint16_t rows,
                                   const char *cwd);
bool mux_client_send_close_pane(MuxClient *client, uint32_t pane_id);
bool mux_client_send_layout_sync(MuxClient *client, const Layout *layout);
bool mux_client_send_kill_server(MuxClient *client);

/* Decode a MUX_MSG_STATE_SNAPSHOT payload into `out` (heap-allocated caller
 * or static pointer; `MuxStateSnapshot` is ~150 KB, so allocate on heap). */
bool mux_client_decode_state(const void *payload, uint32_t length,
                             MuxStateSnapshot *out);

/* CLI subcommands (`termica mux start|ls|kill`). Return process exit code. */
int mux_cli_start(const char *session_name);
int mux_cli_list(void);
int mux_cli_kill(const char *session_name);

#endif /* TERMICA_MUX_CLIENT_H */
