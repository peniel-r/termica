/*
 * termica - automation hooks over IPC (v0.4 verification).
 *
 * Only active when termica starts with TERMICA_AUTOMATION=1 in its
 * environment; otherwise every automation_* IPC method is refused. Keys and
 * pointer events are delivered through the same handlers as real input, so a
 * test exercises the real paths. Runs on the main thread (IPC jobs do).
 *
 * Methods (params -> result):
 *   automation_keys   { keys: ["ctrl+shift+p", "text:abc", "enter"] }
 *   automation_mouse  { action: "move"|"down"|"up"|"click"|"wheel",
 *                       col, row, button?, mods?: "ctrl", clicks?, delta? }
 *   automation_action { name: "command_palette" }
 *   automation_focus  { focused: true|false|null }   (null = real focus)
 *   automation_feed   { text, pane? }  bytes written to a pane's terminal
 *                     (default the active one) as if its program printed them
 *   automation_screenshot { path }  BMP of the next presented frame
 *   automation_click_notification { index? }  0 = newest
 *   automation_state  {}  -> UI state for assertions
 *
 * Strict C23.
 */
#ifndef TERMICA_AUTOMATION_H
#define TERMICA_AUTOMATION_H

#include <stdbool.h>
#include <stddef.h>

#include "app.h"
#include "json.h"

/* TERMICA_AUTOMATION=1 at start-up. */
bool automation_enabled(void);

/* Run one automation_* method; append its JSON result value to `out`.
 * False with `error` set for an unknown method or bad parameters. */
bool automation_execute(App *app, const char *method, const char *params,
                        size_t params_len, JsonBuf *out, char *error,
                        size_t error_cap);

#endif /* TERMICA_AUTOMATION_H */
