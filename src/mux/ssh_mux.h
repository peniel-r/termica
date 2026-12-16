/*
 * termica - attach to a mux session on another machine over SSH (IP-304).
 *
 *   termica mux attach --ssh HOST [SESSION] [--remote-termica PATH]
 *   termica mux ls --ssh HOST [--remote-termica PATH]
 *
 * attach starts a hidden `termica mux relay` that runs
 *   ssh -T -o BatchMode=yes -o ServerAliveInterval=15 -- HOST \
 *       termica mux proxy SESSION
 * and listens on a local mux pipe (the current user's only), then attaches
 * this window to that pipe as to any local session. `mux proxy` on the far
 * side connects to the session's pipe there and carries mux frames over
 * its stdin and stdout. SSH authenticates both ends; nothing listens on a
 * network port. Windows only for now.
 *
 * Strict C23.
 */
#ifndef TERMICA_SSH_MUX_H
#define TERMICA_SSH_MUX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Starts the relay and writes the local session name to attach to.
 * Returns 0, or an exit code after printing why. */
int ssh_mux_attach_prepare(const char *exe, int argc, char **argv, char *relay, size_t cap);
int ssh_mux_ls(const char *exe, int argc, char **argv);
int ssh_mux_relay_main(int argc, char **argv);
int ssh_mux_proxy_main(const char *session);

/* Pure parts, for tests. */
bool ssh_mux_relay_name(const char *host, const char *session, uint32_t salt, char *out, size_t cap);
/* The remote command line ("termica mux proxy work"); false if `termica`
 * (the remote path) has characters a remote shell would interpret. */
bool ssh_mux_remote_command(const char *termica, const char *verb, const char *session,
                            char *out, size_t cap);
/* Frame header: type and length, little endian. */
void ssh_mux_put_header(uint8_t out[8], uint32_t type, uint32_t length);
void ssh_mux_get_header(const uint8_t in[8], uint32_t *type, uint32_t *length);

int ssh_mux_selftest(void);

#endif /* TERMICA_SSH_MUX_H */
