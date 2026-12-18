/*
 * termica - the terminal half of the app. See term.h.
 */

#include "term.h"

#include <SDL3/SDL.h>
#include <ghostty/vt/sys.h>

#include <stdlib.h>
#include <string.h>

/* libghostty's options API takes callback addresses as const void *. GCC
 * diagnoses this documented ABI conversion in strict ISO C mode. */
#if defined(__GNUC__) && !defined(__clang__)
#define GHOSTTY_CALLBACK(fn) __extension__ (const void *)(fn)
#else
#define GHOSTTY_CALLBACK(fn) (const void *)(fn)
#endif

/* The program rang the bell (BEL, 0x07). Callbacks must not mutate the
 * terminal or touch UI; record the flag for the main loop. */
static void on_bell(GhosttyTerminal terminal, void *userdata)
{
    Term *term = (Term *)userdata;

    (void)terminal;
    if (term)
        term->bell_rang = true;
}

/* The program asked for a new window title (OSC 0 or OSC 2). The title
 * itself is read back from the terminal; the callback only says it
 * changed. */
static void on_title_changed(GhosttyTerminal terminal, void *userdata)
{
    Term *term = (Term *)userdata;
    GhosttyString title = { 0 };
    size_t length;

    if (!term)
        return;
    if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_TITLE,
                             &title) != GHOSTTY_SUCCESS)
        return;

    length = title.len;
    if (length >= sizeof term->title)
        length = sizeof term->title - 1;
    if (length > 0)
        memcpy(term->title, title.ptr, length);
    term->title[length] = '\0';
    term->title_changed = true;
}

/* One hex digit, or -1 when the character is not one. */
static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Decode what the library stored as the pwd. OSC 7 gives a file:// URI
 * (typically file://C:/Users/... or file:///home/...), OSC 9 and OSC 1337
 * give a bare path that may still be percent-encoded. The result is a bare
 * path with percent escapes resolved, so the status bar and git runner can
 * use it without knowing which sequence produced it. */
static void term_decode_pwd(const GhosttyString *raw, char *out, size_t cap)
{
    const char *src = raw && raw->ptr ? (const char *)raw->ptr : "";
    size_t length = raw ? raw->len : 0;
    size_t in = 0;
    size_t used = 0;

    if (cap == 0)
        return;
    out[0] = '\0';
    if (length == 0)
        return;
    /* OSC 9;9 emitters on Windows commonly quote the whole native path.
     * Quotes cannot occur in a Windows path; leave URI-encoded quotes and
     * ordinary unquoted paths alone. */
    if (length >= 5 && src[0] == '"' && src[length - 1] == '"' &&
        (((src[1] >= 'A' && src[1] <= 'Z') ||
          (src[1] >= 'a' && src[1] <= 'z')) && src[2] == ':' &&
         (src[3] == '\\' || src[3] == '/'))) {
        in = 1;
        length--;
    } else if (length >= 5 && src[0] == '"' && src[length - 1] == '"' &&
               src[1] == '\\' && src[2] == '\\') {
        in = 1;
        length--;
    }

    /* Strip a file:// URI down to its path part. */
    if (length >= 7 && memcmp(src, "file://", 7) == 0) {
        in = 7;
        if (in < length && src[in] == '/') {
            /* Keep the Unix root slash. Drop it only before a drive letter. */
            if (in + 3 < length &&
                ((src[in + 1] >= 'A' && src[in + 1] <= 'Z') ||
                 (src[in + 1] >= 'a' && src[in + 1] <= 'z')) &&
                src[in + 2] == ':' && src[in + 3] == '/')
                in++;
        } else {
            /* An authority. file://C:/... is a Windows drive, not a host,
             * so keep it; anything else is a hostname to skip up to the
             * next slash. */
            if (!(in + 2 < length &&
                  ((src[in] >= 'A' && src[in] <= 'Z') ||
                   (src[in] >= 'a' && src[in] <= 'z')) &&
                  src[in + 1] == ':' && src[in + 2] == '/')) {
                while (in < length && src[in] != '/')
                    in++;
                if (in + 3 < length && src[in] == '/' &&
                    ((src[in + 1] >= 'A' && src[in + 1] <= 'Z') ||
                     (src[in + 1] >= 'a' && src[in + 1] <= 'z')) &&
                    src[in + 2] == ':' && src[in + 3] == '/')
                    in++;
            }
        }
    }

    /* Percent-decode the rest. Invalid escapes are copied literally. */
    while (in < length && used + 1 < cap) {
        unsigned char c = (unsigned char)src[in];

        if (c == '%' && in + 2 < length) {
            int high = hex_nibble(src[in + 1]);
            int low = hex_nibble(src[in + 2]);

            if (high >= 0 && low >= 0) {
                c = (unsigned char)((high << 4) | low);
                in += 3;
            } else {
                in++;
            }
        } else {
            in++;
        }
        out[used++] = (char)c;
    }
    out[used] = '\0';

#ifdef _WIN32
    /* Windows OSC 7 arrives as a file:// URI with '/' separators. A Windows
     * path never legitimately contains '/', and the rest of the app (the bar
     * display and `git -C`) uses the native separator, so convert them. */
    for (size_t i = 0; i < used; i++) {
        if (out[i] == '/')
            out[i] = '\\';
    }
#endif
}

/* The shell reported a new working directory (OSC 7, OSC 9 or OSC 1337).
 * Read the value back and store it decoded. */
static void on_pwd_changed(GhosttyTerminal terminal, void *userdata)
{
    Term *term = (Term *)userdata;
    GhosttyString pwd = { 0 };

    if (!term)
        return;
    if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_PWD, &pwd)
            != GHOSTTY_SUCCESS)
        return;
    term_decode_pwd(&pwd, term->pwd, sizeof term->pwd);
    term->pwd_changed = true;
}

/* Shell integration (OSC 133) reports the steps of a command. The status
 * bar's spinner, duration and exit status all come from these edges. */
static void cursor_active(GhosttyTerminal terminal, int *x, int *y)
{
    uint16_t cx = 0, cy = 0;

    (void)ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_X, &cx);
    (void)ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &cy);
    *x = cx;
    *y = cy;
}

/* IP-102: the command line as typed, when the shell did not send it: the
 * grid text from the input start to where the output starts. */
static void block_command_from_grid(Term *term, Block *block)
{
    int ix = 0, ox = 0;
    uint64_t iy = 0, oy = 0, last;
    char *text;

    if (block->command[0] || !blocks_ref_point(block->input, &ix, &iy) ||
        !blocks_ref_point(block->output, &ox, &oy))
        return;
    last = ox > 0 || oy == 0 ? oy : oy - 1;
    if (last < iy)
        return;
    text = term_screen_range_text(term, iy, ix, last, BLOCK_COMMAND_MAX - 1);
    if (!text)
        return;
    {
        char *start = text;
        size_t n;

        while (*start == ' ')
            start++;
        n = strlen(start);
        while (n > 0 && (start[n - 1] == ' ' || start[n - 1] == '\n'))
            start[--n] = '\0';
        memcpy(block->command, start, n + 1);
        /* The screen text was cut at the buffer size: maybe more follows. */
        block->command_truncated = n >= BLOCK_COMMAND_MAX - 4;
    }
    free(text);
}

static void on_semantic_prompt(GhosttyTerminal terminal, void *userdata,
                               const GhosttyTerminalSemanticPrompt *event)
{
    Term *term = (Term *)userdata;
    int cx = 0, cy = 0;

    if (!term || !event)
        return;
    cursor_active(terminal, &cx, &cy);
    switch (event->kind) {
    case GHOSTTY_SEMANTIC_PROMPT_PROMPT_START:
        if (event->prompt_kind == GHOSTTY_SEMANTIC_PROMPT_PROMPT_PRIMARY)
            blocks_prompt_start(&term->blocks, terminal, cx, cy, SDL_GetTicks());
        if (event->prompt_kind == GHOSTTY_SEMANTIC_PROMPT_PROMPT_PRIMARY) {
            term->prompt_input_active = false;
            term->command_start_pending = false;
            /* IP-101: the program that reported live work has ended. */
            if (program_status_prompt_started(&term->program_status))
                term->progress_changed = true;
        }
        break;
    case GHOSTTY_SEMANTIC_PROMPT_INPUT_START:
        term->prompt_input_active = true;
        blocks_input_start(&term->blocks, terminal, cx, cy);
        break;
    case GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START: {
        Block *block = blocks_output_start(&term->blocks, terminal, cx, cy,
                                           (const char *)event->command.ptr,
                                           event->command.len, SDL_GetTicks());

        if (block)
            block_command_from_grid(term, block);
    }
        /* IP-101: a new command means the user has moved on from the last
         * one's done and error records. */
        if (!term->command_running &&
            program_status_seen(&term->program_status))
            term->progress_changed = true;
        if (!term->command_running)
            term->command_started_at = SDL_GetTicks();
        term->command_running = true;
        term->prompt_input_active = false;
        term->command_start_pending = false;
        break;
    case GHOSTTY_SEMANTIC_PROMPT_COMMAND_END:
        blocks_command_end(&term->blocks, terminal, cx, cy, event->has_exit_code,
                           event->exit_code, SDL_GetTicks());
        term->last_duration_known = term->command_running ||
                                    term->command_start_pending;
        if (term->last_duration_known)
            term->command_end_count++;
        if (term->last_duration_known)
            term->last_command_ms = SDL_GetTicks() - term->command_started_at;
        term->command_running = false;
        term->prompt_input_active = false;
        term->command_start_pending = false;
        if (event->has_exit_code) {
            term->last_exit_code = event->exit_code;
            term->last_command_known = true;
        } else {
            term->last_command_known = false;
        }
        /* Progress belongs to the command that reported it. Many programs
         * never send OSC 9;4;0, which would leave the tab bar and taskbar
         * showing a finished job forever, so its end clears the report. */
        if (term->progress.state != GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE) {
            term->progress.state = GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE;
            term->progress.progress = -1;
            term->progress_changed = true;
        }
        break;
    default:
        break;
    }
}

