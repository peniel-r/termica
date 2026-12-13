/* termica - the notification inbox in the window (IP-203). See inbox.h. */
#ifndef TERMICA_INBOX_UI_H
#define TERMICA_INBOX_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "inbox.h"

typedef struct App App;
typedef struct Pane Pane;
typedef struct Palette Palette;

/* Keeps a notification from `pane`; `read` when the user is looking at it. */
void inbox_ui_record(App *app, const Pane *pane, InboxKind kind, const char *title,
                     const char *body, bool read);

/* The user is looking at `pane`: its entries become read. */
void inbox_ui_pane_viewed(App *app, uint32_t pane_id);

/* Opens the inbox (the palette, listing only notifications, newest first). */
void inbox_ui_open(App *app);

/* Fills the palette with the inbox, for palette_ui. */
void inbox_ui_fill(App *app, Palette *p);

/* Goes to the entry's pane and marks it read; false (with a toast) when the
 * pane has been closed. */
bool inbox_ui_jump(App *app, uint32_t id);

/* The key actions: mark all read, clear. */
void inbox_ui_mark_all_read(App *app);
void inbox_ui_clear(App *app);

/* Dismisses one entry (Delete in the inbox). */
void inbox_ui_dismiss(App *app, uint32_t id);

#endif /* TERMICA_INBOX_UI_H */
