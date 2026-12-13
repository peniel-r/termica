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
    char  *path;      /* chosen file, or NULL when cancelled or failed */
    int    filter;
    char   error[256];
} SaveJob;

/* Main thread only. */
static bool save_dialog_open;

static void save_job_free(SaveJob *job)
{
    if (!job)
        return;
    free(job->text);
    free(job->html);
    SDL_free(job->path);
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

static void SDLCALL finish_save(void *userdata)
{
    SaveJob *job = (SaveJob *)userdata;
    char error[256];
    char message[512];

    save_dialog_open = false;
    if (!job->path) {
        if (job->error[0]) {
            snprintf(message, sizeof message, "The save dialog failed: %s", job->error);
            toast_show(TOAST_ERROR, message);
        }
        save_job_free(job);
        return;
    }
    {
        ExportFormat format = export_format_for_path(job->path, job->filter);
        char *path = export_path_with_extension(job->path, format);
        const char *data = format == EXPORT_FORMAT_HTML ? job->html : job->text;
        size_t length = format == EXPORT_FORMAT_HTML ? job->html_length : job->text_length;

        if (!path) {
            toast_show(TOAST_ERROR, "Could not save the scrollback: out of memory");
        } else if (!data) {
            toast_show(TOAST_ERROR, "Could not save the scrollback: export failed");
        } else if (export_write_file(path, data, length, error, sizeof error)) {
            snprintf(message, sizeof message, "Saved %d line%s to %s", job->lines,
                     job->lines == 1 ? "" : "s", path);
            toast_show(TOAST_INFO, message);
        } else {
            snprintf(message, sizeof message, "Could not save %s: %s", path, error);
            toast_show(TOAST_ERROR, message);
        }
        free(path);
    }
    save_job_free(job);
}

/* Called by SDL on any thread. */
static void SDLCALL save_dialog_done(void *userdata, const char *const *files,
                                     int filter)
{
    SaveJob *job = (SaveJob *)userdata;

    if (!files)
        snprintf(job->error, sizeof job->error, "%s", SDL_GetError());
    else if (files[0])
        job->path = SDL_strdup(files[0]);
    job->filter = filter;
    if (!SDL_RunOnMainThread(finish_save, job, false))
        save_job_free(job); /* the app is shutting down */
}

void app_save_scrollback(App *app)
{
    static const SDL_DialogFileFilter filters[] = {
        { "Text", "txt" },
        { "HTML", "html;htm" },
    };
    Session *s = app_active_session(app);
    SaveJob *job;
    char name[64], *location = NULL;
    const char *documents;
    time_t now = time(NULL);
    struct tm local;

    if (!s)
        return;
    if (save_dialog_open) {
        toast_show(TOAST_INFO, "A save dialog is already open");
        return;
    }
    job = (SaveJob *)calloc(1, sizeof *job);
    if (!job) {
        toast_show(TOAST_ERROR, "Could not save the scrollback: out of memory");
        return;
    }
    job->text = app_export_pane(app, s, TERM_EXPORT_ALL, EXPORT_FORMAT_TEXT,
                                &job->text_length);
    if (!job->text) {
        save_job_free(job);
        toast_show(TOAST_INFO, "The pane has no text to save");
        return;
    }
    job->html = app_export_pane(app, s, TERM_EXPORT_ALL, EXPORT_FORMAT_HTML,
                                &job->html_length);
    job->lines = export_count_lines(job->text, job->text_length);

#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    export_default_name(name, sizeof name, local.tm_year + 1900, local.tm_mon + 1,
                        local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
    if (documents && SDL_asprintf(&location, "%s%s", documents, name) < 0)
        location = NULL;

    save_dialog_open = true;
    SDL_ShowSaveFileDialog(save_dialog_done, job, app->window, filters,
                           (int)SDL_arraysize(filters), location ? location : name);
    SDL_free(location);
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
        toast_show(TOAST_INFO, "The pane has no text to copy");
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
        snprintf(message, sizeof message, "Copied %d line%s", lines, lines == 1 ? "" : "s");
        toast_show(TOAST_INFO, message);
    } else {
        toast_show(TOAST_ERROR, "Could not copy the scrollback");
    }
}
