/*
 * termica - the ConPTY side. See pty.h.
 *
 * The shape of the thing:
 *
 *   main thread                 reader thread
 *   -----------                 -------------
 *   pty_write  --> input pipe
 *   pty_read   <-- ring  <--    ReadFile(output pipe)
 *                     \---->   notify (SDL_PushEvent)
 *
 * The ring is bounded; when it is full the reader waits, which stalls
 * conhost, which stalls the program. That is the backpressure a terminal
 * wants: a program that floods the screen slows down instead of growing
 * the terminal's memory without limit.
 *
 * Which ConPTY: a conpty.dll with OpenConsole.exe beside termica.exe wins
 * over the one in kernel32. The inbox host consumes APC sequences on output,
 * so Kitty graphics never reach the parser; OpenConsole 1.22 and later
 * relays them verbatim. Both hosts eat APC strings on input, so APC replies
 * travel as win32-input-mode key events instead (pty_encode_reply).
 */

#include "pty.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

/* CreatePseudoConsole and PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE are gated
 * behind the Windows 10 RS5 SDK level. The default _WIN32_WINNT in MinGW is
 * Windows 7, so ask for the version whose headers declare them. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006  /* NTDDI_WIN10_RS5 */
#endif

#include <windows.h>
#include <tlhelp32.h>

/* 1 MiB of pending output. Absorbs fast bursts without stalling conhost
 * on every UI frame while still bounding memory if the UI thread pauses. */
#define PTY_RING_BYTES (1024u * 1024u)
#define PTY_READ_CHUNK 32768

/* Retry cancellation if shutdown raced with a worker submitting pipe I/O. */
#define PTY_CANCEL_INTERVAL_MS 10
#define PTY_EXIT_TIMEOUT_MS 3000

/* The three pseudoconsole entry points, from the bundled conpty.dll when it
 * and OpenConsole.exe sit beside the executable, else from kernel32. An HPCON
 * must go back to the module that made it, so all three come from one. */
typedef HRESULT (WINAPI *PtyCreateFn)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
typedef HRESULT (WINAPI *PtyResizeFn)(HPCON, COORD);
typedef void (WINAPI *PtyCloseFn)(HPCON);

static struct {
    PtyCreateFn create;
    PtyResizeFn resize;
    PtyCloseFn  close;
    bool        bundled;
} conpty_api;
static INIT_ONCE conpty_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK conpty_load(PINIT_ONCE once, PVOID parameter,
                                 PVOID *context)
{
    wchar_t path[1024];
    DWORD   length;
    wchar_t *slash;
    HMODULE module;

    (void)once;
    (void)parameter;
    (void)context;
    conpty_api.create = CreatePseudoConsole;
    conpty_api.resize = ResizePseudoConsole;
    conpty_api.close = ClosePseudoConsole;

    length = GetModuleFileNameW(NULL, path, sizeof path / sizeof path[0]);
    if (length == 0 || length >= sizeof path / sizeof path[0] - 32)
        return TRUE;
    slash = wcsrchr(path, L'\\');
    if (!slash)
        return TRUE;
    /* Without OpenConsole.exe, conpty.dll quietly starts the inbox
     * conhost, which would hide that graphics are off. */
    wcscpy(slash + 1, L"OpenConsole.exe");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return TRUE;
    wcscpy(slash + 1, L"conpty.dll");
    /* An absolute path with these flags never searches the current
     * directory or PATH, so nothing else can be planted as conpty.dll. */
    module = LoadLibraryExW(path, NULL,
                            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module)
        return TRUE;
    {
        PtyCreateFn create =
            (PtyCreateFn)(void (*)(void))GetProcAddress(module,
                                                        "CreatePseudoConsole");
        PtyResizeFn resize =
            (PtyResizeFn)(void (*)(void))GetProcAddress(module,
                                                        "ResizePseudoConsole");
        PtyCloseFn close =
            (PtyCloseFn)(void (*)(void))GetProcAddress(module,
                                                       "ClosePseudoConsole");

        if (!create || !resize || !close) {
            FreeLibrary(module);
            return TRUE;
        }
        conpty_api.create = create;
        conpty_api.resize = resize;
        conpty_api.close = close;
        conpty_api.bundled = true;
    }
    return TRUE;
}

static void conpty_ensure(void)
{
    InitOnceExecuteOnce(&conpty_once, conpty_load, NULL, NULL);
}

bool pty_bundled_conpty(void)
{
    conpty_ensure();
    return conpty_api.bundled;
}

/* One win32-input-mode key-down event, CSI Vk;Sc;Uc;Kd;Cs;Rc _, is at most
 * this long: "\x1b[0;0;255;1;0;1_". */
#define PTY_KEY_EVENT_MAX 16

size_t pty_encode_reply(const void *data, size_t length, uint8_t *out,
                        size_t capacity)
{
    const uint8_t *in = (const uint8_t *)data;
    size_t used = 0;
    size_t i;
    bool   in_apc = false;

    for (i = 0; i < length; i++) {
        uint8_t byte = in[i];
        bool    encode = in_apc;
        char    event[PTY_KEY_EVENT_MAX + 1];
        int     size;

        if (!in_apc && byte == 0x1b && i + 1 < length && in[i + 1] == '_') {
            in_apc = true;
            encode = true;
        } else if (in_apc && byte == '\\' && i > 0 && in[i - 1] == 0x1b) {
            in_apc = false;
        }
        if (!encode) {
            if (used >= capacity)
                return 0;
            out[used++] = byte;
            continue;
        }
        size = snprintf(event, sizeof event, "\x1b[0;0;%u;1;0;1_",
                        (unsigned)byte);
        if (size < 0 || (size_t)size > capacity - used)
            return 0;
        memcpy(out + used, event, (size_t)size);
        used += (size_t)size;
    }
    return used;
}

struct Pty {
    HPCON  console;
    HANDLE input;          /* we write keys and replies here             */
    HANDLE output;         /* the reader thread reads program output here */
    HANDLE process;
    HANDLE job;
    HANDLE reader;
    HANDLE writer;

    CRITICAL_SECTION   lock;
    CONDITION_VARIABLE has_space;   /* reader waits for room              */
    CONDITION_VARIABLE has_data;    /* pty_wait waits for bytes or EOF    */
    bool               lock_ready;

    uint8_t *ring;
    size_t   ring_capacity;
    size_t   ring_head;
    size_t   ring_length;

    CRITICAL_SECTION   wlock;
    CONDITION_VARIABLE wcond;       /* writer waits for queued bytes      */
    bool               wlock_ready;
    uint8_t           *wbuf;
    size_t             wcap;
    size_t             whead;
    size_t             wlen;
    bool               wclosing;
    bool               wbroken;
    uint32_t           break_ms;    /* serial: a break to send, or 0      */

    /* A serial line uses one overlapped handle for both directions; input
     * and output are then the same handle. */
    bool   serial;
    HANDLE io_stop;        /* manual reset: closing, cancel pending I/O    */
    HANDLE io_attention;   /* auto reset: look at break_ms during a write  */

