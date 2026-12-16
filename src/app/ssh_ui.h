/*
 * termica - the SSH host browser (IP-304).
 *
 * `ssh_hosts` opens the palette on the hosts in ~/.ssh/config
 * (TERMICA_SSH_CONFIG names another file). Enter opens a tab running
 * `ssh <host>`; Ctrl+Enter opens a window attached to the host's
 * `default` mux session (`termica mux attach --ssh <host>`).
 *
 * Strict C23.
 */
#ifndef TERMICA_SSH_UI_H
#define TERMICA_SSH_UI_H

#include <stdbool.h>

typedef struct App App;
typedef struct JsonBuf JsonBuf;

void ssh_ui_open(App *app);
void ssh_ui_pick(App *app, const char *key, bool attach);
void ssh_ui_state_json(App *app, JsonBuf *out);

#endif /* TERMICA_SSH_UI_H */
