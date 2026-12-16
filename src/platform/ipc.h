/*
 * termica - opt-in local IPC control server, `termica ctl` CLI, and
 * built-in stdio MCP server for agentic LLM harness integrations.
 *
 * Transport:
 *   - Windows: local-only Named Pipe (\\.\pipe\termica-<pid>)
 *   - POSIX:   owner-only Unix domain socket (${XDG_RUNTIME_DIR:-/tmp}/termica-<pid>.sock)
 *
 * All mutations to App/Session state execute on the main UI thread via
 * APP_EVENT_IPC + ipc_pump(); the background listener thread only performs
 * blocking I/O and queues requests.
 *
 * Strict C23.
 */
#ifndef TERMICA_IPC_H
#define TERMICA_IPC_H

#include <stdbool.h>
#include <stddef.h>

typedef struct App App;
typedef struct IpcServer IpcServer;

/* Start the local IPC listener thread. When custom_path is NULL or empty,
 * creates a per-instance pipe/socket and writes its path to the discovery
 * file. Returns NULL on failure. */
[[nodiscard]] IpcServer *ipc_start(const char *custom_path,
                                   char *error, size_t error_cap);

/* Stop the listener thread, close the pipe/socket, and remove our discovery
 * entry. Safe on NULL. */
void ipc_stop(IpcServer *server);

/* Active pipe/socket path, or "" if server is NULL. */
const char *ipc_path(const IpcServer *server);

/* Drain and execute pending IPC requests on the main UI thread. */
void ipc_pump(IpcServer *server, App *app);

/* IP-306: carry out an approved send_text or new_tab from its stored
 * params, against the tab pinned when it was asked. Fills the request's
 * result fields. False (with a reason) when the target has gone. */
struct ApprovalRequest;
bool ipc_replay_approved(App *app, struct ApprovalRequest *request, char *error,
                         size_t error_cap);

/* Discover an active Termica IPC endpoint (TERMICA_IPC_SOCKET env, else the
 * active discovery file). Returns true on success. */
bool ipc_discover_path(char *out, size_t cap);

/* Send one NDJSON request to socket_path and read one NDJSON response.
 * On success returns true and allocates *out_response (caller frees). */
bool ipc_client_call(const char *socket_path, const char *request_json,
                     char **out_response, char *error, size_t error_cap);

/* Entry point for `termica ctl ...` (including `termica ctl mcp`). */
int ipc_cli_main(int argc, char **argv);

/* Headless selftest for JSON, MCP protocol, and IPC transport loopback. */
int ipc_selftest(void);

#endif /* TERMICA_IPC_H */