    bool eof;
    enum { PTY_READ_OPEN, PTY_READ_DRAIN, PTY_READ_STOP } read_state;
    bool wake_pending;      /* one notify per drain, not per chunk    */

    PtyNotifyFn notify;
    void       *notify_userdata;
};

/* ------------------------------------------------------------------------- */
/* Error text                                                                 */
/* ------------------------------------------------------------------------- */

static void trim_line_end(char *text)
{
    size_t length = strlen(text);

    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r' ||
                          text[length - 1] == ' '))
        text[--length] = '\0';
}

static void describe_win32_error(char *buffer, size_t size, const char *what)
{
    DWORD code = GetLastError();
    char  message[256] = "";

    if (!buffer || size == 0)
        return;
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, code, 0, message, (DWORD)sizeof message, NULL);
    trim_line_end(message);
    if (message[0])
        snprintf(buffer, size, "%s failed (error %lu): %s", what,
                 (unsigned long)code, message);
    else
        snprintf(buffer, size, "%s failed (error %lu)", what,
                 (unsigned long)code);
}

static void describe_hresult(char *buffer, size_t size, const char *what,
                             HRESULT result)
{
    DWORD code = HRESULT_FACILITY(result) == FACILITY_WIN32
                     ? HRESULT_CODE(result)
                     : (DWORD)result;
    char message[256] = "";

    if (!buffer || size == 0)
        return;
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, code, 0, message, (DWORD)sizeof message, NULL);
    trim_line_end(message);
    if (message[0])
        snprintf(buffer, size, "%s failed (0x%08lx): %s", what,
                 (unsigned long)result, message);
    else
        snprintf(buffer, size, "%s failed (0x%08lx)", what,
                 (unsigned long)result);
}

static void set_error_text(char *buffer, size_t size, const char *text)
{
    if (!buffer || size == 0)
        return;
    snprintf(buffer, size, "%s", text);
}

/* ------------------------------------------------------------------------- */
/* The ring buffer. Callers hold the lock.                                    */
/* ------------------------------------------------------------------------- */

static void ring_push(Pty *pty, const uint8_t *data, size_t length)
{
    size_t tail = (pty->ring_head + pty->ring_length) % pty->ring_capacity;
    size_t first = pty->ring_capacity - tail;

    if (first > length)
        first = length;
    memcpy(pty->ring + tail, data, first);
    if (first < length)
        memcpy(pty->ring, data + first, length - first);
    pty->ring_length += length;
}

static size_t ring_pop(Pty *pty, uint8_t *data, size_t capacity)
{
    size_t take = pty->ring_length < capacity ? pty->ring_length : capacity;
    size_t first = pty->ring_capacity - pty->ring_head;

    if (take == 0)
        return 0;
    if (first > take)
        first = take;
    memcpy(data, pty->ring + pty->ring_head, first);
    if (first < take)
        memcpy(data + first, pty->ring, take - first);
    pty->ring_head = (pty->ring_head + take) % pty->ring_capacity;
    pty->ring_length -= take;
    return take;
}

/* ------------------------------------------------------------------------- */
/* Reader thread                                                              */
/* ------------------------------------------------------------------------- */

/* Announce data to the embedder once per drain: the flag is cleared by
 * pty_read when the ring runs empty, so a flood of 8 KiB reads turns into
 * one wake-up per batch instead of thousands of SDL events. */
static void wake_main(Pty *pty)
{
    bool notify;

    EnterCriticalSection(&pty->lock);
    notify = pty->read_state == PTY_READ_OPEN && !pty->wake_pending;
    pty->wake_pending = true;
    WakeAllConditionVariable(&pty->has_data);
    LeaveCriticalSection(&pty->lock);

    if (notify && pty->notify)
        pty->notify(pty->notify_userdata);
}

/* Move one chunk into the ring, waiting for room. *notify is set when the
 * owner should be told; false means the reader must stop. */
static bool ring_publish(Pty *pty, const uint8_t *chunk, size_t length,
                         bool *notify)
{
    size_t offset = 0;
    bool stop;

    EnterCriticalSection(&pty->lock);
    while (offset < length && pty->read_state == PTY_READ_OPEN) {
        size_t room;
        size_t take;

        while (pty->ring_length == pty->ring_capacity &&
               pty->read_state == PTY_READ_OPEN)
            SleepConditionVariableCS(&pty->has_space, &pty->lock, 100);
        if (pty->read_state != PTY_READ_OPEN)
            break;
        room = pty->ring_capacity - pty->ring_length;
        take = length - offset < room ? length - offset : room;
        ring_push(pty, chunk + offset, take);
        offset += take;
    }
    stop = pty->read_state == PTY_READ_STOP;
    *notify = pty->read_state == PTY_READ_OPEN;
    LeaveCriticalSection(&pty->lock);
    return !stop;
}