/* A hard reset (RIS) clears the title and pwd without firing their changed
 * callbacks, so our cached copies must be cleared here too. */
static void on_reset(GhosttyTerminal terminal, void *userdata)
{
    Term *term = (Term *)userdata;

    (void)terminal;
    if (!term)
        return;
    term->pwd[0] = '\0';
    term->pwd_changed = true;
    term->command_running = false;
    term->last_command_known = false;
    term->last_duration_known = false;
    term->prompt_input_active = false;
    term->command_start_pending = false;
    term->last_exit_code = 0;
    term->last_command_ms = 0;
    term->notification_head = 0;
    term->notification_count = 0;
    term->progress.state = GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE;
    term->progress.progress = -1;
    term->progress_changed = true;
}

/* The library needs to answer device status reports, mode queries and
 * XTWINOPS; those bytes belong in the program's input, so hand them to the
 * writer the app installed. */
static void on_write_pty(GhosttyTerminal terminal, void *userdata,
                         const uint8_t *data, size_t length)
{
    Term *term = (Term *)userdata;

    (void)terminal;
    if (term && term->writer && length > 0)
        term->writer(term->writer_userdata, data, length);
}

/* Answer XTWINOPS size queries (CSI 14/16/18/19 t) and mode 2048 in-band size
 * reports using the geometry last recorded by term_resize. */
static bool on_size(GhosttyTerminal terminal, void *userdata,
                    GhosttySizeReportSize *out_size)
{
    Term *term = (Term *)userdata;

    (void)terminal;
    if (!term || !out_size || term->columns == 0 || term->rows == 0)
        return false;
    out_size->rows = term->rows;
    out_size->columns = term->columns;
    out_size->cell_width = term->cell_width;
    out_size->cell_height = term->cell_height;
    return true;
}

void term_set_writer(Term *term, TermWriteFn writer, void *userdata)
{
    if (!term)
        return;
    term->writer = writer;
    term->writer_userdata = userdata;
}

/* A program asked for the clipboard (OSC 52, iTerm2 OSC 1337, kitty OSC
 * 5522). The library has already decoded the payload and normalized it to
 * MIME representations; the app decides what to do, and the answer has to
 * reach the library before this callback returns.
 *
 * The text is copied out of the borrowed representation so the app handler
 * gets a NUL-terminated string it can hand straight to the clipboard API.
 * Anything past the cap is dropped rather than reallocating inside a
 * callback that must not block. */
#define CLIPBOARD_TEXT_MAX 65536

static void on_clipboard_write(GhosttyTerminal terminal, void *userdata,
                               const GhosttyClipboardWrite *write)
{
    Term *term = (Term *)userdata;
    GhosttyClipboardWriteReply reply =
        GHOSTTY_INIT_SIZED(GhosttyClipboardWriteReply);
    static char text[CLIPBOARD_TEXT_MAX];
    char name[128];
    size_t index;
    size_t chosen = 0;
    size_t length = 0;
    TermClipboardResult result;

    (void)terminal;
    if (!term || !term->clipboard_write || !write)
        return;

    /* Prefer an explicit text/plain, then the first other text subtype,
     * then whatever came first. */
    for (index = 0; index < write->contents_len; index++) {
        const GhosttyClipboardContent *content = &write->contents[index];

        if (content->mime.len == strlen("text/plain") &&
            memcmp(content->mime.ptr, "text/plain", content->mime.len) == 0) {
            chosen = index;
            break;
        }
        if (content->mime.len > 5 &&
            memcmp(content->mime.ptr, "text/", 5) == 0)
            chosen = index;
    }
    if (write->contents_len == 0) {
        /* A request to clear the clipboard: no payload to hand over. */
        result = term->clipboard_write(term->clipboard_userdata, "", 0, "");
    } else {
        const GhosttyClipboardContent *content = &write->contents[chosen];

        length = content->data.len;
        if (length >= sizeof text)
            length = sizeof text - 1;
        if (length > 0)
            memcpy(text, content->data.ptr, length);
        text[length] = '\0';

        if (write->name.len > 0 && write->name.ptr) {
            size_t copy = write->name.len < sizeof name - 1
                              ? write->name.len
                              : sizeof name - 1;

            memcpy(name, write->name.ptr, copy);
            name[copy] = '\0';
        } else {
            name[0] = '\0';
        }
        result = term->clipboard_write(term->clipboard_userdata, text, length,
                                       name);
    }

    switch (result) {
    case TERM_CLIPBOARD_ALLOWED:
        reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_SUCCESS;
        break;
    case TERM_CLIPBOARD_UNSUPPORTED:
        reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_UNSUPPORTED;
        break;
    case TERM_CLIPBOARD_DENIED:
    default:
        reply.result = GHOSTTY_CLIPBOARD_WRITE_RESULT_DENIED;
        break;
    }
    reply.remember = false;
    if (write->reply)
        write->reply(write, &reply);
}

void term_set_clipboard_write(Term *term, TermClipboardWriteFn write,
                              void *userdata)
{
    if (!term)
        return;
    term->clipboard_write = write;
    term->clipboard_userdata = userdata;
}

static void on_clipboard_read(GhosttyTerminal terminal, void *userdata,
                              const GhosttyClipboardRead *request)
{
    Term *term = (Term *)userdata;
    GhosttyClipboardReadReply reply = GHOSTTY_INIT_SIZED(GhosttyClipboardReadReply);
    GhosttyClipboardContent content = { 0 };
    static const char mime[] = "text/plain";
    char name[128];
    char *text = NULL;
    TermClipboardResult result = TERM_CLIPBOARD_DENIED;
    size_t n;

    (void)terminal;
    if (!request || !request->reply)
        return;
    n = request->name.ptr && request->name.len < sizeof name - 1
            ? request->name.len : (request->name.ptr ? sizeof name - 1 : 0);
    if (n)
        memcpy(name, request->name.ptr, n);
    name[n] = '\0';

    if (request->location != GHOSTTY_CLIPBOARD_LOCATION_STANDARD) {
        result = TERM_CLIPBOARD_UNSUPPORTED;
    } else if (term && term->clipboard_read) {
        result = term->clipboard_read(term->clipboard_read_userdata, name,
                                      request->granted, &text);
    }
    if (result == TERM_CLIPBOARD_ALLOWED && text) {
        content.mime.ptr = (const uint8_t *)mime;
        content.mime.len = sizeof mime - 1;
        content.data.ptr = (const uint8_t *)text;
        content.data.len = strlen(text);
        reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_SUCCESS;
        reply.contents = &content;
        reply.contents_len = 1;
        reply.available = &content.mime;
        reply.available_len = 1;
    } else if (result == TERM_CLIPBOARD_UNSUPPORTED) {
        reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_UNSUPPORTED;
    } else {
        reply.result = GHOSTTY_CLIPBOARD_READ_RESULT_DENIED;
    }
    request->reply(request, &reply);
    SDL_free(text);
}

void term_set_clipboard_read(Term *term, TermClipboardReadFn read, void *userdata)
{
    if (!term)
        return;
    term->clipboard_read = read;
    term->clipboard_read_userdata = userdata;
}

bool term_set_scrollback_lines(Term *term, size_t lines)
{
    size_t unlimited = SIZE_MAX;

    if (!term || !term->handle)
        return false;
    /* A byte limit would otherwise silently truncate the requested lines. */
    return ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES,
                                &unlimited) == GHOSTTY_SUCCESS &&
           ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES,
                                &lines) == GHOSTTY_SUCCESS;
}

static void copy_ghostty_string(char *out, size_t capacity, GhosttyString in)
{
    size_t length = in.ptr ? in.len : 0;
    if (length >= capacity) {
        length = capacity - 1;
        /* Do not leave a partial UTF-8 sequence at the buffer boundary. */
        while (length > 0 && (in.ptr[length] & 0xc0) == 0x80)
            length--;
    }
    if (length)
        memcpy(out, in.ptr, length);
    out[length] = '\0';
}

