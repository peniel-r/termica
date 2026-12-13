/*
 * termica - opening file paths from terminal text (IP-104).
 *
 * Ctrl+click on text that is not a URL: the paths it could mean are found
 * on the main thread (term/pathlink.c), checked for existence on a short
 * background thread, and the first that exists opens in the configured
 * editor, else VS Code when on PATH, else its default app. Network and
 * device paths are refused, and so are programs and scripts without an
 * editor, with a toast saying why.
 *
 * Strict C23.
 */
#ifndef TERMICA_PATHLINK_OPEN_H
#define TERMICA_PATHLINK_OPEN_H

#include "app.h"

/* True when the click names a path (a check is started or a toast shown);
 * false leaves the click to the usual handling. */
bool pathlink_open_at(App *app, Session *s, int cx, int cy);

/* APP_EVENT_PATH_PROBE: data1 is the finished check. */
void pathlink_open_finish(App *app, void *job);

#endif /* TERMICA_PATHLINK_OPEN_H */