static DWORD WINAPI reader_main(LPVOID parameter)
{
    Pty *pty = (Pty *)parameter;
    uint8_t chunk[PTY_READ_CHUNK];
    DWORD read = 0;

    for (;;) {
        bool stop, notify;

        /* The output pipe is synchronous; a zero-length read is EOF, and
         * a failed read is EOF too (ERROR_BROKEN_PIPE when the child and
         * conhost are gone). */
        if (!ReadFile(pty->output, chunk, (DWORD)sizeof chunk, &read, NULL) ||
            read == 0)
            break;

        stop = !ring_publish(pty, chunk, read, &notify);

        /* Older ClosePseudoConsole implementations synchronously flush
         * output. Keep draining without publishing bytes during shutdown. */
        if (stop)
            break;
        if (notify)
            wake_main(pty);
    }

    EnterCriticalSection(&pty->lock);
    pty->eof = true;
    LeaveCriticalSection(&pty->lock);
    wake_main(pty);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Asynchronous writer thread (PLAN 1.7)                                      */
/* ------------------------------------------------------------------------- */

/* Both keystrokes and multi-megabyte pastes go through this single FIFO
 * queue, so byte ordering is strictly preserved and the UI thread never
 * blocks waiting on conhost to drain the input pipe. */
static bool wqueue_push(Pty *pty, const uint8_t *data, size_t length)
{
    size_t tail;
    size_t first;
    size_t needed;

    if (pty->wclosing || pty->wbroken || length > SIZE_MAX - pty->wlen)
        return false;
    needed = pty->wlen + length;
    if (needed > pty->wcap) {
        size_t next_cap = pty->wcap ? pty->wcap : 16384u;
        uint8_t *next_buf;

        while (next_cap < needed) {
            if (next_cap > SIZE_MAX / 2u)
                return false;
            next_cap *= 2u;
        }
        next_buf = (uint8_t *)malloc(next_cap);
        if (!next_buf)
            return false;
        if (pty->wlen > 0) {
            size_t head_part = pty->wcap - pty->whead;

            if (head_part > pty->wlen)
                head_part = pty->wlen;
            memcpy(next_buf, pty->wbuf + pty->whead, head_part);
            if (head_part < pty->wlen)
                memcpy(next_buf + head_part, pty->wbuf, pty->wlen - head_part);
        }
        free(pty->wbuf);
        pty->wbuf = next_buf;
        pty->wcap = next_cap;
        pty->whead = 0;
    }

    tail = (pty->whead + pty->wlen) % pty->wcap;
    first = pty->wcap - tail;
    if (first > length)
        first = length;
    memcpy(pty->wbuf + tail, data, first);
    if (first < length)
        memcpy(pty->wbuf, data + first, length - first);
    pty->wlen += length;
    return true;
}

static size_t wqueue_pop(Pty *pty, uint8_t *out, size_t capacity)
{
    size_t take = pty->wlen < capacity ? pty->wlen : capacity;
    size_t first;

    if (take == 0)
        return 0;
    first = pty->wcap - pty->whead;
    if (first > take)
        first = take;
    memcpy(out, pty->wbuf + pty->whead, first);
    if (first < take)
        memcpy(out + first, pty->wbuf, take - first);
    pty->whead = (pty->whead + take) % pty->wcap;
    pty->wlen -= take;
    return take;
}

static DWORD WINAPI writer_main(LPVOID parameter)
{
    Pty *pty = (Pty *)parameter;
    uint8_t chunk[16384];

    for (;;) {
        size_t take;
        size_t offset = 0;

        EnterCriticalSection(&pty->wlock);
        while (pty->wlen == 0 && !pty->wclosing)
            SleepConditionVariableCS(&pty->wcond, &pty->wlock, 100);
        if (pty->wclosing) {
            LeaveCriticalSection(&pty->wlock);
            break;
        }
        take = wqueue_pop(pty, chunk, sizeof chunk);
        LeaveCriticalSection(&pty->wlock);

        while (offset < take) {
            DWORD written = 0;

            if (!WriteFile(pty->input, chunk + offset,
                           (DWORD)(take - offset), &written, NULL) ||
                written == 0) {
                EnterCriticalSection(&pty->wlock);
                pty->wbroken = true;
                LeaveCriticalSection(&pty->wlock);
                return 0;
            }
            offset += written;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Serial line threads                                                        */
/* ------------------------------------------------------------------------- */

/* A synchronous serial handle serializes reads and writes, so an idle read
 * would block every keystroke. Both directions are overlapped instead, each
 * thread with its own OVERLAPPED. */

static void serial_send_break(Pty *pty)
{
    uint32_t ms;

    EnterCriticalSection(&pty->wlock);
    ms = pty->break_ms;
    pty->break_ms = 0;
    LeaveCriticalSection(&pty->wlock);
    if (ms == 0 || !serial_port_set_break((intptr_t)pty->input, true))
        return;
    (void)WaitForSingleObject(pty->io_stop, ms);
    (void)serial_port_set_break((intptr_t)pty->input, false);
}

/* Finish an overlapped call, or cancel it when the pty closes. The kernel
 * owns the buffer until GetOverlappedResult says otherwise. */
static bool serial_finish(Pty *pty, HANDLE device, OVERLAPPED *io, BOOL started,
                          bool sending, DWORD *moved)
{
    HANDLE waits[3] = { io->hEvent, pty->io_stop, pty->io_attention };

    if (!started && GetLastError() != ERROR_IO_PENDING)
        return false;
    for (;;) {
        DWORD woke = WaitForMultipleObjects(sending ? 3 : 2, waits, FALSE, INFINITE);

        if (woke == WAIT_OBJECT_0 + 2) {
            serial_send_break(pty);
            continue;
        }
        if (woke != WAIT_OBJECT_0)
            (void)CancelIoEx(device, io);
        break;
    }
    return GetOverlappedResult(device, io, moved, TRUE) != 0;
}

/* Tell the owner the device is gone, whichever thread noticed. */
static void serial_lost(Pty *pty)
{
    EnterCriticalSection(&pty->wlock);
    pty->wbroken = true;
    WakeAllConditionVariable(&pty->wcond);
    LeaveCriticalSection(&pty->wlock);
    EnterCriticalSection(&pty->lock);
    pty->eof = true;
    LeaveCriticalSection(&pty->lock);
    wake_main(pty);
}

static bool serial_stopping(Pty *pty)
{
    return WaitForSingleObject(pty->io_stop, 0) == WAIT_OBJECT_0;
}

static DWORD WINAPI serial_reader_main(LPVOID parameter)
{
    Pty *pty = (Pty *)parameter;
    uint8_t chunk[PTY_READ_CHUNK];
    OVERLAPPED io = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };

    while (io.hEvent && !serial_stopping(pty)) {
        DWORD read = 0;
        bool notify = false;
        BOOL started = ReadFile(pty->output, chunk, (DWORD)sizeof chunk, NULL, &io);

        if (!serial_finish(pty, pty->output, &io, started, false, &read))
            break;
        if (read == 0) {
            /* The read timed out on an idle line. Some drivers keep doing
             * that after the device is unplugged, so ask it. */
            DWORD errors;
            COMSTAT status;

            if (!ClearCommError(pty->output, &errors, &status))
                break;
            continue;
        }
        if (!ring_publish(pty, chunk, read, &notify))
            break;
        if (notify)
            wake_main(pty);
    }
    if (io.hEvent)
        CloseHandle(io.hEvent);
    serial_lost(pty);
    return 0;
}

static DWORD WINAPI serial_writer_main(LPVOID parameter)
{
    Pty *pty = (Pty *)parameter;
    uint8_t chunk[4096];
    OVERLAPPED io = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };
    bool ok = io.hEvent != NULL;

    while (ok) {
        size_t take;
        size_t offset = 0;

        EnterCriticalSection(&pty->wlock);
        while (pty->wlen == 0 && !pty->wclosing && !pty->wbroken && !pty->break_ms)
            SleepConditionVariableCS(&pty->wcond, &pty->wlock, INFINITE);
        if (pty->wclosing || pty->wbroken) {
            LeaveCriticalSection(&pty->wlock);
            break;
        }
        take = pty->break_ms ? 0 : wqueue_pop(pty, chunk, sizeof chunk);
        LeaveCriticalSection(&pty->wlock);
        if (take == 0)
            serial_send_break(pty);

        while (ok && offset < take) {
            DWORD written = 0;
            BOOL started = WriteFile(pty->input, chunk + offset, (DWORD)(take - offset),
                                     NULL, &io);

            ok = serial_finish(pty, pty->input, &io, started, true, &written);
            offset += written;
            /* No timeout is set, so an empty write is a driver giving up
             * for now; do not spin on it. */
            if (ok && written == 0 && WaitForSingleObject(pty->io_stop, 10) == WAIT_OBJECT_0)
                ok = false;
        }
    }
    if (io.hEvent)
        CloseHandle(io.hEvent);
    if (!ok && !serial_stopping(pty))
        serial_lost(pty);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Spawn                                                                      */
/* ------------------------------------------------------------------------- */

static void pty_free(Pty *pty);

/* A Pty with its buffers and locks ready, but nothing attached. */
static Pty *pty_new(PtyNotifyFn notify, void *notify_userdata,
                    char *error, size_t error_size)
{
    Pty *pty = (Pty *)calloc(1, sizeof *pty);

    if (!pty) {
        set_error_text(error, error_size, "out of memory");
        return NULL;
    }
    pty->input = INVALID_HANDLE_VALUE;
    pty->output = INVALID_HANDLE_VALUE;
    pty->ring_capacity = PTY_RING_BYTES;
    pty->ring = (uint8_t *)malloc(pty->ring_capacity);
    if (!pty->ring) {
        set_error_text(error, error_size, "out of memory");
        pty_free(pty);
        return NULL;
    }
    InitializeCriticalSection(&pty->lock);
    InitializeConditionVariable(&pty->has_space);
    InitializeConditionVariable(&pty->has_data);
    pty->lock_ready = true;
    InitializeCriticalSection(&pty->wlock);
    InitializeConditionVariable(&pty->wcond);
    pty->wlock_ready = true;
    pty->notify = notify;
    pty->notify_userdata = notify_userdata;
    return pty;
}

Pty *pty_attach_serial(intptr_t device, PtyNotifyFn notify,
                       void *notify_userdata, char *error, size_t error_size)
{
    Pty *pty = pty_new(notify, notify_userdata, error, error_size);

    if (!pty) {
        serial_port_close(device);
        return NULL;
    }
    pty->serial = true;
    pty->input = pty->output = (HANDLE)device;
    pty->io_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    pty->io_attention = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (pty->io_stop && pty->io_attention)
        pty->reader = CreateThread(NULL, 0, serial_reader_main, pty, 0, NULL);
    if (pty->reader)
        pty->writer = CreateThread(NULL, 0, serial_writer_main, pty, 0, NULL);
    if (!pty->writer) {
        describe_win32_error(error, error_size, "CreateThread (serial)");
        pty_free(pty);
        return NULL;
    }
    return pty;
}

intptr_t pty_serial_device(const Pty *pty)
{
    return pty && pty->serial ? (intptr_t)pty->input : SERIAL_INVALID;
}

bool pty_disconnected(Pty *pty)
{
    bool gone;

    if (!pty || !pty->serial)
        return false;
    EnterCriticalSection(&pty->lock);
    gone = pty->eof;
    LeaveCriticalSection(&pty->lock);
    return gone;
}

bool pty_serial_break(Pty *pty, uint32_t ms)
{
    bool ok;

    if (!pty || !pty->serial || ms == 0)
        return false;
    EnterCriticalSection(&pty->wlock);
    ok = !pty->wclosing && !pty->wbroken;
    if (ok) {
        pty->break_ms = ms;
        WakeConditionVariable(&pty->wcond);
        SetEvent(pty->io_attention);
    }
    LeaveCriticalSection(&pty->wlock);
    return ok;
}

void pty_inject(Pty *pty, const void *data, size_t length)
{
    size_t room;

    if (!pty || !data || length == 0)
        return;
    EnterCriticalSection(&pty->lock);
    room = pty->ring_capacity - pty->ring_length;
    if (length <= room)
        ring_push(pty, (const uint8_t *)data, length);
    LeaveCriticalSection(&pty->lock);
    if (length <= room)
        wake_main(pty);
}

/* Case-insensitive compare of an ASCII environment variable name. */
static bool name_matches(const wchar_t *entry, const wchar_t *name,
                         size_t name_length)
{
    size_t index;

    for (index = 0; index < name_length; index++) {
        wchar_t left = entry[index];
        wchar_t right = name[index];

        if (left >= L'A' && left <= L'Z')
            left = (wchar_t)(left + 32);
        if (right >= L'A' && right <= L'Z')
            right = (wchar_t)(right + 32);
        if (left != right)
            return false;
    }
    return true;
}

static bool is_dumb_terminal(const wchar_t *value)
{
    return name_matches(value, L"dumb", 4) && value[4] == L'\0';
}

static wchar_t *utf8_to_wide(const char *text)
{
    int needed;
    wchar_t *wide;

    if (!text)
        return NULL;
    needed = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (needed <= 0)
        return NULL;
    wide = (wchar_t *)malloc((size_t)needed * sizeof *wide);
    if (!wide)
        return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, needed) != needed) {
        free(wide);
        return NULL;
    }
    return wide;
}

static bool arg_needs_quotes(const wchar_t *arg)
{
    size_t i;

    if (!arg[0])
        return true;
    for (i = 0; arg[i]; i++) {
        if (arg[i] == L' ' || arg[i] == L'\t' || arg[i] == L'\n' ||
            arg[i] == L'\v' || arg[i] == L'"')
            return true;
    }
    return false;
}

/* Append one argument using standard Windows CommandLineToArgvW quoting.
 * When `out` is NULL, only returns the number of wide characters needed. */
static size_t append_quoted_arg(wchar_t *out, size_t offset,
                                const wchar_t *arg)
{
    size_t i = 0;

    if (!arg_needs_quotes(arg)) {
        size_t len = wcslen(arg);

        if (out)
            memcpy(out + offset, arg, len * sizeof *out);
        return offset + len;
    }

    if (out)
        out[offset] = L'"';
    offset++;

    while (arg[i]) {
        size_t bs = 0;

        while (arg[i] == L'\\') {
            bs++;
            i++;
        }
        if (arg[i] == L'\0') {
            size_t n = bs * 2;
            while (n--) {
                if (out)
                    out[offset] = L'\\';
                offset++;
            }
            break;
        }
        if (arg[i] == L'"') {
            size_t n = bs * 2 + 1;
            while (n--) {
                if (out)
                    out[offset] = L'\\';
                offset++;
            }
            if (out)
                out[offset] = L'"';
            offset++;
            i++;
        } else {
            while (bs--) {
                if (out)
                    out[offset] = L'\\';
                offset++;
            }
            if (out)
                out[offset] = arg[i];
            offset++;
            i++;
        }
    }

    if (out)
        out[offset] = L'"';
    return offset + 1;
}

wchar_t *pty_build_command_line(const char *const *argv, int argc)
{
    wchar_t **wide_args;
    wchar_t *result = NULL;
    size_t total = 0;
    size_t offset = 0;
    int i;

    if (!argv || argc <= 0 || !argv[0] || !argv[0][0])
        return NULL;

    wide_args = (wchar_t **)calloc((size_t)argc, sizeof *wide_args);
    if (!wide_args)
        return NULL;

    for (i = 0; i < argc; i++) {
        if (!argv[i])
            goto fail;
        wide_args[i] = utf8_to_wide(argv[i]);
        if (!wide_args[i])
            goto fail;
        if (i > 0)
            total++;
        total = append_quoted_arg(NULL, total, wide_args[i]);
    }

    result = (wchar_t *)malloc((total + 1) * sizeof *result);
    if (!result)
        goto fail;

    for (i = 0; i < argc; i++) {
        if (i > 0)
            result[offset++] = L' ';
        offset = append_quoted_arg(result, offset, wide_args[i]);
    }
    result[offset] = L'\0';

fail:
    for (i = 0; i < argc; i++)
        free(wide_args[i]);
    free(wide_args);
    return result;
}

static bool entry_in_extra(const wchar_t *entry, wchar_t *const *extra_wide,
                           int extra_count)
{
    int i;

    for (i = 0; i < extra_count; i++) {
        const wchar_t *eq;
        size_t prefix_len;

        if (!extra_wide[i])
            continue;
        eq = wcschr(extra_wide[i], L'=');
        if (!eq)
            continue;
        prefix_len = (size_t)(eq - extra_wide[i]) + 1;
        if (name_matches(entry, extra_wide[i], prefix_len))
            return true;
    }
    return false;
}

/* The child inherits this process's environment, except that TERM,
 * COLORTERM, TERMICA and TERMICA_SHELL_INTEGRATION are filled in: TERM
 * when missing or "dumb", COLORTERM when missing or empty, the two TERMICA
 * markers always; then any user-configured `extra` entries overlay the
 * result (case-insensitive replacement). The result is a
 * GetEnvironmentStringsW()-style block (double NUL) owned by the caller. */
wchar_t *pty_build_environment(const PtyEnvEntry *extra, int extra_count)
{
    static const wchar_t term_entry[] = L"TERM=xterm-256color";
    static const wchar_t colorterm_entry[] = L"COLORTERM=truecolor";
    static const wchar_t termica_entry[] = L"TERMICA=1";
    static const wchar_t integration_entry[] = L"TERMICA_SHELL_INTEGRATION=1";
    wchar_t *block = GetEnvironmentStringsW();
    wchar_t **extra_wide = NULL;
    wchar_t *result = NULL;
    wchar_t *cursor;
    size_t   chars = 1;             /* the block's final NUL */
    size_t   offset = 0;
    bool     replace_term = true;
    bool     replace_colorterm = true;
    bool     replace_termica = true;
    bool     replace_integration = true;
    int      i;

    if (!block)
        return NULL;

    if (extra && extra_count > 0) {
        extra_wide = (wchar_t **)calloc((size_t)extra_count,
                                        sizeof *extra_wide);
        if (!extra_wide) {
            FreeEnvironmentStringsW(block);
            return NULL;
        }
        for (i = 0; i < extra_count; i++) {
            wchar_t *wk;
            wchar_t *wv;
            size_t lk;
            size_t lv;

            if (!extra[i].key || !extra[i].key[0] || !extra[i].value)
                continue;
            wk = utf8_to_wide(extra[i].key);
            wv = utf8_to_wide(extra[i].value);
            if (wk && wv) {
                lk = wcslen(wk);
                lv = wcslen(wv);
                extra_wide[i] = (wchar_t *)malloc((lk + 1 + lv + 1) *
                                                  sizeof(wchar_t));
                if (extra_wide[i]) {
                    memcpy(extra_wide[i], wk, lk * sizeof(wchar_t));
                    extra_wide[i][lk] = L'=';
                    memcpy(extra_wide[i] + lk + 1, wv,
                           (lv + 1) * sizeof(wchar_t));
                }
            }
            free(wk);
            free(wv);
        }
    }

    /* Pass 1: what is already there? */
    for (cursor = block; *cursor; cursor += wcslen(cursor) + 1) {
        size_t length = wcslen(cursor);

        if (name_matches(cursor, L"TERM=", 5))
            replace_term = length == 5 || is_dumb_terminal(cursor + 5);
        else if (name_matches(cursor, L"COLORTERM=", 10))
            replace_colorterm = length == 10;
        else if (name_matches(cursor, L"TERMICA=", 8))
            replace_termica = true;
        else if (name_matches(cursor, L"TERMICA_SHELL_INTEGRATION=", 26))
            replace_integration = true;
    }

    /* Explicit user overrides in `extra` take precedence over defaults. */
    if (extra_wide) {
        if (entry_in_extra(term_entry, extra_wide, extra_count))
            replace_term = false;
        if (entry_in_extra(colorterm_entry, extra_wide, extra_count))
            replace_colorterm = false;
        if (entry_in_extra(termica_entry, extra_wide, extra_count))
            replace_termica = false;
        if (entry_in_extra(integration_entry, extra_wide, extra_count))
            replace_integration = false;
    }

    /* Pass 2: size the copy, leaving out the entries being replaced. */
    for (cursor = block; *cursor; cursor += wcslen(cursor) + 1) {
        if (extra_wide && entry_in_extra(cursor, extra_wide, extra_count))
            continue;
        if (name_matches(cursor, L"TERM=", 5) && replace_term)
            continue;
        if (name_matches(cursor, L"COLORTERM=", 10) && replace_colorterm)
            continue;
        if (name_matches(cursor, L"TERMICA=", 8) && replace_termica)
            continue;
        if (name_matches(cursor, L"TERMICA_SHELL_INTEGRATION=", 26) &&
            replace_integration)
            continue;
        chars += wcslen(cursor) + 1;
    }
    /* Each appended entry needs room for its own NUL as well; the block's
     * final NUL is already counted in `chars`. */
    if (replace_term)
        chars += sizeof term_entry / sizeof term_entry[0];
    if (replace_colorterm)
        chars += sizeof colorterm_entry / sizeof colorterm_entry[0];
    if (replace_termica)
        chars += sizeof termica_entry / sizeof termica_entry[0];
    if (replace_integration)
        chars += sizeof integration_entry / sizeof integration_entry[0];
    if (extra_wide) {
        for (i = 0; i < extra_count; i++) {
            if (extra_wide[i])
                chars += wcslen(extra_wide[i]) + 1;
        }
    }

    result = (wchar_t *)malloc(chars * sizeof *result);
    if (!result) {
        FreeEnvironmentStringsW(block);
        goto done;
    }

    /* Pass 3: copy what stays, then append the replacements and extras. */
    for (cursor = block; *cursor; cursor += wcslen(cursor) + 1) {
        size_t length = wcslen(cursor) + 1;

        if (extra_wide && entry_in_extra(cursor, extra_wide, extra_count))
            continue;
        if (name_matches(cursor, L"TERM=", 5) && replace_term)
            continue;
        if (name_matches(cursor, L"COLORTERM=", 10) && replace_colorterm)
            continue;
        if (name_matches(cursor, L"TERMICA=", 8) && replace_termica)
            continue;
        if (name_matches(cursor, L"TERMICA_SHELL_INTEGRATION=", 26) &&
            replace_integration)
            continue;
        memcpy(result + offset, cursor, length * sizeof *result);
        offset += length;
    }
    FreeEnvironmentStringsW(block);

    /* Every entry, original or appended, ends with its own NUL; the last
     * NUL of the block is written after them all. */
    if (replace_term) {
        size_t length = sizeof term_entry / sizeof term_entry[0];

        memcpy(result + offset, term_entry, length * sizeof *result);
        offset += length;
    }
    if (replace_colorterm) {
        size_t length = sizeof colorterm_entry / sizeof colorterm_entry[0];

        memcpy(result + offset, colorterm_entry, length * sizeof *result);
        offset += length;
    }
    if (replace_termica) {
        size_t length = sizeof termica_entry / sizeof termica_entry[0];

        memcpy(result + offset, termica_entry, length * sizeof *result);
        offset += length;
    }
    if (replace_integration) {
        size_t length = sizeof integration_entry / sizeof integration_entry[0];

        memcpy(result + offset, integration_entry, length * sizeof *result);
        offset += length;
    }
    if (extra_wide) {
        for (i = 0; i < extra_count; i++) {
            if (extra_wide[i]) {
                size_t length = wcslen(extra_wide[i]) + 1;

                memcpy(result + offset, extra_wide[i], length * sizeof *result);
                offset += length;
            }
        }
    }
    result[offset] = L'\0';

done:
    if (extra_wide) {
        for (i = 0; i < extra_count; i++)
            free(extra_wide[i]);
        free(extra_wide);
    }
    return result;
}

Pty *pty_spawn_ex(const wchar_t *command_line, const char *cwd_utf8,
                  const PtyEnvEntry *env, int env_count,
                  uint16_t columns, uint16_t rows,
                  PtyNotifyFn notify, void *notify_userdata,
                  char *error, size_t error_size)
{
    Pty                   *pty;
    SECURITY_ATTRIBUTES    inheritable;
    HANDLE                 input_read = NULL;
    HANDLE                 output_write = NULL;
    STARTUPINFOEXW         startup;
    PROCESS_INFORMATION    process;
    SIZE_T                 attribute_bytes = 0;
    wchar_t               *mutable_line = NULL;
    wchar_t               *environment = NULL;
    wchar_t               *wide_cwd = NULL;
    COORD                  size;
    HRESULT                result;
    bool                   attributes_ready = false;
    bool                   ok = false;

    if (error && error_size)
        error[0] = '\0';
    if (!command_line || command_line[0] == L'\0') {
        set_error_text(error, error_size, "no shell command line");
        return NULL;
    }
    if (columns < 1)
        columns = 1;
    if (rows < 1)
        rows = 1;

    pty = pty_new(notify, notify_userdata, error, error_size);
    if (!pty)
        return NULL;

    ZeroMemory(&startup, sizeof startup);
    ZeroMemory(&process, sizeof process);

    /* The two pseudoconsole ends are inheritable so conhost can pick them
     * up; our own ends must not leak into the child. */
    inheritable.nLength = sizeof inheritable;
    inheritable.lpSecurityDescriptor = NULL;
    inheritable.bInheritHandle = TRUE;

    if (!CreatePipe(&input_read, &pty->input, &inheritable, 0)) {
        describe_win32_error(error, error_size, "CreatePipe (input)");
        goto done;
    }
    if (!CreatePipe(&pty->output, &output_write, &inheritable, 0)) {
        describe_win32_error(error, error_size, "CreatePipe (output)");
        goto done;
    }
    if (!SetHandleInformation(pty->input, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(pty->output, HANDLE_FLAG_INHERIT, 0)) {
        describe_win32_error(error, error_size, "SetHandleInformation");
        goto done;
    }

    size.X = (SHORT)columns;
    size.Y = (SHORT)rows;
    conpty_ensure();
    result = conpty_api.create(size, input_read, output_write, 0,
                               &pty->console);
    if (FAILED(result)) {
        describe_hresult(error, error_size, "CreatePseudoConsole", result);
        goto done;
    }

    /* The pseudoconsole owns its ends now. Closing our copies is what makes
     * the output pipe report EOF once conhost exits. */
    CloseHandle(input_read);
    input_read = NULL;
    CloseHandle(output_write);
    output_write = NULL;

    /* termica runs as a console program, so it has real stdin/stdout/stderr
     * handles of its own. Without this, the child inherits them and writes
     * past the pseudoconsole straight to the terminal that launched
     * termica. Explicit NULL handles make conhost give the child the
     * pseudoconsole's console handles instead - the same state a GUI
     * terminal's child starts in. */
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = NULL;
    startup.StartupInfo.hStdOutput = NULL;
    startup.StartupInfo.hStdError = NULL;

    startup.StartupInfo.cb = sizeof startup;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attribute_bytes);
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)
        HeapAlloc(GetProcessHeap(), 0, attribute_bytes);
    if (!startup.lpAttributeList ||
        !InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0,
                                           &attribute_bytes)) {
        describe_win32_error(error, error_size, "InitializeProcThreadAttributeList");
        goto done;
    }
    attributes_ready = true;
    if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0,
                                   PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   (PVOID)pty->console, sizeof(HPCON),
                                   NULL, NULL)) {
        describe_win32_error(error, error_size, "UpdateProcThreadAttribute");
        goto done;
    }

    /* CreateProcessW may modify the command line, so it needs a copy. */
    {
        size_t length = wcslen(command_line);

        mutable_line = (wchar_t *)malloc((length + 1) * sizeof *mutable_line);
        if (!mutable_line) {
            set_error_text(error, error_size, "out of memory");
            goto done;
        }
        memcpy(mutable_line, command_line,
               (length + 1) * sizeof *mutable_line);
    }

    if (cwd_utf8 && cwd_utf8[0]) {
        wide_cwd = utf8_to_wide(cwd_utf8);
        if (!wide_cwd) {
            set_error_text(error, error_size, "invalid working directory");
            goto done;
        }
    }

    environment = pty_build_environment(env, env_count);

    /* Suspended first, so the process cannot fork before it is in the job
     * that guarantees the tree dies with the window. */
    if (!CreateProcessW(NULL, mutable_line, NULL, NULL, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT |
                            CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                        environment, wide_cwd, &startup.StartupInfo, &process)) {
        describe_win32_error(error, error_size, "CreateProcessW");
        goto done;
    }
    pty->process = process.hProcess;

    pty->job = CreateJobObjectW(NULL, NULL);
    if (pty->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;

        ZeroMemory(&limits, sizeof limits);
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(pty->job, JobObjectExtendedLimitInformation,
                                    &limits, sizeof limits))
            AssignProcessToJobObject(pty->job, pty->process);
    }

    pty->reader = CreateThread(NULL, 0, reader_main, pty, 0, NULL);
    if (!pty->reader) {
        describe_win32_error(error, error_size, "CreateThread (reader)");
        goto done;
    }
    pty->writer = CreateThread(NULL, 0, writer_main, pty, 0, NULL);
    if (!pty->writer) {
        describe_win32_error(error, error_size, "CreateThread (writer)");
        goto done;
    }
    if (ResumeThread(process.hThread) == (DWORD)-1) {
        describe_win32_error(error, error_size, "ResumeThread");
        goto done;
    }
    CloseHandle(process.hThread);
    process.hThread = NULL;

    ok = true;