static void on_desktop_notification(GhosttyTerminal terminal, void *userdata,
                                    const GhosttyTerminalDesktopNotification *event)
{
    Term *term = (Term *)userdata;
    TermNotification *item;
    unsigned index;

    (void)terminal;
    if (!term || !event || term->notification_count == TERM_NOTIFICATION_QUEUE)
        return;
    if (!term->notifications) {
        term->notifications = malloc(TERM_NOTIFICATION_QUEUE * sizeof *term->notifications);
        if (!term->notifications)
            return;
    }
    index = (term->notification_head + term->notification_count) % TERM_NOTIFICATION_QUEUE;
    item = &term->notifications[index];
    copy_ghostty_string(item->title, sizeof item->title, event->title);
    copy_ghostty_string(item->body, sizeof item->body, event->body);
    term->notification_count++;
}

bool term_take_notification(Term *term, TermNotification *out)
{
    if (!term || !out || term->notification_count == 0)
        return false;
    *out = term->notifications[term->notification_head];
    term->notification_head = (term->notification_head + 1) % TERM_NOTIFICATION_QUEUE;
    term->notification_count--;
    return true;
}

static void on_progress_report(GhosttyTerminal terminal, void *userdata,
                               const GhosttyTerminalProgressReport *event)
{
    Term *term = (Term *)userdata;
    (void)terminal;
    if (term && event) {
        term->progress = *event;
        term->progress_changed = true;
    }
}

/* IP-101: OSC 7501. The report and its strings only live for this call;
 * program_status copies and sanitises them. */
static void on_program_status(GhosttyTerminal terminal, void *userdata,
                              const GhosttyTerminalProgramStatus *report)
{
    Term *term = (Term *)userdata;

    (void)terminal;
    if (!term || !report)
        return;
    if (report->state == GHOSTTY_PROGRAM_STATUS_STATE_CLEAR) {
        if (program_status_clear(&term->program_status,
                                 (const char *)report->id.ptr, report->id.len))
            term->progress_changed = true;
        return;
    }
    if (program_status_put(&term->program_status,
                           (const char *)report->id.ptr, report->id.len,
                           (uint8_t)report->state, (uint8_t)report->kind,
                           report->progress,
                           (const char *)report->app.ptr, report->app.len,
                           (const char *)report->title.ptr, report->title.len,
                           (const char *)report->message.ptr, report->message.len,
                           SDL_GetTicks()))
        term->progress_changed = true;
}

bool term_effective_progress(const Term *term, GhosttyTerminalProgressState *state,
                             int8_t *progress)
{
    const ProgramStatus *ps;
    int top;

    if (!term)
        return false;
    if (term->progress.state != GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE) {
        *state = term->progress.state;
        *progress = term->progress.progress;
        return true;
    }
    ps = &term->program_status;
    top = program_status_top(ps);
    if (top < 0)
        return false;
    *progress = ps->records[top].progress;
    switch (ps->records[top].state) {
    case PROGRAM_STATUS_BLOCKED:
        *state = GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE;
        return true;
    case PROGRAM_STATUS_ERROR:
        *state = GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR;
        return true;
    case PROGRAM_STATUS_WORKING:
        *state = *progress >= 0 ? GHOSTTY_TERMINAL_PROGRESS_STATE_SET
                                : GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE;
        return true;
    default:
        return false;   /* done and idle show no progress */
    }
}

/* Kitty graphics accepts PNG payloads only when the embedder supplies a
 * decoder. SDL3 can read a PNG from a memory stream, so the terminal and the
 * app use one library for image data. The pixels are copied into a buffer
 * owned by libghostty's allocator, as the callback contract requires. */
static bool decode_png(void *userdata, const GhosttyAllocator *allocator,
                       const uint8_t *data, size_t data_len,
                       GhosttySysImage *out)
{
    SDL_IOStream *stream;
    SDL_Surface *surface;
    SDL_Surface *rgba;
    uint8_t *pixels;
    size_t length;
    int width;
    int height;
    int row;

    (void)userdata;
    if (!data || data_len == 0 || !out)
        return false;
    stream = SDL_IOFromConstMem(data, data_len);
    if (!stream)
        return false;
    surface = SDL_LoadPNG_IO(stream, true);
    if (!surface)
        return false;
    rgba = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
    width = surface->w;
    height = surface->h;
    SDL_DestroySurface(surface);
    if (!rgba || width <= 0 || height <= 0 ||
        (size_t)width > SIZE_MAX / 4 / (size_t)height) {
        SDL_DestroySurface(rgba);
        return false;
    }

    length = (size_t)width * (size_t)height * 4;
    pixels = ghostty_alloc(allocator, length);
    if (!pixels) {
        SDL_DestroySurface(rgba);
        return false;
    }
    for (row = 0; row < height; row++)
        memcpy(pixels + (size_t)row * (size_t)width * 4,
               (const uint8_t *)rgba->pixels + (size_t)row * rgba->pitch,
               (size_t)width * 4);
    SDL_DestroySurface(rgba);

    out->width = (uint32_t)width;
    out->height = (uint32_t)height;
    out->data = pixels;
    out->data_len = length;
    return true;
}

/* Process-global and not thread-safe, so install the PNG decoder before the
 * first terminal exists and never touch it again. */
static void ensure_sys(void)
{
    static bool installed;

    if (installed)
        return;
    installed = true;
    ghostty_sys_set(GHOSTTY_SYS_OPT_DECODE_PNG, GHOSTTY_CALLBACK(decode_png));
}

static _Atomic uint64_t next_image_cache_id;

/* Takes ownership of `handle` when supplied. */
static bool term_init_with_handle(Term *term, uint16_t columns, uint16_t rows,
                                  GhosttyTerminal handle)
{
    bool ok = false;
    uint64_t image_limit = TERM_IMAGE_STORAGE_LIMIT;
    bool image_file_medium = false;

    memset(term, 0, sizeof *term);
    term->columns = columns;
    term->rows = rows;
    term->grid_change_ms = SDL_GetTicks();
    ensure_sys();

    term->handle = handle;
    term->image_cache_id = ++next_image_cache_id;
    if (!handle && ghostty_terminal_new(NULL, &term->handle, columns, rows)
            != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_render_state_new(NULL, &term->render_state) != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_render_state_row_iterator_new(NULL, &term->row_iterator)
            != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_render_state_row_cells_new(NULL, &term->cell_iterator)
            != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_render_state_image_iterator_new(NULL, &term->image_iterator)
            != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_key_encoder_new(NULL, &term->key_encoder) != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_key_event_new(NULL, &term->key_event) != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_mouse_encoder_new(NULL, &term->mouse_encoder) != GHOSTTY_SUCCESS)
        goto done;
    if (ghostty_mouse_event_new(NULL, &term->mouse_event) != GHOSTTY_SUCCESS)
        goto done;
    term->mouse_size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);

    /* The only effect we act on so far is the window title; replies go
     * through the writer, which the app points at the pty. */
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_USERDATA, term);
    /* Kitty graphics are on by default. Keep a bounded store so a program
     * cannot fill memory with images, and let the app read them back. */
    ghostty_terminal_set(term->handle,
                         GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT,
                         &image_limit);
    /* Programs may embed image bytes, but must not make the terminal open
     * arbitrary files on their behalf. This is the library default too; set
     * it explicitly so a changed default cannot weaken us. */
    ghostty_terminal_set(term->handle,
                         GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_MEDIUM_FILE,
                         &image_file_medium);
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_BELL,
                         GHOSTTY_CALLBACK(on_bell));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_TITLE_CHANGED,
                         GHOSTTY_CALLBACK(on_title_changed));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_PWD_CHANGED,
                         GHOSTTY_CALLBACK(on_pwd_changed));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_SEMANTIC_PROMPT,
                         GHOSTTY_CALLBACK(on_semantic_prompt));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_RESET,
                         GHOSTTY_CALLBACK(on_reset));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_WRITE_PTY,
                         GHOSTTY_CALLBACK(on_write_pty));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_SIZE,
                         GHOSTTY_CALLBACK(on_size));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_CLIPBOARD_READ,
                         GHOSTTY_CALLBACK(on_clipboard_read));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_DESKTOP_NOTIFICATION,
                         GHOSTTY_CALLBACK(on_desktop_notification));
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_PROGRESS_REPORT,
                         GHOSTTY_CALLBACK(on_progress_report));
    /* Also makes the terminal answer the OSC 7501 support query. */
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS,
                         GHOSTTY_CALLBACK(on_program_status));
    /* Registering the clipboard callback lets kitty know it can answer. */
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_CLIPBOARD_WRITE,
                         GHOSTTY_CALLBACK(on_clipboard_write));
    ok = true;

done:
    if (!ok)
        term_free(term);
    return ok;
}

