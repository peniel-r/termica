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
void toast_render(App *app);

#endif