done:
    if (input_read)
        CloseHandle(input_read);
    if (output_write)
        CloseHandle(output_write);
    if (startup.lpAttributeList) {
        if (attributes_ready)
            DeleteProcThreadAttributeList(startup.lpAttributeList);
        HeapFree(GetProcessHeap(), 0, startup.lpAttributeList);
    }
    if (process.hThread)
        CloseHandle(process.hThread);
    free(mutable_line);
    free(environment);
    free(wide_cwd);
    if (!ok) {
        pty_free(pty);
        return NULL;
    }
    return pty;
}

Pty *pty_spawn(const wchar_t *command_line, uint16_t columns, uint16_t rows,
               PtyNotifyFn notify, void *notify_userdata,
               char *error, size_t error_size)
{
    return pty_spawn_ex(command_line, NULL, NULL, 0, columns, rows,
                        notify, notify_userdata, error, error_size);
}

/* ------------------------------------------------------------------------- */
/* Shell discovery                                                            */
/* ------------------------------------------------------------------------- */

/* Build a quoted command line for one located program: PowerShell gets
 * -NoLogo, cmd needs nothing to be interactive. */
static wchar_t *shell_line(const wchar_t *path, int candidate)
{
    size_t needed = wcslen(path) + 32;
    wchar_t *line = (wchar_t *)malloc(needed * sizeof *line);

    if (!line)
        return NULL;
    if (candidate < 2)
        swprintf(line, needed, L"\"%ls\" -NoLogo", path);
    else
        swprintf(line, needed, L"\"%ls\"", path);
    return line;
}