bool term_init(Term *term, uint16_t columns, uint16_t rows)
{
    return term_init_with_handle(term, columns, rows, NULL);
}

bool term_init_snapshot(Term *term, uint16_t columns, uint16_t rows,
                        const uint8_t *bytes, size_t length)
{
    GhosttySnapshotDecoder decoder = NULL;
    GhosttyTerminal handle = NULL;
    uint64_t image_limit = TERM_IMAGE_STORAGE_LIMIT;
    size_t continuation_limit = 1024u * 1024u;
    bool compress = true;
    uint64_t consumed = 0;

    ensure_sys();
    if (ghostty_snapshot_decoder_new_buf(NULL, &decoder, bytes, length) != GHOSTTY_SUCCESS)
        return false;
    bool ok = ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_KITTY_IMAGE_STORAGE_LIMIT,
                                            &image_limit) == GHOSTTY_SUCCESS &&
              ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_MAX_CONTINUATION_BYTES,
                                            &continuation_limit) == GHOSTTY_SUCCESS &&
              ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_COMPRESS_HISTORY,
                                            &compress) == GHOSTTY_SUCCESS &&
              ghostty_snapshot_decoder_decode(decoder, &handle) == GHOSTTY_SUCCESS &&
              ghostty_snapshot_decoder_get(decoder, GHOSTTY_SNAPSHOT_DECODER_DATA_SOURCE_OFFSET,
                                           &consumed) == GHOSTTY_SUCCESS && consumed == length;
    ghostty_snapshot_decoder_free(decoder);
    if (!ok) {
        ghostty_terminal_free(handle);
        return false;
    }
    return term_init_with_handle(term, columns, rows, handle);
}

void term_free(Term *term)
{
    /* The render state borrows the terminal, and the iterators borrow the
     * render state, so free in that order. */
    term_selection_drag_end(term);
    blocks_free(&term->blocks);
    ghostty_mouse_event_free(term->mouse_event);
    ghostty_mouse_encoder_free(term->mouse_encoder);
    ghostty_key_event_free(term->key_event);
    ghostty_key_encoder_free(term->key_encoder);
    ghostty_render_state_image_iterator_free(term->image_iterator);
    ghostty_render_state_row_cells_free(term->cell_iterator);
    ghostty_render_state_row_iterator_free(term->row_iterator);
    ghostty_render_state_free(term->render_state);
    ghostty_terminal_free(term->handle);
    free(term->notifications);
    free(term->user_vars);
    free(term->user_var_events);
    free(term->osc_scan_buf);
    program_status_free(&term->program_status);
    memset(term, 0, sizeof *term);
}

void term_set_colors(Term *term, const ColorScheme *scheme)
{
    GhosttyColorRgb palette[256];
    GhosttyColorRgb fg;
    GhosttyColorRgb bg;
    GhosttyColorRgb cursor;
    int i;

    if (!term || !term->handle || !scheme)
        return;

    fg.r = scheme->foreground.r;
    fg.g = scheme->foreground.g;
    fg.b = scheme->foreground.b;
    bg.r = scheme->background.r;
    bg.g = scheme->background.g;
    bg.b = scheme->background.b;
    cursor.r = scheme->cursor.r;
    cursor.g = scheme->cursor.g;
    cursor.b = scheme->cursor.b;

    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND,
                         &fg);
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND,
                         &bg);
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR,
                         &cursor);

    if (ghostty_terminal_get(term->handle,
                             GHOSTTY_TERMINAL_DATA_COLOR_PALETTE_DEFAULT,
                             palette) == GHOSTTY_SUCCESS) {
        for (i = 0; i < 16; i++) {
            palette[i].r = scheme->palette[i].r;
            palette[i].g = scheme->palette[i].g;
            palette[i].b = scheme->palette[i].b;
        }
        ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE,
                             &palette);
    }
}

static bool user_var_key_valid(const char *key, size_t len)
{
    size_t i;

    if (!key || len == 0 || len >= TERM_USER_VAR_KEY_MAX)
        return false;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)key[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok)
            return false;
    }
    return true;
}

static int base64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a') + 26;
    if (c >= '0' && c <= '9') return (int)(c - '0') + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static bool base64_decode_into(const char *src, size_t src_len,
                               char *dst, size_t dst_cap, size_t *out_len)
{
    size_t i = 0;
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;

    if (!dst || dst_cap == 0)
        return false;
    for (i = 0; i < src_len; i++) {
        unsigned char c = (unsigned char)src[i];
        int v;

        if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t')
            continue;
        v = base64_val(c);
        if (v < 0)
            return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            unsigned char byte;
            bits -= 8;
            byte = (unsigned char)((acc >> bits) & 0xFFu);
            if (byte == '\0')
                continue;
            if (o + 1 >= dst_cap)
                break;
            dst[o++] = (char)byte;
        }
    }
    dst[o] = '\0';
    if (out_len)
        *out_len = o;
    return true;
}

static void queue_user_var_event(Term *term, const char *key, const char *value)
{
    unsigned slot;
    TermUserVar *ev;

    if (!term->user_var_events) {
        term->user_var_events =
            (TermUserVar *)calloc(TERM_USER_VAR_EVENT_QUEUE,
                                  sizeof *term->user_var_events);
        if (!term->user_var_events)
            return;
    }
    if (term->user_var_event_count >= TERM_USER_VAR_EVENT_QUEUE) {
        term->user_var_event_head =
            (term->user_var_event_head + 1u) % TERM_USER_VAR_EVENT_QUEUE;
        term->user_var_event_count--;
    }
    slot = (term->user_var_event_head + term->user_var_event_count) %
           TERM_USER_VAR_EVENT_QUEUE;
    ev = &term->user_var_events[slot];
    SDL_strlcpy(ev->key, key, sizeof ev->key);
    SDL_strlcpy(ev->value, value ? value : "", sizeof ev->value);
    term->user_var_event_count++;
}

bool term_set_user_var(Term *term, const char *key, const char *value)
{
    size_t key_len;
    unsigned i;
    bool clearing;

    if (!term || !key)
        return false;
    key_len = strlen(key);
    if (!user_var_key_valid(key, key_len))
        return false;
    clearing = (!value || value[0] == '\0');

    if (!term->user_vars) {
        if (clearing)
            return true;
        term->user_vars =
            (TermUserVar *)calloc(TERM_USER_VARS_MAX, sizeof *term->user_vars);
        if (!term->user_vars)
            return false;
    }

    for (i = 0; i < term->user_var_count; i++) {
        if (strcmp(term->user_vars[i].key, key) == 0) {
            if (clearing) {
                for (; i + 1u < term->user_var_count; i++)
                    term->user_vars[i] = term->user_vars[i + 1u];
                term->user_var_count--;
                queue_user_var_event(term, key, "");
                return true;
            }
            if (strcmp(term->user_vars[i].value, value) == 0)
                return true;
            SDL_strlcpy(term->user_vars[i].value, value,
                        sizeof term->user_vars[i].value);
            queue_user_var_event(term, key, term->user_vars[i].value);
            return true;
        }
    }

    if (clearing)
        return true;
    if (term->user_var_count >= TERM_USER_VARS_MAX)
        return false;

    SDL_strlcpy(term->user_vars[term->user_var_count].key, key,
                sizeof term->user_vars[term->user_var_count].key);
    SDL_strlcpy(term->user_vars[term->user_var_count].value, value,
                sizeof term->user_vars[term->user_var_count].value);
    queue_user_var_event(term, key,
                         term->user_vars[term->user_var_count].value);
    term->user_var_count++;
    return true;
}

const char *term_get_user_var(const Term *term, const char *key)
{
    unsigned i;

    if (!term || !key || !term->user_vars)
        return NULL;
    for (i = 0; i < term->user_var_count; i++) {
        if (strcmp(term->user_vars[i].key, key) == 0)
            return term->user_vars[i].value;
    }
    return NULL;
}

unsigned term_user_var_count(const Term *term)
{
    return (term && term->user_vars) ? term->user_var_count : 0u;
}

const TermUserVar *term_user_var_at(const Term *term, unsigned index)
{
    if (!term || !term->user_vars || index >= term->user_var_count)
        return NULL;
    return &term->user_vars[index];
}

bool term_take_user_var_event(Term *term, TermUserVar *out)
{
    if (!term || !out || !term->user_var_events ||
        term->user_var_event_count == 0u)
        return false;
    *out = term->user_var_events[term->user_var_event_head];
    term->user_var_event_head =
        (term->user_var_event_head + 1u) % TERM_USER_VAR_EVENT_QUEUE;
    term->user_var_event_count--;
    return true;
}

