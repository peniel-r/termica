/*
 * termica - save and copy a pane's scrollback (IP-008).
 *
 * The buffer is captured when the action runs; the save dialog answers on
 * another thread, and the write happens back on the main thread.
 */
#include "app.h"
#include "export.h"
#include "term.h"
#include "toast.h"
#include "i18n.h"
#include "dialogs.h"
#include "redact.h"
#include "render.h"

#include <SDL3/SDL.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

typedef struct SaveJob {
    char  *text;
    size_t text_length;
    char  *html;
    size_t html_length;
    int    lines;
    bool   screen;    /* IP-205: the visible screen, which can also be a PNG */
} SaveJob;

static void save_job_free(SaveJob *job)
{
    if (!job)
        return;
    free(job->text);
    free(job->html);
    free(job);
}

/* The font name for the HTML, when the setting is a family rather than a
 * file. Without an app (a detached Lua pane) the page uses monospace. */
static const char *export_font(const App *app)
{
    const char *font = app ? app->settings.font : "";

    if (!app)
        return NULL;
    if (!font[0])
        return "Lilex Nerd Font";
    if (strchr(font, '\\') || strchr(font, '/') || SDL_strcasestr(font, ".ttf") ||
        SDL_strcasestr(font, ".otf"))
        return NULL;
    return font;
}

static void export_style(const App *app, Session *s, ExportStyle *style)
{
    memset(style, 0, sizeof *style);
    style->title = s->term.title[0] ? s->term.title : "termica";
    style->font_family = export_font(app);
    if (!term_export_colors(&s->term, style->foreground, style->background)) {
        style->foreground[0] = style->foreground[1] = style->foreground[2] = 0xdd;
        style->background[0] = style->background[1] = style->background[2] = 0x1e;
    }
}

/* The styled <pre> block for the scope, or NULL. */
static char *export_block(App *app, Session *s, TermExportScope scope,
                          size_t *out_length)
{
    ExportStyle style;
    size_t fragment_length = 0;
    char *fragment = term_export(&s->term, scope, true, &fragment_length);
    char *block;

    *out_length = 0;
    if (!fragment)
        return NULL;
    export_style(app, s, &style);
    block = export_html_block(fragment, fragment_length, &style, out_length);
    free(fragment);
    return block;
}

char *app_export_pane(App *app, Session *s, TermExportScope scope,
                      ExportFormat format, size_t *out_length)
{
    size_t block_length = 0;
    char *block, *page;
    ExportStyle style;

    if (out_length)
        *out_length = 0;
    if (!s)
        return NULL;
    if (format == EXPORT_FORMAT_TEXT)
        return term_export(&s->term, scope, false, out_length);
    block = export_block(app, s, scope, &block_length);
    if (!block)
        return NULL;
    export_style(app, s, &style);
    page = export_html_page(block, block_length, &style, out_length);
    free(block);
    return page;
}

/* The snapshot taken at the next frame, as PNG bytes in memory. */
static bool png_bytes(App *app, void **data, size_t *length, char *error, size_t cap)
{
    if (!app->snapshot && app->snapshot_pane)
        render_frame(app);   /* no frame since the keys were pressed */
    SDL_Surface *shot = app->snapshot;
    app->snapshot = NULL;
    *data = NULL;
    *length = 0;
    if (!shot) {
        snprintf(error, cap, "the screen was not captured");
        return false;
    }
    SDL_Surface *opaque = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_RGB24);
    SDL_DestroySurface(shot);
    SDL_IOStream *io = opaque ? SDL_IOFromDynamicMem() : NULL;
    bool ok = io && SDL_SavePNG_IO(opaque, io, false);
    if (ok) {
        Sint64 size = SDL_GetIOSize(io);
        void *bytes = SDL_GetPointerProperty(SDL_GetIOProperties(io),
                                             SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL);
        *data = size > 0 && bytes ? malloc((size_t)size) : NULL;
        if (*data) {
            memcpy(*data, bytes, (size_t)size);
            *length = (size_t)size;
        }
        ok = *data != NULL;
    }
    if (!ok)
        snprintf(error, cap, "%s", SDL_GetError());
    if (io)
        SDL_CloseIO(io);
    SDL_DestroySurface(opaque);
    return ok;
}

/* IP-205: likely secrets are shown, and masked, before anything is written.
 * Returns false when the user cancelled. *masked is the redacted copy. */
