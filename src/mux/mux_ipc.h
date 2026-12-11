#ifndef TERMICA_MUX_IPC_H
#define TERMICA_MUX_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MUX_IPC_NAME_CAP 64u
#define MUX_IPC_ENDPOINT_CAP 256u
#define MUX_IPC_FRAME_TIMEOUT_MS 2000

typedef struct MuxListener MuxListener;
typedef struct MuxConn MuxConn;

/* Names are 1–63 ASCII letters, digits, '_' or '-', and case-insensitive.
 * The endpoint is local and scoped to the current account, not the environment. */
bool mux_ipc_endpoint(const char *session_name, char *out, size_t capacity);

/* At most one accept loop per listener. Timeouts are in milliseconds: zero
 * polls, negative waits until a client arrives or the listener is shut down. */
MuxListener *mux_ipc_listen(const char *session_name);
MuxConn *mux_ipc_accept(MuxListener *listener, int timeout_ms);
void mux_ipc_listener_shutdown(MuxListener *listener);
void mux_ipc_listener_close(MuxListener *listener);

/* Connect within a nonnegative deadline (zero makes one nonblocking attempt). */
MuxConn *mux_ipc_connect(const char *session_name, int timeout_ms);

/* Non-invasive discovery hints; successful connect authenticates the peer. */
bool mux_ipc_is_listening(const char *session_name);
int mux_ipc_list_sessions(char names[][MUX_IPC_NAME_CAP], int max_names);

/* Shutdown is idempotent and wakes active calls. Shut down, then join all
 * threads that can use the object, then close it. Close does not join and
 * must not race any call, including shutdown. This also applies to listeners. */
void mux_ipc_conn_shutdown(MuxConn *conn);
void mux_ipc_conn_close(MuxConn *conn);

/* One reader and any number of writers may operate concurrently. Writers
 * are serialized; the timeout includes waiting for the current writer.
 * The default send deadline is MUX_IPC_FRAME_TIMEOUT_MS. The explicit
 * timeout must be nonnegative. A transfer failure shuts down the connection.
 * Success means the OS accepted the whole frame, not that the peer read it. */
bool mux_ipc_send(MuxConn *conn, uint32_t type, const void *payload, uint32_t length);
bool mux_ipc_send_timeout(MuxConn *conn, uint32_t type, const void *payload,
                          uint32_t length, int timeout_ms);

/* 1: complete frame; *out_payload is an exact-length binary allocation owned
 * by the caller (free it), or NULL for a zero-length payload. Any output may
 * be NULL to discard it. 0: timed out without consuming any bytes.
 * -1: closed, cancelled, malformed, or timed out after starting a frame;
 * the connection cannot be reused. A nonnegative timeout covers the whole
 * frame; a negative timeout waits for the first byte, then applies the
 * default frame deadline. A zero-timeout poll must finish without waiting. */
int mux_ipc_recv(MuxConn *conn, uint32_t *out_type, void **out_payload,
                 uint32_t *out_length, int timeout_ms);

#endif