/* Handle a completed OSC payload if it is iTerm2's 1337;SetUserVar=<k>=<b64>. */
static void handle_osc_payload(Term *term, const char *payload, size_t len)
{
    static const char prefix[] = "1337;SetUserVar=";
    const size_t prefix_len = sizeof prefix - 1u;
    const char *rest;
    size_t rest_len;
    const char *eq;
    size_t key_len;
    char key[TERM_USER_VAR_KEY_MAX];
    char val[TERM_USER_VAR_VAL_MAX];

    if (len <= prefix_len || memcmp(payload, prefix, prefix_len) != 0)
        return;
    rest = payload + prefix_len;
    rest_len = len - prefix_len;
    eq = (const char *)memchr(rest, '=', rest_len);
    if (!eq)
        return;
    key_len = (size_t)(eq - rest);
    if (!user_var_key_valid(rest, key_len))
        return;
    memcpy(key, rest, key_len);
    key[key_len] = '\0';

    if (!base64_decode_into(eq + 1, rest_len - key_len - 1u,
                            val, sizeof val, NULL))
        return;
    term_set_user_var(term, key, val);
}

/* Passive streaming OSC 1337 observer. Never mutates the stream passed to
 * libghostty-vt; only captures bounded OSC payloads for SetUserVar. */
static void scan_osc_user_vars(Term *term, const uint8_t *bytes, size_t length)
{
    enum {
        OSC_IDLE = 0,
        OSC_ESC  = 1,
        OSC_BODY = 2,
        OSC_BODY_ESC = 3
    };
    size_t i;

    for (i = 0; i < length; i++) {
        uint8_t b = bytes[i];
        switch (term->osc_scan_state) {
        case OSC_IDLE:
            if (b == 0x1Bu) {
                term->osc_scan_state = OSC_ESC;
            } else if (b == 0x9Du) {
                term->osc_scan_state = OSC_BODY;
                term->osc_scan_len = 0;
                term->osc_scan_overflow = false;
            }
            break;
        case OSC_ESC:
            if (b == ']') {
                term->osc_scan_state = OSC_BODY;
                term->osc_scan_len = 0;
                term->osc_scan_overflow = false;
            } else if (b != 0x1Bu) {
                term->osc_scan_state = OSC_IDLE;
            }
            break;
        case OSC_BODY:
            if (b == 0x07u || b == 0x9Cu) {
                if (!term->osc_scan_overflow && term->osc_scan_buf &&
                    term->osc_scan_len > 0) {
                    handle_osc_payload(term, term->osc_scan_buf,
                                       term->osc_scan_len);
                }
                term->osc_scan_state = OSC_IDLE;
                term->osc_scan_len = 0;
            } else if (b == 0x1Bu) {
                term->osc_scan_state = OSC_BODY_ESC;
            } else if (b == 0x18u || b == 0x1Au) {
                /* CAN / SUB cancel an escape sequence. */
                term->osc_scan_state = OSC_IDLE;
                term->osc_scan_len = 0;
            } else if (!term->osc_scan_overflow) {
                if (!term->osc_scan_buf) {
                    /* Only allocate once the payload starts with '1' (1337). */
                    if (term->osc_scan_len == 0 && b != '1') {
                        term->osc_scan_overflow = true;
                        break;
                    }
                    term->osc_scan_buf = (char *)malloc(TERM_OSC_SCAN_BUF_MAX);
                    if (!term->osc_scan_buf) {
                        term->osc_scan_overflow = true;
                        break;
                    }
                }
                if (term->osc_scan_len < TERM_OSC_SCAN_BUF_MAX) {
                    term->osc_scan_buf[term->osc_scan_len++] = (char)b;
                } else {
                    term->osc_scan_overflow = true;
                }
            }
            break;
        case OSC_BODY_ESC:
            if (b == '\\') {
                if (!term->osc_scan_overflow && term->osc_scan_buf &&
                    term->osc_scan_len > 0) {
                    handle_osc_payload(term, term->osc_scan_buf,
                                       term->osc_scan_len);
                }
                term->osc_scan_state = OSC_IDLE;
                term->osc_scan_len = 0;
            } else if (b == ']') {
                term->osc_scan_state = OSC_BODY;
                term->osc_scan_len = 0;
                term->osc_scan_overflow = false;
            } else {
                term->osc_scan_state = OSC_IDLE;
                term->osc_scan_len = 0;
            }
            break;
        default:
            term->osc_scan_state = OSC_IDLE;
            break;
        }
    }
}

void term_write(Term *term, const void *data, size_t length)
{
    if (!term->handle || length == 0)
        return;
    term->grid_change_ms = SDL_GetTicks();
    scan_osc_user_vars(term, (const uint8_t *)data, length);
    ghostty_terminal_vt_write(term->handle, (const uint8_t *)data, length);
}

bool term_animation_tick(Term *term, uint64_t now_ms, uint64_t *next_ms)
{
    GhosttyKittyGraphics graphics = NULL;
    uint64_t generation = 0;

    if (!term || !term->handle || !next_ms)
        return false;
    if (ghostty_terminal_get(term->handle,
                             GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS,
                             &graphics) != GHOSTTY_SUCCESS || !graphics)
        return false;
    if (ghostty_kitty_graphics_get(graphics,
                                   GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION,
                                   &generation) != GHOSTTY_SUCCESS ||
        generation == 0)
        return false;
    return ghostty_kitty_graphics_animation_tick(graphics, now_ms, next_ms)
           == GHOSTTY_SUCCESS;
}

const char *term_pwd(const Term *term)
{
    return term && term->pwd[0] ? term->pwd : NULL;
}

void term_resize(Term *term, uint16_t columns, uint16_t rows,
                 uint32_t cell_width, uint32_t cell_height)
{
    if (!term->handle)
        return;
    term->columns = columns;
    term->rows = rows;
    term->cell_width = cell_width;
    term->cell_height = cell_height;
    ghostty_terminal_resize(term->handle, columns, rows, cell_width,
                            cell_height);
}

size_t term_encode_key(Term *term, GhosttyKeyAction action, GhosttyKey key,
                       GhosttyMods modifiers, uint32_t unshifted_codepoint,
                       uint8_t *buffer, size_t capacity)
{
    size_t byte_count = 0;

    if (!term->key_encoder)
        return 0;

    /* The encoder follows the modes the program set (cursor keys, keypad,
     * kitty keyboard protocol, ...), so refresh it before every key. */
    ghostty_key_encoder_set_from_terminal(term->key_encoder, term->handle);

    ghostty_key_event_set_action(term->key_event, action);
    ghostty_key_event_set_key(term->key_event, key);
    ghostty_key_event_set_mods(term->key_event, modifiers);
    /* Plain text arrives as SDL_EVENT_TEXT_INPUT, not on the key event, so
     * there is no UTF-8 here. The unshifted codepoint (layout dependent,
     * e.g. 'a' for the A key) is what makes Ctrl+letter encode as
     * 0x01-0x1a. */
    ghostty_key_event_set_utf8(term->key_event, (GhosttyString){ 0 });
    ghostty_key_event_set_unshifted_codepoint(term->key_event,
                                              unshifted_codepoint);

    if (ghostty_key_encoder_encode(term->key_encoder, term->key_event,
                                   buffer, capacity, &byte_count)
            != GHOSTTY_SUCCESS)
        return 0;
    return byte_count;
}

/* The clipboard text handed to ghostty_terminal_paste is streamed through
 * this reader; the library asks for it once. */
typedef struct PasteText {
    const char *data;
    size_t      length;
} PasteText;

static bool paste_write(void *userdata, GhosttyString mime,
                        GhosttyWriter writer)
{
    const PasteText *text = (const PasteText *)userdata;

    (void)mime;
    if (text->length == 0)
        return true;
    return writer.write(writer.userdata, (const uint8_t *)text->data,
                        text->length);
}

bool term_paste(Term *term, const char *text, size_t length,
                bool allow_unsafe, bool *rejected)
{
    GhosttyPaste  paste = GHOSTTY_INIT_SIZED(GhosttyPaste);
    GhosttyString mime;
    PasteText     source;
    GhosttyResult result;
    bool          pasted = false;

    if (rejected)
        *rejected = false;
    if (!term->handle || !term->writer || !text || length == 0)
        return false;

    mime.ptr = (const uint8_t *)"text/plain";
    mime.len = 10;
    source.data = text;
    source.length = length;

    paste.location = GHOSTTY_CLIPBOARD_LOCATION_STANDARD;
    paste.source = GHOSTTY_PASTE_SOURCE_CLIPBOARD;
    paste.mimes = &mime;
    paste.mimes_len = 1;
    paste.reader.read = paste_write;
    paste.reader.userdata = &source;
    paste.allow_unsafe = allow_unsafe;

    result = ghostty_terminal_paste(term->handle, &paste, &pasted);
    if (result == GHOSTTY_REJECTED) {
        if (rejected)
            *rejected = true;
        return false;
    }
    return result == GHOSTTY_SUCCESS && pasted;
}

/* ------------------------------------------------------------------------- */
/* Mouse reporting                                                            */
/* ------------------------------------------------------------------------- */

/* The encoder turns surface-space pixels into the cell coordinates a
 * program expects, so it has to know where the grid is. Cell size is the
 * one term_resize already keeps. */
