/* termica - record a pane as an asciinema v2 cast. See recording.h. */
#include "recording.h"

#include "app.h"
#include "chrome.h"
#include "dialogs.h"
#include "export.h"
#include "keys.h"
#include "redact.h"
#include "settings.h"
#include "toast.h"
#include "i18n.h"

#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool file_flush(RecordFile *f)
{
    bool ok = f->used == 0 || SDL_WriteIO(f->io, f->buffer, f->used) == f->used;
    f->used = 0;
    return ok;
}

/* Writes are buffered: output is never held up by the disk for long. */
static bool file_sink(void *ctx, const void *data, size_t length)
{
    RecordFile *f = ctx;
    if (length > sizeof f->buffer - f->used) {
        if (!file_flush(f))
            return false;
        if (length > sizeof f->buffer)
            return SDL_WriteIO(f->io, data, length) == length;
    }
    memcpy(f->buffer + f->used, data, length);
    f->used += length;
    return true;
}

static void local_name(char *out, size_t cap)
{
    time_t now = time(NULL);
    struct tm local;
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    export_default_name(out, cap, local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                        local.tm_hour, local.tm_min, local.tm_sec);
}

static void start(App *app)
{
    Recording *r = &app->recording;
    Pane *pane = layout_active_pane(&app->layout);
    Session *s = pane ? pane->session : NULL;
    char dir[900], name[64], message[256], chord[48];

    if (!s)
        return;
    if (!config_path("recordings", dir, sizeof dir) || !SDL_CreateDirectory(dir)) {
        toast_show(TOAST_ERROR, TR("Could not create the recordings folder"));
        return;
    }
    local_name(name, sizeof name);
    snprintf(r->path, sizeof r->path, "%s/%s.cast", dir, name);
    r->file = calloc(1, sizeof *r->file);
    r->file->io = r->file ? SDL_IOFromFile(r->path, "wb") : NULL;
    if (!r->file || !r->file->io) {
        free(r->file);
        r->file = NULL;
        toast_show(TOAST_ERROR, TR("Could not start recording: the file cannot be written"));
        return;
    }
    const char *title = s->term.title[0] ? s->term.title : "termica";
    cast_begin(&r->cast, file_sink, r->file, s->term.columns, s->term.rows, (int64_t)time(NULL),
               title, SDL_GetTicksNS(), app->settings.record_input);
    r->cast.input_paused = app->secure_input;
    r->active = true;
    r->pane_id = pane->id;
    r->started_ms = SDL_GetTicks();
    r->shown_second = -1;
    s->cast = &r->cast;
    if (keys_chord_for_action(&app->settings.keys, KEY_ACTION_TOGGLE_RECORDING, chord, sizeof chord))
        snprintf(message, sizeof message,
                 app->settings.record_input ? TR("Recording this pane, with keystrokes \xC2\xB7 %s stops")
                                            : TR("Recording this pane \xC2\xB7 %s stops"),
                 chord);
    else
        snprintf(message, sizeof message, "%s",
                 app->settings.record_input ? TR("Recording this pane, with keystrokes")
                                            : TR("Recording this pane"));
    toast_show(TOAST_INFO, message);
    app->needs_redraw = true;
}

/* Detaches the writer and closes the file; true when it was all written. */
static bool finish(App *app)
{
    Recording *r = &app->recording;
    Pane *pane = layout_find_pane(&app->layout, r->pane_id);
    if (pane && pane->session && pane->session->cast == &r->cast)
        pane->session->cast = NULL;
    cast_end(&r->cast, SDL_GetTicksNS());
    bool ok = !r->cast.failed && file_flush(r->file);
    if (!SDL_CloseIO(r->file->io))
        ok = false;
    free(r->file);
    r->file = NULL;
    r->active = false;
    app->needs_redraw = true;
    return ok;
}

typedef struct CastSave {
    char  *data;
    size_t length;
    int    redacted;
    char   working[1024];
} CastSave;

static void kept(const char *working)
{
    char message[1200];
    snprintf(message, sizeof message, TR("Recording kept in %s"), working);
    toast_show(TOAST_INFO, message);
}

static void save_done(App *app, void *userdata, const char *chosen, int filter,
                      const char *dialog_error)
{
    CastSave *job = userdata;
    char error[256], message[1300];
    (void)filter;
    (void)app;

    if (!chosen) {
        if (dialog_error) {
            snprintf(message, sizeof message, TR("The save dialog failed: %s"), dialog_error);
            toast_show(TOAST_ERROR, message);
        }
        kept(job->working);
    } else {
        size_t n = strlen(chosen);
        char *path = malloc(n + 6);
        if (path) {
            memcpy(path, chosen, n + 1);
            if (!strchr(SDL_strrchr(path, '/') ? SDL_strrchr(path, '/') : path, '.') &&
                !strchr(SDL_strrchr(path, '\\') ? SDL_strrchr(path, '\\') : path, '.'))
                strcat(path, ".cast");
        }
        if (path && export_write_file(path, job->data, job->length, error, sizeof error)) {
            SDL_RemovePath(job->working);
            if (job->redacted)
                snprintf(message, sizeof message, TR("Saved the recording to %s (%d redacted)"), path,
                         job->redacted);
            else
                snprintf(message, sizeof message, TR("Saved the recording to %s"), path);
            toast_show(TOAST_INFO, message);
        } else {
            snprintf(message, sizeof message, TR("Could not save the recording: %s"),
                     path ? error : TR("out of memory"));
            toast_show(TOAST_ERROR, message);
            kept(job->working);
        }
        free(path);
    }
    SDL_free(job->data);
    free(job);
}