/* candidate is the index into CANDIDATES; a negative value means "try each
 * in turn until one is found". */
static wchar_t *find_shell(int candidate)
{
    static const wchar_t *const CANDIDATES[] = {
        L"pwsh.exe",         /* PowerShell 7+                        */
        L"powershell.exe",   /* Windows PowerShell                   */
        L"cmd.exe"           /* always present                       */
    };
    const size_t count = sizeof CANDIDATES / sizeof CANDIDATES[0];
    wchar_t path[1024];
    size_t index;
    size_t first;
    size_t last;

    if (candidate >= 0) {
        if ((size_t)candidate >= count)
            return NULL;
        first = (size_t)candidate;
        last = first + 1;
    } else {
        first = 0;
        last = count;
    }

    for (index = first; index < last; index++) {
        DWORD length = SearchPathW(NULL, CANDIDATES[index], NULL,
                                   (DWORD)(sizeof path / sizeof path[0]),
                                   path, NULL);

        if (length == 0 || length >= sizeof path / sizeof path[0])
            continue;
        return shell_line(path, (int)index);
    }
    return NULL;
}

wchar_t *pty_default_shell(void)
{
    return find_shell(-1);
}

wchar_t *pty_shell_for(int which)
{
    if (which <= 0)
        return pty_default_shell();
    return find_shell(which - 1);
}