void term_set_geometry(Term *term, uint32_t screen_width,
                       uint32_t screen_height, uint32_t padding_left,
                       uint32_t padding_top, uint32_t padding_right,
                       uint32_t padding_bottom)
{
    if (!term->mouse_encoder)
        return;

    term->mouse_size.screen_width = screen_width;
    term->mouse_size.screen_height = screen_height;
    term->mouse_size.cell_width = term->cell_width > 0 ? term->cell_width : 1;
    term->mouse_size.cell_height =
        term->cell_height > 0 ? term->cell_height : 1;
    term->mouse_size.padding_left = padding_left;
    term->mouse_size.padding_top = padding_top;
    term->mouse_size.padding_right = padding_right;
    term->mouse_size.padding_bottom = padding_bottom;

    ghostty_mouse_encoder_set(term->mouse_encoder,
                              GHOSTTY_MOUSE_ENCODER_OPT_SIZE,
                              &term->mouse_size);
}

/* Whether a button is held changes what a motion event means (a drag is
 * reported, a hover only under any-event tracking), so the encoder has to
 * be told. Letting go also clears the last-cell deduplication. */
void term_set_mouse_button(Term *term, bool pressed)
{
    if (!term->mouse_encoder)
        return;
    ghostty_mouse_encoder_set(term->mouse_encoder,
                              GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED,
                              &pressed);
    if (!pressed)
        ghostty_mouse_encoder_reset(term->mouse_encoder);
}

size_t term_encode_mouse(Term *term, GhosttyMouseAction action,
                         GhosttyMouseButton button, GhosttyMods modifiers,
                         float x, float y, uint8_t *buffer, size_t capacity)
{
    GhosttyMousePosition position;
    size_t byte_count = 0;

    if (!term->mouse_encoder || !term->mouse_event)
        return 0;

    /* Tracking mode and output format belong to the program: set them from
     * the terminal before every event, the same way the key encoder is
     * refreshed. */
    ghostty_mouse_encoder_set_from_terminal(term->mouse_encoder,
                                            term->handle);

    if (ghostty_mouse_event_set_action(term->mouse_event, action)
            != GHOSTTY_SUCCESS)
        return 0;
    if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN)
        ghostty_mouse_event_clear_button(term->mouse_event);
    else if (ghostty_mouse_event_set_button(term->mouse_event, button)
                 != GHOSTTY_SUCCESS)
        return 0;
    ghostty_mouse_event_set_mods(term->mouse_event, modifiers);

    position.x = x;
    position.y = y;
    ghostty_mouse_event_set_position(term->mouse_event, position);

    if (ghostty_mouse_encoder_encode(term->mouse_encoder, term->mouse_event,
                                     buffer, capacity, &byte_count)
            != GHOSTTY_SUCCESS)
        return 0;
    return byte_count;
}

bool term_mouse_tracking(Term *term)
{
    bool tracking = false;

    if (!term->handle)
        return false;
    if (ghostty_terminal_get(term->handle,
                             GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING,
                             &tracking) != GHOSTTY_SUCCESS)
        return false;
    return tracking;
}

bool term_mouse_shape(Term *term, GhosttyMouseShape *out_shape)
{
    GhosttyMouseShape shape = GHOSTTY_MOUSE_SHAPE_DEFAULT;

    if (!term->handle || !out_shape)
        return false;
    if (ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_MOUSE_SHAPE,
                             &shape) != GHOSTTY_SUCCESS)
        return false;
    *out_shape = shape;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Focus reporting                                                            */
/* ------------------------------------------------------------------------- */

bool term_focus_reporting(Term *term)
{
    GhosttyTerminalModeConfig config;

    if (!term->handle)
        return false;
    config.mode = GHOSTTY_MODE_FOCUS_EVENT;
    config.value = false;
    if (ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_MODE,
                             &config) != GHOSTTY_SUCCESS)
        return false;
    return config.value;
}

bool term_cursor_visible(const Term *term)
{
    GhosttyTerminalModeConfig config;

    if (!term || !term->handle)
        return true;
    config.mode = GHOSTTY_MODE_CURSOR_VISIBLE;
    config.value = true;
    if (ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_MODE,
                             &config) != GHOSTTY_SUCCESS)
        return true;
    return config.value;
}

bool term_synchronized_output(const Term *term)
{
    GhosttyTerminalModeConfig config;

    if (!term || !term->handle)
        return false;
    config.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
    config.value = false;
    if (ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_MODE,
                             &config) != GHOSTTY_SUCCESS)
        return false;
    return config.value;
}

bool term_bracketed_paste(const Term *term)
{
    GhosttyTerminalModeConfig config;

    if (!term || !term->handle)
        return false;
    config.mode = GHOSTTY_MODE_BRACKETED_PASTE;
    config.value = false;
    if (ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_MODE,
                             &config) != GHOSTTY_SUCCESS)
        return false;
    return config.value;
}

size_t term_encode_focus(Term *term, bool gained, uint8_t *buffer,
                         size_t capacity)
{
    size_t written = 0;

    (void)term;
    if (ghostty_focus_encode(gained ? GHOSTTY_FOCUS_GAINED
                                    : GHOSTTY_FOCUS_LOST,
                             buffer, capacity, &written) != GHOSTTY_SUCCESS)
        return 0;
    return written;
}

/* ------------------------------------------------------------------------- */
/* Scrollback                                                                 */
/* ------------------------------------------------------------------------- */

static void scroll_viewport(Term *term, GhosttyTerminalScrollViewport scroll)
{
    if (!term->handle)
        return;
    ghostty_terminal_scroll_viewport(term->handle, scroll);
}

void term_scroll_rows(Term *term, intptr_t delta)
{
    GhosttyTerminalScrollViewport scroll = { 0 };

    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
    scroll.value.delta = delta;
    scroll_viewport(term, scroll);
}

void term_scroll_top(Term *term)
{
    GhosttyTerminalScrollViewport scroll = { 0 };

    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_TOP;
    scroll_viewport(term, scroll);
}

void term_scroll_bottom(Term *term)
{
    GhosttyTerminalScrollViewport scroll = { 0 };

    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
    scroll_viewport(term, scroll);
}

void term_scroll_row(Term *term, uint32_t row)
{
    GhosttyTerminalScrollViewport scroll = { 0 };

    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
    scroll.value.row = (size_t)row;
    scroll_viewport(term, scroll);
}

bool term_alternate_screen(Term *term)
{
    GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;

    if (!term->handle)
        return false;
    (void)ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
    return screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
}

void term_scroll_prompt(Term *term, intptr_t delta)
{
    GhosttyTerminalScrollViewport scroll = { 0 };

    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA_PROMPT;
    scroll.value.delta_prompt = delta;
    scroll_viewport(term, scroll);
}

static bool install_selection(Term *term, const GhosttySelection *selection);

static bool screen_ref(Term *term, int x, uint64_t y, GhosttyGridRef *out_ref)
{
    GhosttyPoint point = { 0 };

    if (!term->handle || x < 0 || y > UINT32_MAX)
        return false;
    point.tag = GHOSTTY_POINT_TAG_SCREEN;
    point.value.coordinate.x = (uint16_t)x;
    point.value.coordinate.y = (uint32_t)y;
    return ghostty_terminal_grid_ref(term->handle, point, out_ref) == GHOSTTY_SUCCESS;
}

bool term_selection_screen(Term *term, int ax, uint64_t ay, int fx, uint64_t fy,
                           bool rectangle)
{
    GhosttySelection selection = { 0 };

    if (!screen_ref(term, ax, ay, &selection.start) ||
        !screen_ref(term, fx, fy, &selection.end))
        return false;
    selection.rectangle = rectangle;
    return install_selection(term, &selection);
}

int term_screen_row_cells(Term *term, uint64_t y, uint32_t *cells, int max, bool *wraps)
{
    int n = 0;

    if (wraps)
        *wraps = false;
    for (int x = 0; x < term->columns && x < max; x++) {
        GhosttyGridRef ref = { 0 };
        GhosttyCell cell;
        uint32_t cp = 0;

        if (!screen_ref(term, x, y, &ref))
            return n;
        if (x == 0 && wraps) {
            GhosttyRow row;
            bool wrap = false;

            if (ghostty_grid_ref_row(&ref, &row) == GHOSTTY_SUCCESS &&
                ghostty_row_get(row, GHOSTTY_ROW_DATA_WRAP, &wrap) == GHOSTTY_SUCCESS)
                *wraps = wrap;
        }
        if (ghostty_grid_ref_cell(&ref, &cell) == GHOSTTY_SUCCESS)
            (void)ghostty_cell_get(cell, GHOSTTY_CELL_DATA_CODEPOINT, &cp);
        cells[n++] = cp;
    }
    return n;
}

bool term_screen_ref(Term *term, int x, uint64_t y, GhosttyGridRef *out_ref)
{
    return screen_ref(term, x, y, out_ref);
}

size_t term_utf8_encode(uint32_t cp, char *out)
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        if (cp >= 0xD800 && cp <= 0xDFFF)
            return 0;
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

