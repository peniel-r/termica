/*
 * termica - drag-and-drop path insertion (IP-004).
 *
 * SDL reports one SDL_EVENT_DROP_FILE per item between DROP_BEGIN and
 * DROP_COMPLETE. The paths are collected, then either inserted into the
 * pane under the drop point, quoted for its shell (see shell_path.h), or,
 * with Ctrl held, opened as a new tab in the dropped folder.
 *
 * Strict C23.
 */

#ifndef TERMICA_DROP_H
#define TERMICA_DROP_H

#include <SDL3/SDL.h>

#include <stdbool.h>

#include "shell_path.h"

typedef struct App App;

typedef struct DropState {
    char  *paths[SHELL_PATH_MAX_DROP]; /* owned copies of SDL's strings */
    int    count;
    int    overflow;                   /* items beyond SHELL_PATH_MAX_DROP */
    bool   active;
} DropState;

/* Handle any SDL_EVENT_DROP_* event. */
void drop_handle_event(App *app, const SDL_DropEvent *event);

/* Free collected paths; safe on a zeroed state. */
void drop_reset(DropState *drop);

#endif /* TERMICA_DROP_H */
