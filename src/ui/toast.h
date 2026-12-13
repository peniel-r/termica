#ifndef TERMICA_TOAST_H
#define TERMICA_TOAST_H

#include <stdbool.h>
#include "app.h"

typedef enum {
    TOAST_INFO = 0,
    TOAST_WARNING,
    TOAST_ERROR
} ToastKind;

/* All calls belong to the UI thread. */
void toast_show(ToastKind kind, const char *message);
bool toast_tick(void);

/* The last TOAST_HISTORY messages, newest first (index 0); false past the
 * end. For automation and tests. */
#define TOAST_HISTORY 16
bool toast_history(int index, ToastKind *kind, const char **message);
void toast_render(App *app);

#endif
