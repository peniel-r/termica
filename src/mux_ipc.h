/*
 * termica - cross-platform local IPC transport for the multiplexer daemon.
 *
 * Windows: Named pipes (\\.\pipe\termica-mux-<user>-<session>) with
 *          FILE_FLAG_OVERLAPPED for non-blocking/timed accept and concurrent
 *          full-duplex reads and writes.
 * POSIX:   Unix domain sockets ($XDG_RUNTIME_DIR or /tmp) with 0600 mode.
 *
 * Strict C99.
 */

#ifndef TERMICA_MUX_IPC_H
#define TERMICA_MUX_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct MuxListener MuxListener;
typedef struct MuxConn MuxConn;

/* Compute the platform endpoint path/name for `session_name`. */
bool mux_ipc_endpoint(const char *session_name, char *out, size_t capacity);

/* Bind and listen on `session_name`. Returns NULL if already bound or error. */
MuxListener *mux_ipc_listen(const char *session_name);
void mux_ipc_listener_close(MuxListener *listener);

/* Wait up to `timeout_ms` (0 = poll, <0 = infinite) for a client connection.
 * Returns NULL on timeout or error. */
MuxConn *mux_ipc_accept(MuxListener *listener, int timeout_ms);

/* Connect to a listening `session_name` within `timeout_ms`. */
MuxConn *mux_ipc_connect(const char *session_name, int timeout_ms);
/* Cancel pending blocking reads/writes so a reader thread exits promptly
 * before the caller joins the thread and calls mux_ipc_conn_close(). */
void mux_ipc_conn_shutdown(MuxConn *conn);
void mux_ipc_conn_close(MuxConn *conn);

/* True when a server is currently accepting connections for `session_name`. */
bool mux_ipc_is_listening(const char *session_name);

/* Send one framed message [u32 type][u32 length][payload]. Thread-safe against
 * concurrent mux_ipc_recv calls and serialized across writers. */
bool mux_ipc_send(MuxConn *conn, uint32_t type, const void *payload,
                  uint32_t length);

/* Receive one framed message within `timeout_ms` (<0 = block until closed).
 * Returns 1 on message (`*out_payload` caller-freed with free() when
 * `*out_length > 0`), 0 on timeout, -1 on EOF/error. */
int mux_ipc_recv(MuxConn *conn, uint32_t *out_type, void **out_payload,
                 uint32_t *out_length, int timeout_ms);

/* Enumerate active session names for the current user. Returns count found. */
int mux_ipc_list_sessions(char names[][64], int max_names);

/* Spawn the detached `--mux-server <session_name>` process and wait until its
 * IPC endpoint accepts connections. */
bool mux_ipc_spawn_server(const char *session_name, char *error,
                          size_t error_cap);

#endif /* TERMICA_MUX_IPC_H */
