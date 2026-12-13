/* termica - message boxes and save dialogs that automation can answer
 * (IP-205). With TERMICA_AUTOMATION=1 a test sets the next answer and save
 * path instead of clicking native dialogs. */
#ifndef TERMICA_DIALOGS_H
#define TERMICA_DIALOGS_H

#include <SDL3/SDL.h>
#include <stdbool.h>

typedef struct App App;

/* A modal choice. buttons[0] is the Escape answer, the last one Enter.
 * Returns the chosen index (0 when the box cannot be shown). */
int app_ask(App *app, const char *title, const char *message,
            const char *const *buttons, int count);

/* path is NULL when cancelled (error then holds a reason when the dialog
 * failed). Always called on the main thread. */
typedef void (*AppSaveDone)(App *app, void *userdata, const char *path, int filter,
                            const char *error);

/* The native save dialog, opened in Documents with default_name. */
void app_save_dialog(App *app, const SDL_DialogFileFilter *filters, int count,
                     const char *default_name, AppSaveDone done, void *userdata);

/* True while a save dialog is open. */
bool app_save_dialog_open(void);

#endif /* TERMICA_DIALOGS_H */
