/*
 * termica - managed background Copilot usage poller subprocess.
 *
 * When `config.terminal.copilot_host` is non-empty, Termica spawns the bundled
 * `integrations/copilot/ghe-usage-poll.ps1` (Windows) or `.sh` (POSIX) hidden
 * in the background and terminates it automatically on exit or config reload.
 *
 * Strict C23.
 */
#ifndef TERMICA_COPILOT_POLL_H
#define TERMICA_COPILOT_POLL_H

#include <stdbool.h>

typedef struct CopilotPoll CopilotPoll;

/* Validate a GHE/GitHub hostname ([A-Za-z0-9.-], 1..253 chars). */
bool copilot_poll_valid_host(const char *host);

/* Start the hidden background poller for `host` every `interval_seconds`
 * (clamped to 30..86400). Returns NULL if host is invalid or script/shell
 * cannot be launched. */
[[nodiscard]] CopilotPoll *copilot_poll_start(const char *host,
                                              int interval_seconds);

/* Stop and reap the background poller cleanly. Safe on NULL. */
void copilot_poll_stop(CopilotPoll *poll);

/* Return the host and interval this poller was started with. */
const char *copilot_poll_host(const CopilotPoll *poll);
int copilot_poll_interval(const CopilotPoll *poll);

#endif /* TERMICA_COPILOT_POLL_H */