static bool review_secrets(App *app, const SaveJob *job, ExportFormat format,
                           const char *data, size_t length, char **masked,
                           size_t *masked_length, int *redacted)
{
    RedactFinding found[16];
    int n = redact_scan(job->text, job->text_length, NULL, found, 16);
    char preview[1024], message[1400];

    *masked = NULL;
    *redacted = 0;
    if (n == 0)
        return true;
    redact_preview(job->text, found, n < 16 ? n : 16, 6, preview, sizeof preview);
    if (format == EXPORT_FORMAT_PNG) {
        const char *const buttons[] = { TR("Cancel"), TR("Save anyway") };
        snprintf(message, sizeof message,
                 TRN(n, "%d possible secret is visible in this snapshot:\n\n%s\nA PNG cannot be redacted.",
                     "%d possible secrets are visible in this snapshot:\n\n%s\nA PNG cannot be redacted."),
                 n, preview);
        return app_ask(app, TR("Possible secrets"), message, buttons, 2) == 1;
    }
    const char *const buttons[] = { TR("Cancel"), TR("Save as is"), TR("Redact and save") };
    snprintf(message, sizeof message,
             TRN(n, "Found %d possible secret:\n\n%s\nRedact replaces each with [REDACTED].",
                 "Found %d possible secrets:\n\n%s\nRedact replaces each with [REDACTED]."),
             n, preview);
    int choice = app_ask(app, TR("Possible secrets"), message, buttons, 3);
    if (choice == 0)
        return false;
    if (choice == 2) {
        *masked = redact_apply(data, length, NULL, masked_length, redacted);
        if (!*masked)
            return false;
    }
    return true;
}

static void save_done(App *app, void *userdata, const char *chosen, int filter,
                      const char *dialog_error)
{
    SaveJob *job = userdata;
    char error[256] = "", message[512];

    if (!chosen) {
        if (dialog_error) {
            snprintf(message, sizeof message, TR("The save dialog failed: %s"), dialog_error);
            toast_show(TOAST_ERROR, message);
        }
        if (job->screen && app->snapshot) {
            SDL_DestroySurface(app->snapshot);
            app->snapshot = NULL;
        }
        save_job_free(job);
        return;
    }
    ExportFormat format = export_format_for_path(chosen, filter);
    if (format == EXPORT_FORMAT_PNG && !job->screen) {
        toast_show(TOAST_INFO, TR("PNG snapshots are of the visible screen: use save_screen"));
        save_job_free(job);
        return;
    }
    char *path = export_path_with_extension(chosen, format);
    const char *data = format == EXPORT_FORMAT_HTML ? job->html : job->text;
    size_t length = format == EXPORT_FORMAT_HTML ? job->html_length : job->text_length;
    char *masked = NULL;
    size_t masked_length = 0;
    int redacted = 0;
    void *png = NULL;
    size_t png_length = 0;

    if (!path) {
        toast_show(TOAST_ERROR, TR("Could not save: out of memory"));
    } else if (format != EXPORT_FORMAT_PNG && !data) {
        toast_show(TOAST_ERROR, TR("Could not save: export failed"));
    } else if (!review_secrets(app, job, format, data, length, &masked, &masked_length,
                               &redacted)) {
        toast_show(TOAST_INFO, TR("Not saved"));
    } else if (format == EXPORT_FORMAT_PNG && !png_bytes(app, &png, &png_length, error, sizeof error)) {
        snprintf(message, sizeof message, TR("Could not save %s: %s"), path, error);
        toast_show(TOAST_ERROR, message);
    } else {
        if (format == EXPORT_FORMAT_PNG) {
            data = png;
            length = png_length;
        } else if (masked) {
            data = masked;
            length = masked_length;
        }
        if (export_write_file(path, data, length, error, sizeof error)) {
            if (format == EXPORT_FORMAT_PNG)
                snprintf(message, sizeof message, TR("Saved a snapshot to %s"), path);
            else if (redacted)
                snprintf(message, sizeof message,
                         TRN(job->lines, "Saved %d line to %s (%d redacted)",
                             "Saved %d lines to %s (%d redacted)"), job->lines, path, redacted);
            else
                snprintf(message, sizeof message,
                         TRN(job->lines, "Saved %d line to %s", "Saved %d lines to %s"),
                         job->lines, path);
            toast_show(TOAST_INFO, message);
        } else {
            snprintf(message, sizeof message, TR("Could not save %s: %s"), path, error);
            toast_show(TOAST_ERROR, message);
        }
    }
    if (app->snapshot) {
        SDL_DestroySurface(app->snapshot);
        app->snapshot = NULL;
    }
    free(png);
    free(masked);
    free(path);
    save_job_free(job);
}

