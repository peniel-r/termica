/*
 * termica - copy mode and hints overlays (IP-105).
 *
 * Copy mode (Ctrl+Shift+X): a keyboard cursor over the active pane's
 * screen, scrollback included, with vi motions and character, line and
 * block selection. Hints (Ctrl+Shift+Space): labels over URLs, paths, git
 * hashes, UUIDs and IP addresses on screen; typing a label copies it,
 * typing it in capitals opens it.
 *
 * Strict C23.
 */
#ifndef TERMICA_COPY_MODE_H
#define TERMICA_COPY_MODE_H

#include "app.h"
#include "keys.h"

void copy_mode_toggle(App *app);
void copy_mode_exit(App *app);
/* Keys and text while copy mode is active; true when consumed. */
bool copy_mode_key(App *app, const SDL_KeyboardEvent *event, KeyAction action);
bool copy_mode_text(App *app, const char *text);
void copy_mode_draw(App *app);

void hints_toggle(App *app);
void hints_close(App *app);
bool hints_key(App *app, const SDL_KeyboardEvent *event, KeyAction action);
bool hints_text(App *app, const char *text);
void hints_draw(App *app);

#endif /* TERMICA_COPY_MODE_H */