char *term_screen_range_text(Term *term, uint64_t first_y, int first_x, uint64_t last_y,
                             size_t max_bytes)
{
    size_t cap = 4096, len = 0;
    char *out = (char *)malloc(cap);

    if (!out)
        return NULL;
    for (uint64_t y = first_y; y <= last_y && len < max_bytes; y++) {
        size_t row_start = len, row_end;
        bool wraps = false;

        for (int x = y == first_y ? first_x : 0; x < term->columns; x++) {
            GhosttyGridRef ref = { 0 };
            GhosttyCell cell;
            GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
            uint32_t graphemes[16];
            size_t count = 0;
            uint32_t cp = 0;

            if (!screen_ref(term, x, y, &ref) ||
                ghostty_grid_ref_cell(&ref, &cell) != GHOSTTY_SUCCESS)
                break;
            if (x == 0 || (y == first_y && x == first_x)) {
                GhosttyRow row;
                bool wrap = false;

                if (ghostty_grid_ref_row(&ref, &row) == GHOSTTY_SUCCESS &&
                    ghostty_row_get(row, GHOSTTY_ROW_DATA_WRAP, &wrap) == GHOSTTY_SUCCESS)
                    wraps = wrap;
            }
            (void)ghostty_cell_get(cell, GHOSTTY_CELL_DATA_WIDE, &wide);
            if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL || wide == GHOSTTY_CELL_WIDE_SPACER_HEAD)
                continue;
            (void)ghostty_cell_get(cell, GHOSTTY_CELL_DATA_CODEPOINT, &cp);
            if (cp == 0) {
                graphemes[0] = ' ';
                count = 1;
            } else if (ghostty_grid_ref_graphemes(&ref, graphemes, 16, &count) != GHOSTTY_SUCCESS ||
                       count == 0) {
                graphemes[0] = cp;
                count = 1;
            }
            for (size_t i = 0; i < count; i++) {
                if (len + 8 >= cap) {
                    char *grown = (char *)realloc(out, cap * 2);
                    if (!grown) {
                        free(out);
                        return NULL;
                    }
                    out = grown;
                    cap *= 2;
                }
                len += term_utf8_encode(graphemes[i], out + len);
            }
        }
        /* Trailing blanks are padding, unless the row wraps on. */
        row_end = len;
        if (!wraps)
            while (row_end > row_start && out[row_end - 1] == ' ')
                row_end--;
        len = row_end;
        if (!wraps && y < last_y) {
            if (len + 2 >= cap) {
                char *grown = (char *)realloc(out, cap * 2);
                if (!grown) {
                    free(out);
                    return NULL;
                }
                out = grown;
                cap *= 2;
            }
            out[len++] = '\n';
        }
    }
    while (len > 0 && out[len - 1] == '\n')
        len--;
    if (len > max_bytes) {
        len = max_bytes;
        while (len > 0 && ((unsigned char)out[len] & 0xC0) == 0x80)
            len--;
    }
    out[len] = '\0';
    return out;
}

bool term_viewport_at_bottom(Term *term)
{
    bool active = true;

    if (!term->handle)
        return true;
    if (ghostty_terminal_get(term->handle,
                             GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE,
                             &active) != GHOSTTY_SUCCESS)
        return true;
    return active;
}

char *term_current_input(Term *term, size_t max_bytes)
{
    Block *block = term ? blocks_newest(&term->blocks, 0) : nullptr;
    GhosttyTerminalScrollbar bar = { 0 };
    uint64_t iy = 0;
    int ix = 0;
    char *text;
    size_t n;

    if (!block || block->state != BLOCK_INPUT || !blocks_ref_point(block->input, &ix, &iy) ||
        !term_scrollbar(term, &bar) || bar.total == 0 || iy >= bar.total)
        return nullptr;
    text = term_screen_range_text(term, iy, ix, bar.total - 1, max_bytes);
    if (!text)
        return nullptr;
    n = strlen(text);
    while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\n'))
        text[--n] = '\0';
    return text;
}

bool term_scrollbar(Term *term, GhosttyTerminalScrollbar *out)
{
    if (!term->handle || !out)
        return false;
    return ghostty_terminal_get(term->handle,
                                GHOSTTY_TERMINAL_DATA_SCROLLBAR,
                                out) == GHOSTTY_SUCCESS;
}

/* ------------------------------------------------------------------------- */
/* Selection                                                                  */
/* ------------------------------------------------------------------------- */

/*
 * Grid references are snapshots: they are only valid until the next call
 * that changes the terminal. So every gesture resolves fresh viewport
 * points here and nothing is cached; a selection that has to survive new
 * output is rebuilt by the caller.
 */

static bool viewport_ref(Term *term, int x, int y, GhosttyGridRef *out_ref)
{
    GhosttyPoint point = { 0 };

    if (!term->handle || x < 0 || y < 0)
        return false;
    point.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    point.value.coordinate.x = (uint16_t)x;
    point.value.coordinate.y = (uint32_t)y;

    return ghostty_terminal_grid_ref(term->handle, point, out_ref)
           == GHOSTTY_SUCCESS;
}

static bool install_selection(Term *term, const GhosttySelection *selection)
{
    if (!term->handle)
        return false;
    return ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_SELECTION,
                                selection) == GHOSTTY_SUCCESS;
}

void term_selection_clear(Term *term)
{
    if (!term->handle)
        return;
    ghostty_terminal_set(term->handle, GHOSTTY_TERMINAL_OPT_SELECTION, NULL);
}

bool term_selection_cells(Term *term, int start_x, int start_y, int end_x,
                          int end_y, bool rectangle)
{
    GhosttySelection selection = { 0 };

    if (!viewport_ref(term, start_x, start_y, &selection.start) ||
        !viewport_ref(term, end_x, end_y, &selection.end))
        return false;
    selection.rectangle = rectangle;
    return install_selection(term, &selection);
}

bool term_selection_word(Term *term, int x, int y)
{
    GhosttyTerminalSelectWordOptions options =
        GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
    GhosttySelection selection = { 0 };

    if (!viewport_ref(term, x, y, &options.ref))
        return false;
    if (ghostty_terminal_select_word(term->handle, &options, &selection)
            != GHOSTTY_SUCCESS)
        return false;
    return install_selection(term, &selection);
}

/* The word range under an anchor and the drag point. Asking for the
 * nearest word between the two instead of only the one under the pointer
 * is what keeps a word drag from collapsing when the pointer passes
 * between words. */
bool term_selection_word_between(Term *term, int x1, int y1, int x2, int y2)
{
    GhosttyTerminalSelectWordBetweenOptions options =
        GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordBetweenOptions);
    GhosttySelection selection = { 0 };

    if (!viewport_ref(term, x1, y1, &options.start) ||
        !viewport_ref(term, x2, y2, &options.end))
        return false;
    if (ghostty_terminal_select_word_between(term->handle, &options,
                                             &selection) != GHOSTTY_SUCCESS)
        return false;
    return install_selection(term, &selection);
}

bool term_selection_line(Term *term, int x, int y)
{
    GhosttyTerminalSelectLineOptions options =
        GHOSTTY_INIT_SIZED(GhosttyTerminalSelectLineOptions);
    GhosttySelection selection = { 0 };

    if (!viewport_ref(term, x, y, &options.ref))
        return false;
    if (ghostty_terminal_select_line(term->handle, &options, &selection)
            != GHOSTTY_SUCCESS)
        return false;
    return install_selection(term, &selection);
}

/* ------------------------------------------------------------------------- */
/* A drag in progress                                                         */
/* ------------------------------------------------------------------------- */

/* Create the tracked anchor for a fresh gesture. Nothing is selected yet: a
 * press that never moves should only clear, so the app decides when the
 * first range appears. */
bool term_selection_drag_start(Term *term, int x, int y)
{
    GhosttyPoint point = { 0 };

    if (!term->handle || x < 0 || y < 0)
        return false;
    term_selection_drag_end(term);

    point.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    point.value.coordinate.x = (uint16_t)x;
    point.value.coordinate.y = (uint32_t)y;
    return ghostty_terminal_grid_ref_track(term->handle, point,
                                           &term->drag_anchor)
           == GHOSTTY_SUCCESS;
}

/* Cells from the anchor to the focus. The anchor comes from the tracked
 * reference, so output arriving mid-drag moves it with the text; the focus
 * is the cell under the pointer, which is exactly what the user sees. */
bool term_selection_drag_cells(Term *term, int focus_x, int focus_y,
                               bool rectangle)
{
    GhosttySelection selection = { 0 };

    if (!term->drag_anchor ||
        ghostty_tracked_grid_ref_snapshot(term->drag_anchor,
                                          &selection.start) != GHOSTTY_SUCCESS)
        return false;
    if (!viewport_ref(term, focus_x, focus_y, &selection.end))
        return false;
    selection.rectangle = rectangle;
    return install_selection(term, &selection);
}