static void start_save(App *app, TermExportScope scope)
{
    static const SDL_DialogFileFilter filters[] = {
        { "Text", "txt" },
        { "HTML", "html;htm" },
        { "PNG image", "png" },
    };
    Session *s = app_active_session(app);
    Pane *pane = layout_active_pane(&app->layout);
    SaveJob *job;
    char name[64];
    time_t now = time(NULL);
    struct tm local;
    bool screen = scope == TERM_EXPORT_VISIBLE;

    if (!s || !pane)
        return;
    if (app_save_dialog_open()) {
        toast_show(TOAST_INFO, TR("A save dialog is already open"));
        return;
    }
    job = (SaveJob *)calloc(1, sizeof *job);
    if (!job) {
        toast_show(TOAST_ERROR, TR("Could not save: out of memory"));
        return;
    }
    job->screen = screen;
    job->text = app_export_pane(app, s, scope, EXPORT_FORMAT_TEXT, &job->text_length);
    if (!job->text) {
        save_job_free(job);
        toast_show(TOAST_INFO, TR("The pane has no text to save"));
        return;
    }
    job->html = app_export_pane(app, s, scope, EXPORT_FORMAT_HTML, &job->html_length);
    job->lines = export_count_lines(job->text, job->text_length);
    if (screen) {
        /* The PNG is what is on screen now: taken at the next frame, before
         * the dialog opens over it. */
        app->snapshot_pane = pane->id;
        app->needs_redraw = true;
    }

#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    export_default_name(name, sizeof name, local.tm_year + 1900, local.tm_mon + 1,
                        local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    app_save_dialog(app, filters, screen ? 3 : 2, name, save_done, job);
}

void app_save_scrollback(App *app)
{
    start_save(app, TERM_EXPORT_ALL);
}

void app_save_screen(App *app)
{
    start_save(app, TERM_EXPORT_VISIBLE);
}
#ifdef _WIN32
/* Text as UTF-16 with CRLF line ends, in a movable global block. */
static HGLOBAL clipboard_text(const char *text, size_t length)
{
    int wide = MultiByteToWideChar(CP_UTF8, 0, text, (int)length, NULL, 0);
    size_t newlines = 0;
    HGLOBAL handle;
    wchar_t *out, *in;

    if (wide <= 0)
        return NULL;
    in = (wchar_t *)malloc(((size_t)wide + 1u) * sizeof *in);
    if (!in)
        return NULL;
    MultiByteToWideChar(CP_UTF8, 0, text, (int)length, in, wide);
    for (int i = 0; i < wide; i++) {
        if (in[i] == L'\n' && (i == 0 || in[i - 1] != L'\r'))
            newlines++;
    }
    handle = GlobalAlloc(GMEM_MOVEABLE, ((size_t)wide + newlines + 1u) * sizeof(wchar_t));
    if (!handle) {
        free(in);
        return NULL;
    }
    out = (wchar_t *)GlobalLock(handle);
    for (int i = 0; i < wide; i++) {
        if (in[i] == L'\n' && (i == 0 || in[i - 1] != L'\r'))
            *out++ = L'\r';
        *out++ = in[i];
    }
    *out = L'\0';
    GlobalUnlock(handle);
    free(in);
    return handle;
}

static HGLOBAL clipboard_bytes(const char *data, size_t length)
{
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, length + 1u);
    char *out;

    if (!handle)
        return NULL;
    out = (char *)GlobalLock(handle);
    memcpy(out, data, length);
    out[length] = '\0';
    GlobalUnlock(handle);
    return handle;
}

/* One clipboard entry carrying both plain text and "HTML Format". */
static bool set_clipboard_with_html(App *app, const char *text, size_t text_length,
                                    const char *cf_html, size_t cf_length)
{
    HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(app->window),
                                             SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    UINT html_format = RegisterClipboardFormatW(L"HTML Format");
    HGLOBAL text_handle, html_handle;
    bool ok = false;

    if (!html_format || text_length > INT_MAX)
        return false;
    text_handle = clipboard_text(text, text_length);
    html_handle = clipboard_bytes(cf_html, cf_length);
    if (text_handle && html_handle && OpenClipboard(hwnd)) {
        if (EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, text_handle)) {
            text_handle = NULL; /* owned by the clipboard now */
            if (SetClipboardData(html_format, html_handle))
                html_handle = NULL;
            ok = true;
        }
        CloseClipboard();
    }
    if (text_handle)
        GlobalFree(text_handle);
    if (html_handle)
        GlobalFree(html_handle);
    return ok;
}
#endif

void app_copy_scrollback(App *app)
{
    Session *s = app_active_session(app);
    size_t text_length = 0;
    char *text;
    char message[96];
    bool copied = false;
    int lines;

    if (!s)
        return;
    text = term_export(&s->term, TERM_EXPORT_ALL, false, &text_length);
    if (!text) {
        toast_show(TOAST_INFO, TR("The pane has no text to copy"));
        return;
    }
    lines = export_count_lines(text, text_length);
#ifdef _WIN32
    {
        size_t block_length = 0, cf_length = 0;
        char *block = export_block(app, s, TERM_EXPORT_ALL, &block_length);
        char *cf = block ? export_cf_html(block, block_length, &cf_length) : NULL;
        copied = cf && set_clipboard_with_html(app, text, text_length, cf, cf_length);
        free(cf);
        free(block);
    }
#endif
    if (!copied)
        copied = SDL_SetClipboardText(text);
    free(text);
    if (copied) {
        snprintf(message, sizeof message, TRN(lines, "Copied %d line", "Copied %d lines"), lines);
        toast_show(TOAST_INFO, message);
    } else {
        toast_show(TOAST_ERROR, TR("Could not copy the scrollback"));
    }
}