/* ------------------------------------------------------------------------- */
/* Data path                                                                  */
/* ------------------------------------------------------------------------- */

size_t pty_read(Pty *pty, void *buffer, size_t capacity)
{
    size_t taken;
    bool   room = false;

    if (!pty || !buffer || capacity == 0)
        return 0;
    EnterCriticalSection(&pty->lock);
    taken = ring_pop(pty, (uint8_t *)buffer, capacity);
    if (taken > 0 && pty->ring_length < pty->ring_capacity)
        room = true;
    if (pty->ring_length == 0)
        pty->wake_pending = false;
    LeaveCriticalSection(&pty->lock);

    if (room)
        WakeAllConditionVariable(&pty->has_space);
    return taken;
}

size_t pty_pending(Pty *pty)
{
    size_t pending;
    if (!pty)
        return 0;
    EnterCriticalSection(&pty->lock);
    pending = pty->ring_length;
    LeaveCriticalSection(&pty->lock);
    return pending;
}

bool pty_write(Pty *pty, const void *data, size_t length)
{
    bool ok;

    if (!pty || !data || pty->input == INVALID_HANDLE_VALUE)
        return false;
    if (length == 0)
        return true;

    EnterCriticalSection(&pty->wlock);
    ok = wqueue_push(pty, (const uint8_t *)data, length);
    if (ok)
        WakeConditionVariable(&pty->wcond);
    LeaveCriticalSection(&pty->wlock);
    return ok;
}

