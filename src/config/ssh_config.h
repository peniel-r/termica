/*
 * termica - read the hosts in ~/.ssh/config (IP-304).
 *
 * Only what the host browser shows: each concrete `Host` alias (patterns
 * with *, ? or ! are skipped) with its HostName, User and Port. `Include`
 * is followed (relative to ~/.ssh, `*` in the file name, four levels);
 * `Match` blocks are skipped. termica never writes the file and runs the
 * real ssh, which applies the full configuration.
 *
 * Strict C23.
 */
#ifndef TERMICA_SSH_CONFIG_H
#define TERMICA_SSH_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#define SSH_HOSTS_MAX     128
#define SSH_HOST_NAME_MAX 128

typedef struct SshHost {
    char alias[SSH_HOST_NAME_MAX];
    char hostname[SSH_HOST_NAME_MAX];
    char user[64];
    int  port;                 /* 0: not set */
} SshHost;

typedef struct SshHosts {
    SshHost hosts[SSH_HOSTS_MAX];
    int     count;
} SshHosts;

/* Adds the hosts in `text` to `out`. `include` (may be NULL) is called for
 * each Include argument, with `ctx`. */
typedef void (*SshIncludeFn)(const char *arg, SshHosts *out, int depth, void *ctx);
void ssh_config_parse(const char *text, size_t length, SshHosts *out,
                      SshIncludeFn include, int depth, void *ctx);

/* Reads ~/.ssh/config (or `path` when non-NULL) and its includes. */
void ssh_config_load(const char *path, SshHosts *out);

/* A host or alias safe to hand to ssh as one argument: no leading '-',
 * no whitespace, quotes or control characters. */
bool ssh_host_valid(const char *host);

int ssh_config_selftest(void);

#endif /* TERMICA_SSH_CONFIG_H */