/* The nearest word between the anchor's current cell and the pointer's. */
bool term_selection_drag_words(Term *term, int focus_x, int focus_y)
{
    GhosttyTerminalSelectWordBetweenOptions options =
        GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordBetweenOptions);
    GhosttyPointCoordinate anchor;
    GhosttySelection selection = { 0 };

    if (!term->drag_anchor ||
        ghostty_tracked_grid_ref_point(term->drag_anchor,
                                       GHOSTTY_POINT_TAG_VIEWPORT,
                                       &anchor) != GHOSTTY_SUCCESS)
        return false;
    if (!viewport_ref(term, (int)anchor.x, (int)anchor.y, &options.start) ||
        !viewport_ref(term, focus_x, focus_y, &options.end))
        return false;
    if (ghostty_terminal_select_word_between(term->handle, &options,
                                             &selection) != GHOSTTY_SUCCESS)
        return false;
    return install_selection(term, &selection);
}

/* The whole line the anchor sits on, wherever that line has moved to. */
bool term_selection_drag_line(Term *term)
{
    GhosttyTerminalSelectLineOptions options =
        GHOSTTY_INIT_SIZED(GhosttyTerminalSelectLineOptions);
    GhosttyPointCoordinate anchor;
    GhosttySelection selection = { 0 };

    if (!term->drag_anchor ||
        ghostty_tracked_grid_ref_point(term->drag_anchor,
                                       GHOSTTY_POINT_TAG_VIEWPORT,
                                       &anchor) != GHOSTTY_SUCCESS)
        return false;
    if (!viewport_ref(term, (int)anchor.x, (int)anchor.y, &options.ref))
        return false;
    if (ghostty_terminal_select_line(term->handle, &options, &selection)
            != GHOSTTY_SUCCESS)
        return false;
    return install_selection(term, &selection);
}

/* The gesture is over. The selection itself stays: the terminal owns its
 * own tracked copy of it. */
void term_selection_drag_end(Term *term)
{
    if (!term || !term->drag_anchor)
        return;
    ghostty_tracked_grid_ref_free(term->drag_anchor);
    term->drag_anchor = NULL;
}

bool term_selection_has(Term *term)
{
    GhosttySelection selection = { 0 };

    if (!term->handle)
        return false;
    return ghostty_terminal_get(term->handle,
                                GHOSTTY_TERMINAL_DATA_SELECTION,
                                &selection) == GHOSTTY_SUCCESS;
}

char *term_selection_text(Term *term, size_t *out_length)
{
    GhosttySelection selection = { 0 };
    GhosttyFormatter formatter = NULL;
    GhosttyFormatterFormat emit = GHOSTTY_FORMATTER_FORMAT_PLAIN;
    bool trim = true;
    uint8_t *buffer = NULL;
    size_t length = 0;
    char *text;

    if (out_length)
        *out_length = 0;
    if (!term->handle)
        return NULL;
    if (ghostty_terminal_get(term->handle,
                             GHOSTTY_TERMINAL_DATA_SELECTION,
                             &selection) != GHOSTTY_SUCCESS)
        return NULL;

    /* The formatter reads the terminal's own selection, so a wrapped line
     * comes out as the rows the user saw, without the padding. */
    if (ghostty_formatter_terminal_new(NULL, &formatter, term->handle)
            != GHOSTTY_SUCCESS)
        return NULL;
    if (ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_EMIT, &emit)
            != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_TRIM, &trim)
            != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION,
                              &selection) != GHOSTTY_SUCCESS ||
        ghostty_formatter_format_alloc(formatter, NULL, &buffer, &length)
            != GHOSTTY_SUCCESS) {
        ghostty_formatter_free(formatter);
        return NULL;
    }
    ghostty_formatter_free(formatter);

    text = (char *)malloc(length + 1);
    if (!text) {
        ghostty_free(NULL, buffer, length);
        return NULL;
    }
    if (length > 0)
        memcpy(text, buffer, length);
    text[length] = '\0';
    ghostty_free(NULL, buffer, length);

    if (out_length)
        *out_length = length;
    if (length == 0) {
        free(text);
        return NULL;
    }
    return text;
}

static char *format_terminal(Term *term, const GhosttySelection *selection,
                             GhosttyFormatterFormat emit, size_t *out_length)
{
    GhosttyFormatter formatter = NULL;
    bool trim = true;
    uint8_t *buffer = NULL;
    size_t length = 0;
    char *text;

    if (out_length)
        *out_length = 0;
    if (!term || !term->handle)
        return NULL;
    if (ghostty_formatter_terminal_new(NULL, &formatter, term->handle)
            != GHOSTTY_SUCCESS)
        return NULL;
    if (ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_EMIT, &emit)
            != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_TRIM, &trim)
            != GHOSTTY_SUCCESS ||
        (selection &&
         ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION,
                               selection) != GHOSTTY_SUCCESS) ||
        ghostty_formatter_format_alloc(formatter, NULL, &buffer, &length)
            != GHOSTTY_SUCCESS) {
        ghostty_formatter_free(formatter);
        return NULL;
    }
    ghostty_formatter_free(formatter);

    text = (char *)malloc(length + 1u);
    if (!text) {
        ghostty_free(NULL, buffer, length);
        return NULL;
    }
    if (length > 0)
        memcpy(text, buffer, length);
    text[length] = '\0';
    ghostty_free(NULL, buffer, length);

    if (out_length)
        *out_length = length;
    return text;
}

static char *format_terminal_text(Term *term, const GhosttySelection *selection,
                                  size_t *out_length)
{
    return format_terminal(term, selection, GHOSTTY_FORMATTER_FORMAT_PLAIN,
                           out_length);
}

char *term_visible_text(Term *term, size_t *out_length)
{
    GhosttySelection selection = { 0 };

    if (out_length)
        *out_length = 0;
    if (!term || !term->handle || term->columns == 0 || term->rows == 0)
        return NULL;
    if (!viewport_ref(term, 0, 0, &selection.start) ||
        !viewport_ref(term, (int)term->columns - 1, (int)term->rows - 1,
                      &selection.end))
        return NULL;
    selection.rectangle = false;
    return format_terminal_text(term, &selection, out_length);
}

char *term_screen_text(Term *term, int max_lines, size_t *out_length)
{
    size_t length = 0;
    char *text = format_terminal_text(term, NULL, &length);

    if (!text)
        return NULL;
    if (max_lines > 0 && length > 0) {
        int lines = 0;
        size_t pos = length;
        /* Ignore a single trailing newline when counting lines. */
        if (pos > 0 && text[pos - 1] == '\n')
            pos--;
        while (pos > 0) {
            pos--;
            if (text[pos] == '\n') {
                lines++;
                if (lines >= max_lines) {
                    pos++;
                    break;
                }
            }
        }
        if (pos > 0) {
            size_t tail_len = length - pos;
            memmove(text, text + pos, tail_len + 1u);
            length = tail_len;
        }
    }
    if (out_length)
        *out_length = length;
    return text;
}

char *term_export(Term *term, TermExportScope scope, bool html,
                  size_t *out_length)
{
    GhosttySelection selection = { 0 };
    const GhosttySelection *range = NULL;
    GhosttyFormatterFormat emit = html ? GHOSTTY_FORMATTER_FORMAT_HTML
                                       : GHOSTTY_FORMATTER_FORMAT_PLAIN;
    size_t length = 0;
    char *out;

    if (out_length)
        *out_length = 0;
    if (!term || !term->handle)
        return NULL;
    switch (scope) {
    case TERM_EXPORT_ALL:
        break;
    case TERM_EXPORT_VISIBLE:
        if (term->columns == 0 || term->rows == 0 ||
            !viewport_ref(term, 0, 0, &selection.start) ||
            !viewport_ref(term, (int)term->columns - 1, (int)term->rows - 1,
                          &selection.end))
            return NULL;
        range = &selection;
        break;
    case TERM_EXPORT_SELECTION:
        if (ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_SELECTION,
                                 &selection) != GHOSTTY_SUCCESS)
            return NULL;
        range = &selection;
        break;
    default:
        return NULL;
    }
    out = format_terminal(term, range, emit, &length);
    if (out && length == 0) {
        free(out);
        return NULL;
    }
    if (out_length && out)
        *out_length = length;
    return out;
}

bool term_export_colors(Term *term, uint8_t foreground[3], uint8_t background[3])
{
    GhosttyColorRgb fg = { 0 }, bg = { 0 };

    if (!term || !term->handle ||
        ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_COLOR_FOREGROUND,
                             &fg) != GHOSTTY_SUCCESS ||
        ghostty_terminal_get(term->handle, GHOSTTY_TERMINAL_DATA_COLOR_BACKGROUND,
                             &bg) != GHOSTTY_SUCCESS)
        return false;
    foreground[0] = fg.r; foreground[1] = fg.g; foreground[2] = fg.b;
    background[0] = bg.r; background[1] = bg.g; background[2] = bg.b;
    return true;
}