bool pty_write_reply(Pty *pty, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint8_t *encoded;
    size_t   used;
    size_t   i;
    bool     ok;

    if (!pty || !data)
        return false;
    for (i = 0; i + 1 < length; i++) {
        if (bytes[i] == 0x1b && bytes[i + 1] == '_')
            break;
    }
    /* A serial device gets the bytes as they are: no console host is there
     * to undo the encoding. */
    if (i + 1 >= length || pty->serial)
        return pty_write(pty, data, length);
    if (length > SIZE_MAX / PTY_KEY_EVENT_MAX)
        return false;
    encoded = (uint8_t *)malloc(length * PTY_KEY_EVENT_MAX);
    if (!encoded)
        return false;
    used = pty_encode_reply(data, length, encoded,
                            length * PTY_KEY_EVENT_MAX);
    ok = used > 0 && pty_write(pty, encoded, used);
    free(encoded);
    return ok;
}

bool pty_resize(Pty *pty, uint16_t columns, uint16_t rows)
{
    COORD size;

    if (!pty || !pty->console || columns < 1 || rows < 1 ||
        columns > 32767 || rows > 32767)
        return false;
    size.X = (SHORT)columns;
    size.Y = (SHORT)rows;
    return SUCCEEDED(conpty_api.resize(pty->console, size));
}

bool pty_wait(Pty *pty, uint32_t timeout_ms)
{
    bool ready;

    if (!pty)
        return false;
    EnterCriticalSection(&pty->lock);
    ready = pty->ring_length > 0 || pty->eof;
    while (!ready) {
        BOOL woke = SleepConditionVariableCS(&pty->has_data, &pty->lock,
                                             timeout_ms);

        ready = pty->ring_length > 0 || pty->eof;
        if (!woke && !ready)
            break;
    }
    LeaveCriticalSection(&pty->lock);
    return ready;
}

bool pty_exit_code(Pty *pty, uint32_t *code)
{
    DWORD status = 0;

    if (!pty || !pty->process)
        return false;
    if (WaitForSingleObject(pty->process, 0) != WAIT_OBJECT_0)
        return false;
    if (!GetExitCodeProcess(pty->process, &status))
        return false;
    if (code)
        *code = (uint32_t)status;
    return true;
}

