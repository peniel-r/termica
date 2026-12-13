/* termica - dialogs automation can answer. See dialogs.h. */
#include "dialogs.h"

#include "app.h"

#include <stdlib.h>
#include <string.h>

int app_ask(App *app, const char *title, const char *message,
            const char *const *buttons, int count)
{
    if (app->automation_answer[0]) {
        int chosen = 0;
        for (int i = 0; i < count; i++)
            if (SDL_strcasecmp(buttons[i], app->automation_answer) == 0)
                chosen = i;
        app->automation_answer[0] = '\0';
        return chosen;
    }
    SDL_MessageBoxButtonData data[8];
    if (count > 8)
        count = 8;
    for (int i = 0; i < count; i++) {
        data[i] = (SDL_MessageBoxButtonData){ 0, i, buttons[i] };
        if (i == 0)
            data[i].flags |= SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
        if (i == count - 1)
            data[i].flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
    }
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING, app->window, title, message, count, data, NULL
    };
    int choice = 0;
    if (!SDL_ShowMessageBox(&box, &choice) || choice < 0)
        return 0;
    return choice;
}

typedef struct SaveRequest {
    App        *app;
    AppSaveDone done;
    void       *userdata;
    char       *path;
    int         filter;
    char        error[256];
} SaveRequest;

static bool dialog_open;

bool app_save_dialog_open(void)
{
    return dialog_open;
}

static void SDLCALL finish(void *userdata)
{
    SaveRequest *r = userdata;
    dialog_open = false;
    r->done(r->app, r->userdata, r->path, r->filter, r->error[0] ? r->error : NULL);
    SDL_free(r->path);
    free(r);
}

/* Called by SDL on any thread. */
static void SDLCALL answered(void *userdata, const char *const *files, int filter)
{
    SaveRequest *r = userdata;
    if (!files)
        SDL_strlcpy(r->error, SDL_GetError(), sizeof r->error);
    else if (files[0])
        r->path = SDL_strdup(files[0]);
    r->filter = filter;
    if (!SDL_RunOnMainThread(finish, r, false)) {
        SDL_free(r->path);
        free(r);   /* shutting down: the callback's userdata leaks with it */
    }
}

void app_save_dialog(App *app, const SDL_DialogFileFilter *filters, int count,
                     const char *default_name, AppSaveDone done, void *userdata)
{
    SaveRequest *r = calloc(1, sizeof *r);
    if (!r) {
        done(app, userdata, NULL, 0, "out of memory");
        return;
    }
    r->app = app;
    r->done = done;
    r->userdata = userdata;
    if (app->automation_save_path[0]) {
        r->path = SDL_strdup(app->automation_save_path);
        app->automation_save_path[0] = '\0';
        dialog_open = true;
        finish(r);
        return;
    }
    char *location = NULL;
    const char *documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
    if (documents && SDL_asprintf(&location, "%s%s", documents, default_name) < 0)
        location = NULL;
    dialog_open = true;
    SDL_ShowSaveFileDialog(answered, r, app->window, filters, count,
                           location ? location : default_name);
    SDL_free(location);
}