/* Larger recordings are not loaded to be scanned and offered: they stay in
 * the recordings folder. */
#define REVIEW_MAX (64u * 1024u * 1024u)

void recording_stop(App *app)
{
    Recording *r = &app->recording;
    static const SDL_DialogFileFilter filters[] = { { "asciinema cast", "cast" } };
    char message[1600], preview[1024];

    if (!r->active)
        return;
    bool complete = finish(app);
    if (!complete) {
        snprintf(message, sizeof message, TR("The recording could not be written completely: %s"), r->path);
        toast_show(TOAST_ERROR, message);
        return;
    }
    if (app_save_dialog_open()) {
        kept(r->path);
        return;
    }
    CastSave *job = calloc(1, sizeof *job);
    if (!job) {
        kept(r->path);
        return;
    }
    SDL_strlcpy(job->working, r->path, sizeof job->working);
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(r->path, &info) || info.size > REVIEW_MAX ||
        !(job->data = SDL_LoadFile(r->path, &job->length))) {
        free(job);
        kept(r->path);
        return;
    }
    RedactOptions json = { true };
    RedactFinding found[16];
    int n = redact_scan(job->data, job->length, &json, found, 16);
    if (n > 0) {
        static const char *const buttons[] = { "Keep in folder", "Save as is", "Redact and save" };
        redact_preview(job->data, found, n < 16 ? n : 16, 6, preview, sizeof preview);
        snprintf(message, sizeof message,
                 "The recording has %d possible secret%s:\n\n%s\nRedact replaces each with [REDACTED].",
                 n, n == 1 ? "" : "s", preview);
        int choice = app_ask(app, "Possible secrets", message, buttons, 3);
        if (choice == 0) {
            SDL_free(job->data);
            free(job);
            kept(r->path);
            return;
        }
        if (choice == 2) {
            size_t length = 0;
            char *masked = redact_apply(job->data, job->length, &json, &length, &job->redacted);
            if (masked) {
                char *copy = SDL_malloc(length + 1);
                if (copy) {
                    memcpy(copy, masked, length + 1);
                    SDL_free(job->data);
                    job->data = copy;
                    job->length = length;
                }
                free(masked);
            }
        }
    }
    const char *base = SDL_strrchr(r->path, '/');
    app_save_dialog(app, filters, 1, base ? base + 1 : r->path, save_done, job);
}

void recording_toggle(App *app)
{
    if (app->recording.active)
        recording_stop(app);
    else
        start(app);
}

void recording_tick(App *app)
{
    Recording *r = &app->recording;
    if (!r->active)
        return;
    Pane *pane = layout_find_pane(&app->layout, r->pane_id);
    if (!pane || !pane->session || pane->session->cast != &r->cast) {
        /* The pane closed: nothing more will come. */
        bool ok = finish(app);
        char message[1200];
        snprintf(message, sizeof message, ok ? TR("The recorded pane closed; recording kept in %s")
                                             : TR("The recorded pane closed; the recording is incomplete: %s"),
                 r->path);
        toast_show(ok ? TOAST_INFO : TOAST_ERROR, message);
        return;
    }
    int second = (int)((SDL_GetTicks() - r->started_ms) / 1000u);
    if (second != r->shown_second) {
        r->shown_second = second;
        (void)file_flush(r->file);   /* at most a second of output in memory */
        app->needs_redraw = true;
    }
}

void recording_draw(App *app)
{
    Recording *r = &app->recording;
    if (!r->active)
        return;
    Pane *pane = layout_find_pane(&app->layout, r->pane_id);
    if (!pane || !pane->visible)
        return;
    float s = app->display_scale;
    float cw = (float)app->glyphs.cell_width, ch = (float)app->glyphs.cell_height;
    char label[32];
    int seconds = (int)((SDL_GetTicks() - r->started_ms) / 1000u);
    int n = snprintf(label, sizeof label, "REC %02d:%02d", seconds / 60 % 100, seconds % 60);
    float w = (float)(n + 3) * cw, h = ch + 6.0f * s;
    float x = (float)(pane->x + pane->w) - w - 8.0f * s;
    float y = (float)pane->y + 6.0f * s;
    chrome_fill_rect(app->renderer, x, y, w, h, (SDL_Color){ 150, 24, 32, 235 });
    chrome_fill_rect(app->renderer, x + cw * 0.6f, y + h / 2.0f - cw * 0.35f, cw * 0.7f, cw * 0.7f,
                     (SDL_Color){ 255, 255, 255, 255 });
    glyphs_draw_text(&app->glyphs, label, (size_t)n, x + 2.0f * cw, y + 3.0f * s, false, false,
                     (SDL_Color){ 255, 255, 255, 255 });
}

void recording_free(App *app)
{
    Recording *r = &app->recording;
    if (!r->active)
        return;
    bool ok = finish(app);
    fprintf(stderr, "recording %s kept in %s\n", ok ? "" : "(incomplete)", r->path);
}