/* The shell runs in a job object that its children inherit, so any process
 * in the job beyond the shell itself is work the user started. */
bool pty_has_child_processes(Pty *pty)
{
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info;

    if (!pty || !pty->job || !pty->process)
        return false;
    if (WaitForSingleObject(pty->process, 0) == WAIT_OBJECT_0)
        return false;
    if (!QueryInformationJobObject(pty->job, JobObjectBasicAccountingInformation,
                                   &info, sizeof info, NULL))
        return false;
    return info.ActiveProcesses > 1;
}

static bool process_creation_time(DWORD pid, ULONGLONG *out)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    FILETIME create_ft, exit_ft, kernel_ft, user_ft;
    bool ok = false;

    if (!h)
        return false;
    if (GetProcessTimes(h, &create_ft, &exit_ft, &kernel_ft, &user_ft)) {
        ULARGE_INTEGER li;
        li.LowPart = create_ft.dwLowDateTime;
        li.HighPart = create_ft.dwHighDateTime;
        *out = li.QuadPart;
        ok = true;
    }
    CloseHandle(h);
    return ok;
}

static DWORD find_parent_pid(HANDLE snap, DWORD pid)
{
    PROCESSENTRY32W entry;

    entry.dwSize = sizeof entry;
    if (!Process32FirstW(snap, &entry))
        return 0;
    do {
        if (entry.th32ProcessID == pid)
            return entry.th32ParentProcessID;
    } while (Process32NextW(snap, &entry));
    return 0;
}

bool pty_owns_process(Pty *pty, uint32_t pid)
{
    HANDLE process;
    HANDLE snap;
    BOOL in_job = FALSE;
    DWORD shell_pid;
    DWORD cur;
    ULONGLONG child_start = 0;
    bool have_child_start;

    if (!pty || !pid)
        return false;
    if (pty->job) {
        process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process)
            return false;
        if (!IsProcessInJob(process, pty->job, &in_job))
            in_job = FALSE;
        CloseHandle(process);
        if (in_job)
            return true;
    }

    /* Packaged/MSIX shells (such as Microsoft Store pwsh) can launch unpackaged
     * child processes that break out of the PTY job object. Fall back to
     * walking the parent-PID chain to the live shell process, checking creation
     * times so a recycled PID cannot match an unrelated ancestor. */
    if (!pty->process || WaitForSingleObject(pty->process, 0) == WAIT_OBJECT_0)
        return false;
    shell_pid = GetProcessId(pty->process);
    if (!shell_pid)
        return false;
    if (pid == shell_pid)
        return true;

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;

    have_child_start = process_creation_time(pid, &child_start);
    cur = pid;
    for (int depth = 0; depth < 64; depth++) {
        DWORD parent = find_parent_pid(snap, cur);
        ULONGLONG parent_start = 0;
        if (!parent || parent == cur)
            break;
        if (have_child_start && process_creation_time(parent, &parent_start)) {
            if (parent_start > child_start)
                break;
            child_start = parent_start;
        }
        if (parent == shell_pid) {
            CloseHandle(snap);
            return true;
        }
        if (pty->job) {
            HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent);
            if (ph) {
                BOOL p_in_job = FALSE;
                if (IsProcessInJob(ph, pty->job, &p_in_job) && p_in_job) {
                    CloseHandle(ph);
                    CloseHandle(snap);
                    return true;
                }
                CloseHandle(ph);
            }
        }
        cur = parent;
    }
    CloseHandle(snap);
    return false;
}

/* ------------------------------------------------------------------------- */
/* Close                                                                      */
/* ------------------------------------------------------------------------- */

static void join_io_thread(HANDLE thread)
{
    DWORD result;

    if (!thread)
        return;
    result = WaitForSingleObject(thread, 0);
    while (result == WAIT_TIMEOUT) {
        CancelSynchronousIo(thread);
        result = WaitForSingleObject(thread, PTY_CANCEL_INTERVAL_MS);
    }
    /* Never free the worker's state without confirming termination. */
    if (result != WAIT_OBJECT_0)
        abort();
    CloseHandle(thread);
}

static void pty_free(Pty *pty)
{
    if (!pty)
        return;

    if (pty->lock_ready) {
        EnterCriticalSection(&pty->lock);
        pty->read_state = PTY_READ_DRAIN;
        WakeAllConditionVariable(&pty->has_space);
        LeaveCriticalSection(&pty->lock);
    }
    if (pty->wlock_ready) {
        EnterCriticalSection(&pty->wlock);
        pty->wclosing = true;
        WakeAllConditionVariable(&pty->wcond);
        LeaveCriticalSection(&pty->wlock);
    }
    if (pty->io_stop)
        SetEvent(pty->io_stop);

    join_io_thread(pty->writer);
    /* A serial line has one handle, closed once its reader is done too. */
    if (pty->input != INVALID_HANDLE_VALUE && pty->input != pty->output)
        CloseHandle(pty->input);

    /* Keep the reader and its pipe alive while conhost flushes its output. */
    if (pty->console)
        conpty_api.close(pty->console);
    if (pty->reader) {
        EnterCriticalSection(&pty->lock);
        pty->read_state = PTY_READ_STOP;
        LeaveCriticalSection(&pty->lock);
        join_io_thread(pty->reader);
    }
    if (pty->serial)
        serial_port_close((intptr_t)pty->output);
    else if (pty->output != INVALID_HANDLE_VALUE)
        CloseHandle(pty->output);

    if (pty->io_stop)
        CloseHandle(pty->io_stop);
    if (pty->io_attention)
        CloseHandle(pty->io_attention);

    /* Kill whatever the shell left behind, then make sure the direct child
     * is gone before its handle is released. */
    if (pty->job) {
        CloseHandle(pty->job);
        pty->job = NULL;
    }
    if (pty->process) {
        if (WaitForSingleObject(pty->process, PTY_EXIT_TIMEOUT_MS) !=
            WAIT_OBJECT_0)
            TerminateProcess(pty->process, 1);
        CloseHandle(pty->process);
        pty->process = NULL;
    }

    if (pty->wlock_ready)
        DeleteCriticalSection(&pty->wlock);
    if (pty->lock_ready)
        DeleteCriticalSection(&pty->lock);
    free(pty->wbuf);
    free(pty->ring);
    free(pty);
}

void pty_close(Pty *pty)
{
    pty_free(pty);
}

#endif /* _WIN32 */

/* The one part of a serial line that is the same on every platform. */
Pty *pty_open_serial(const SerialConfig *config, PtyNotifyFn notify,
                     void *notify_userdata, char *error, size_t error_size)
{
    intptr_t device;

    if (error && error_size)
        error[0] = '\0';
    device = serial_port_open(config, error, error_size);
    if (device == SERIAL_INVALID)
        return NULL;
    return pty_attach_serial(device, notify, notify_userdata, error, error_size);
}
