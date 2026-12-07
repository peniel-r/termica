/*
 * termica - persistent headless multiplexer server daemon.
 *
 * Owns Layout, live Session/Pty children, shadow Ghostty terminals (for instant
 * VT snapshot replay on reattach), and a listener accepting multiple clients.
 *
 * Strict C99.
 */

#ifndef TERMICA_MUX_SERVER_H
#define TERMICA_MUX_SERVER_H

#include "settings.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct MuxServer MuxServer;

/* Run the multiplexer daemon in the foreground until all panes exit or a
 * client sends MUX_MSG_KILL_SERVER. Returns 0 on clean exit, 1 on startup error. */
int mux_server_run(const char *session_name, bool restore_saved);

/* Spawn an in-process server thread (used by --selftest). If `settings_opt` is
 * non-NULL, uses it instead of loading user settings; `spawn_initial_pane`
 * decides whether a default pane is created automatically before HELLO. */
MuxServer *mux_server_start_thread(const char *session_name,
                                   const Settings *settings_opt,
                                   bool spawn_initial_pane);
void mux_server_stop_thread(MuxServer *server);

#endif /* TERMICA_MUX_SERVER_H */
