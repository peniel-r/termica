/*
 * termica - command palette overlay (IP-103).
 *
 * Builds the entry list from the app (actions, Lua commands, themes,
 * shells, tabs, workspaces, recent folders), handles keys and text while
 * open, draws the overlay and runs the chosen entry. The matching itself
 * lives in ui/palette.c.
 *
 * Strict C23.
 */
#ifndef TERMICA_PALETTE_UI_H
#define TERMICA_PALETTE_UI_H

#include "app.h"

void palette_ui_open(App *app, const char *query);
void palette_ui_close(App *app);
/* IP-202: ask for a line of text instead of a command; Enter hands it to
 * tab_ui_prompt_done. */
void palette_ui_prompt(App *app, const char *hint);

/* Keys while the palette is open; true when consumed (always while open). */
bool palette_ui_key(App *app, const SDL_KeyboardEvent *event);
void palette_ui_text(App *app, const char *text);

/* A mouse press: picks a row or closes the palette when outside it.
 * Returns true when the press was consumed. */
bool palette_ui_mouse_down(App *app, float x, float y);

void palette_ui_draw(App *app);

/* Remember a folder the shell reported (OSC 7), newest first. */
void palette_ui_note_directory(App *app, const char *path);

/* Full path of an executable on PATH; false when not found. */
bool palette_ui_find_executable(const char *name, char *out, size_t cap);

#endif /* TERMICA_PALETTE_UI_H */
