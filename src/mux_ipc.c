/*
 * termica - cross-platform local IPC transport for the multiplexer daemon.
 * See mux_ipc.h.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "mux_ipc.h"
#include "mux_proto.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#endif

static void sanitize_token(const char *src, char *out, size_t cap,
                           const char *fallback)
{
    size_t r, w = 0;

    if (!src || !src[0]) {
        snprintf(out, cap, "%s", fallback);
        return;
    }
    for (r = 0; src[r] && w + 1 < cap; r++) {
        unsigned char c = (unsigned char)src[r];
        if (isalnum(c) || c == '_' || c == '-')
            out[w++] = (char)c;
        else
            out[w++] = '_';
    }
    out[w] = '\0';
    if (w == 0)
        snprintf(out, cap, "%s", fallback);
}

static void get_sanitized_user(char *out, size_t cap)
{
#ifdef _WIN32
    const char *u = SDL_getenv("USERNAME");
#else
    const char *u = SDL_getenv("USER");
#endif
    sanitize_token(u, out, cap, "user");
}

bool mux_ipc_endpoint(const char *session_name, char *out, size_t capacity)
{
    char user[48];
    char sess[64];
    int written;

    if (!out || capacity == 0)
        return false;
    get_sanitized_user(user, sizeof user);
    sanitize_token(session_name, sess, sizeof sess, "default");

#ifdef _WIN32
    written = snprintf(out, capacity, "\\\\.\\pipe\\termica-mux-%s-%s",
                       user, sess);
#else
    {
        const char *rt = SDL_getenv("XDG_RUNTIME_DIR");
        const char *dir = (rt && rt[0]) ? rt : "/tmp";
        written = snprintf(out, capacity, "%s/termica-mux-%s-%s.sock",
                           dir, user, sess);
    }
#endif
    return written > 0 && (size_t)written < capacity;
}

#ifdef _WIN32

struct MuxListener {
    wchar_t    pipe_name[256];
    HANDLE     pending_pipe;
    OVERLAPPED connect_ov;
    bool       connect_pending;
    bool       first_instance;
};

struct MuxConn {
    HANDLE     pipe;
    OVERLAPPED read_ov;
    OVERLAPPED write_ov;
    SDL_Mutex *write_lock;
};

static bool to_wide(const char *utf8, wchar_t *out, size_t wcap)
{
    return MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, (int)wcap) > 0;
}

static MuxConn *wrap_pipe_handle(HANDLE pipe)
{
    MuxConn *c = (MuxConn *)calloc(1, sizeof *c);

    if (!c) {
        CloseHandle(pipe);
        return NULL;
    }
    c->pipe = pipe;
    c->read_ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->write_ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->write_lock = SDL_CreateMutex();
    if (!c->read_ov.hEvent || !c->write_ov.hEvent || !c->write_lock) {
        if (c->read_ov.hEvent) CloseHandle(c->read_ov.hEvent);
        if (c->write_ov.hEvent) CloseHandle(c->write_ov.hEvent);
        if (c->write_lock) SDL_DestroyMutex(c->write_lock);
        CloseHandle(pipe);
        free(c);
        return NULL;
    }
    return c;
}

static bool arm_pending_pipe(MuxListener *l)
{
    DWORD mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;

    if (l->pending_pipe != INVALID_HANDLE_VALUE)
        return true;
    if (l->first_instance)
        mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    l->pending_pipe = CreateNamedPipeW(
        l->pipe_name, mode,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, NULL);
    if (l->pending_pipe == INVALID_HANDLE_VALUE)
        return false;
    l->first_instance = false;
    ResetEvent(l->connect_ov.hEvent);
    l->connect_pending = false;

    if (ConnectNamedPipe(l->pending_pipe, &l->connect_ov)) {
        l->connect_pending = false;
        SetEvent(l->connect_ov.hEvent);
        return true;
    }
    switch (GetLastError()) {
    case ERROR_IO_PENDING:
        l->connect_pending = true;
        return true;
    case ERROR_PIPE_CONNECTED:
        l->connect_pending = false;
        SetEvent(l->connect_ov.hEvent);
        return true;
    default:
        CloseHandle(l->pending_pipe);
        l->pending_pipe = INVALID_HANDLE_VALUE;
        return false;
    }
}

MuxListener *mux_ipc_listen(const char *session_name)
{
    char ep[256];
    MuxListener *l;

    if (!mux_ipc_endpoint(session_name, ep, sizeof ep))
        return NULL;
    l = (MuxListener *)calloc(1, sizeof *l);
    if (!l)
        return NULL;
    l->pending_pipe = INVALID_HANDLE_VALUE;
    l->first_instance = true;
    if (!to_wide(ep, l->pipe_name, sizeof l->pipe_name / sizeof l->pipe_name[0])) {
        free(l);
        return NULL;
    }
    l->connect_ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!l->connect_ov.hEvent || !arm_pending_pipe(l)) {
        if (l->connect_ov.hEvent)
            CloseHandle(l->connect_ov.hEvent);
        free(l);
        return NULL;
    }
    return l;
}

void mux_ipc_listener_close(MuxListener *l)
{
    if (!l)
        return;
    if (l->pending_pipe != INVALID_HANDLE_VALUE) {
        if (l->connect_pending) {
            DWORD dummy = 0;
            CancelIoEx(l->pending_pipe, &l->connect_ov);
            GetOverlappedResult(l->pending_pipe, &l->connect_ov, &dummy, TRUE);
        }
        CloseHandle(l->pending_pipe);
    }
    if (l->connect_ov.hEvent)
        CloseHandle(l->connect_ov.hEvent);
    free(l);
}

MuxConn *mux_ipc_accept(MuxListener *l, int timeout_ms)
{
    DWORD wait_ms;
    DWORD wr;
    DWORD dummy = 0;
    HANDLE client_pipe;

    if (!l)
        return NULL;
    if (!arm_pending_pipe(l))
        return NULL;

    wait_ms = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
    wr = WaitForSingleObject(l->connect_ov.hEvent, wait_ms);
    if (wr != WAIT_OBJECT_0)
        return NULL;

    if (l->connect_pending &&
        !GetOverlappedResult(l->pending_pipe, &l->connect_ov, &dummy, FALSE)) {
        CloseHandle(l->pending_pipe);
        l->pending_pipe = INVALID_HANDLE_VALUE;
        l->connect_pending = false;
        return NULL;
    }

    client_pipe = l->pending_pipe;
    l->pending_pipe = INVALID_HANDLE_VALUE;
    l->connect_pending = false;
    return wrap_pipe_handle(client_pipe);
}

MuxConn *mux_ipc_connect(const char *session_name, int timeout_ms)
{
    char ep[256];
    wchar_t wpipe[256];
    ULONGLONG deadline;

    if (!mux_ipc_endpoint(session_name, ep, sizeof ep))
        return NULL;
    if (!to_wide(ep, wpipe, sizeof wpipe / sizeof wpipe[0]))
        return NULL;

    deadline = timeout_ms > 0 ? GetTickCount64() + (ULONGLONG)timeout_ms : 0;
    for (;;) {
        HANDLE h = CreateFileW(wpipe, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h != INVALID_HANDLE_VALUE)
            return wrap_pipe_handle(h);

        DWORD err = GetLastError();
        if (err != ERROR_PIPE_BUSY) {
            if (timeout_ms <= 0 || GetTickCount64() >= deadline)
                return NULL;
            Sleep(15);
            continue;
        }
        {
            DWORD rem = 50;
            if (timeout_ms > 0) {
                ULONGLONG now = GetTickCount64();
                if (now >= deadline)
                    return NULL;
                rem = (DWORD)(deadline - now);
                if (rem > 100)
                    rem = 100;
            }
            if (!WaitNamedPipeW(wpipe, rem) &&
                GetTickCount64() >= deadline)
                return NULL;
        }
    }
}

void mux_ipc_conn_shutdown(MuxConn *c)
{
    if (!c || c->pipe == INVALID_HANDLE_VALUE)
        return;
    CancelIoEx(c->pipe, NULL);
}

void mux_ipc_conn_close(MuxConn *c)
{
    if (!c)
        return;
    if (c->pipe != INVALID_HANDLE_VALUE) {
        CancelIoEx(c->pipe, NULL);
        CloseHandle(c->pipe);
    }
    if (c->read_ov.hEvent)
        CloseHandle(c->read_ov.hEvent);
    if (c->write_ov.hEvent)
        CloseHandle(c->write_ov.hEvent);
    if (c->write_lock)
        SDL_DestroyMutex(c->write_lock);
    free(c);
}

bool mux_ipc_is_listening(const char *session_name)
{
    char ep[256];
    wchar_t wpipe[256];
    DWORD err;

    if (!mux_ipc_endpoint(session_name, ep, sizeof ep))
        return false;
    if (!to_wide(ep, wpipe, sizeof wpipe / sizeof wpipe[0]))
        return false;
    if (WaitNamedPipeW(wpipe, 10))
        return true;
    err = GetLastError();
    return err == ERROR_SEM_TIMEOUT || err == ERROR_PIPE_BUSY;
}

static int win_read_exact(MuxConn *c, uint8_t *buf, size_t len, int timeout_ms,
                          bool allow_first_timeout)
{
    size_t got_total = 0;

    while (got_total < len) {
        DWORD got = 0;
        BOOL ok;

        ResetEvent(c->read_ov.hEvent);
        ok = ReadFile(c->pipe, buf + got_total, (DWORD)(len - got_total),
                      &got, &c->read_ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING)
                return -1;
            {
                DWORD wait_ms = (got_total == 0 && timeout_ms >= 0)
                                    ? (DWORD)timeout_ms : INFINITE;
                DWORD wr = WaitForSingleObject(c->read_ov.hEvent, wait_ms);
                if (wr == WAIT_TIMEOUT) {
                    DWORD dummy = 0;
                    CancelIoEx(c->pipe, &c->read_ov);
                    if (GetOverlappedResult(c->pipe, &c->read_ov, &dummy, TRUE) &&
                        dummy > 0) {
                        got_total += dummy;
                        continue;
                    }
                    return (got_total == 0 && allow_first_timeout) ? 0 : -1;
                }
                if (wr != WAIT_OBJECT_0)
                    return -1;
                if (!GetOverlappedResult(c->pipe, &c->read_ov, &got, FALSE))
                    return -1;
            }
        }
        if (got == 0)
            return -1;
        got_total += got;
    }
    return 1;
}

static bool win_write_all(MuxConn *c, const uint8_t *buf, size_t len)
{
    size_t sent = 0;

    while (sent < len) {
        DWORD wrote = 0;
        BOOL ok;

        ResetEvent(c->write_ov.hEvent);
        ok = WriteFile(c->pipe, buf + sent, (DWORD)(len - sent),
                       &wrote, &c->write_ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING)
                return false;
            if (!GetOverlappedResult(c->pipe, &c->write_ov, &wrote, TRUE))
                return false;
        }
        if (wrote == 0)
            return false;
        sent += wrote;
    }
    return true;
}

bool mux_ipc_send(MuxConn *c, uint32_t type, const void *payload,
                  uint32_t length)
{
    uint8_t hdr[8];
    bool ok;

    if (!c || c->pipe == INVALID_HANDLE_VALUE || length > MUX_MAX_MSG_BYTES)
        return false;
    mux_put_u32(hdr, type);
    mux_put_u32(hdr + 4, length);

    SDL_LockMutex(c->write_lock);
    ok = win_write_all(c, hdr, sizeof hdr);
    if (ok && length > 0 && payload)
        ok = win_write_all(c, (const uint8_t *)payload, length);
    SDL_UnlockMutex(c->write_lock);
    return ok;
}

int mux_ipc_recv(MuxConn *c, uint32_t *out_type, void **out_payload,
                 uint32_t *out_length, int timeout_ms)
{
    uint8_t hdr[8];
    uint32_t type, len;
    int rc;
    void *buf = NULL;

    if (out_payload)
        *out_payload = NULL;
    if (out_length)
        *out_length = 0;
    if (!c || c->pipe == INVALID_HANDLE_VALUE)
        return -1;

    rc = win_read_exact(c, hdr, sizeof hdr, timeout_ms, timeout_ms >= 0);
    if (rc <= 0)
        return rc;

    type = mux_get_u32(hdr);
    len = mux_get_u32(hdr + 4);
    if (len > MUX_MAX_MSG_BYTES)
        return -1;

    if (len > 0) {
        buf = malloc(len + 1u);
        if (!buf)
            return -1;
        if (win_read_exact(c, (uint8_t *)buf, len, -1, false) <= 0) {
            free(buf);
            return -1;
        }
        ((char *)buf)[len] = '\0';
    }
    if (out_type)
        *out_type = type;
    if (out_payload)
        *out_payload = buf;
    else
        free(buf);
    if (out_length)
        *out_length = len;
    return 1;
}

int mux_ipc_list_sessions(char names[][64], int max_names)
{
    char user[48];
    char prefix[96];
    wchar_t wprefix[96];
    WIN32_FIND_DATAW fd;
    HANDLE hfind;
    size_t prefix_len;
    int count = 0;

    if (!names || max_names <= 0)
        return 0;
    get_sanitized_user(user, sizeof user);
    snprintf(prefix, sizeof prefix, "termica-mux-%s-", user);
    prefix_len = strlen(prefix);
    if (!to_wide(prefix, wprefix, sizeof wprefix / sizeof wprefix[0]))
        return 0;

    hfind = FindFirstFileW(L"\\\\.\\pipe\\*", &fd);
    if (hfind == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (wcsncmp(fd.cFileName, wprefix, prefix_len) == 0) {
            char full[256];
            if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1,
                                    full, sizeof full, NULL, NULL) > 0) {
                const char *sname = full + prefix_len;
                int j;
                bool dup = false;
                for (j = 0; j < count; j++) {
                    if (strcmp(names[j], sname) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (!dup && sname[0]) {
                    SDL_strlcpy(names[count], sname, 64);
                    count++;
                }
            }
        }
    } while (count < max_names && FindNextFileW(hfind, &fd));
    FindClose(hfind);
    return count;
}

bool mux_ipc_spawn_server(const char *session_name, char *error,
                          size_t error_cap)
{
    wchar_t exe[MAX_PATH];
    wchar_t wsess[64];
    wchar_t cmd[512];
    char sess[64];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ULONGLONG deadline;

    sanitize_token(session_name, sess, sizeof sess, "default");
    if (GetModuleFileNameW(NULL, exe, MAX_PATH) == 0) {
        if (error && error_cap)
            snprintf(error, error_cap, "GetModuleFileNameW failed");
        return false;
    }
    if (!to_wide(sess, wsess, sizeof wsess / sizeof wsess[0]))
        return false;
    _snwprintf(cmd, sizeof cmd / sizeof cmd[0], L"\"%ls\" --mux-server %ls",
               exe, wsess);
    cmd[sizeof cmd / sizeof cmd[0] - 1] = L'\0';

    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = INVALID_HANDLE_VALUE;
    si.hStdError = INVALID_HANDLE_VALUE;
    memset(&pi, 0, sizeof pi);
    {
        DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP |
                      CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB;
        BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, flags,
                                 NULL, NULL, &si, &pi);
        if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
            flags &= ~CREATE_BREAKAWAY_FROM_JOB;
            ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, flags,
                                NULL, NULL, &si, &pi);
        }
        if (!ok) {
            if (error && error_cap)
                snprintf(error, error_cap, "CreateProcessW failed (%lu)",
                         (unsigned long)GetLastError());
            return false;
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    deadline = GetTickCount64() + 2500;
    while (GetTickCount64() < deadline) {
        if (mux_ipc_is_listening(sess))
            return true;
        Sleep(20);
    }
    if (error && error_cap)
        snprintf(error, error_cap, "mux server did not start in time");
    return false;
}

#else /* POSIX */

struct MuxListener {
    int  fd;
    char path[256];
};

struct MuxConn {
    int        fd;
    SDL_Mutex *write_lock;
};

static bool fill_sockaddr(const char *path, struct sockaddr_un *sa)
{
    memset(sa, 0, sizeof *sa);
    sa->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof sa->sun_path)
        return false;
    snprintf(sa->sun_path, sizeof sa->sun_path, "%s", path);
    return true;
}

MuxListener *mux_ipc_listen(const char *session_name)
{
    char ep[256];
    struct sockaddr_un sa;
    int fd;
    MuxListener *l;

    if (!mux_ipc_endpoint(session_name, ep, sizeof ep))
        return NULL;
    if (!fill_sockaddr(ep, &sa))
        return NULL;
    if (mux_ipc_is_listening(session_name))
        return NULL;
    unlink(ep);

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return NULL;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return NULL;
    }
    chmod(ep, 0600);
    if (listen(fd, 16) != 0) {
        close(fd);
        unlink(ep);
        return NULL;
    }
    l = (MuxListener *)calloc(1, sizeof *l);
    if (!l) {
        close(fd);
        unlink(ep);
        return NULL;
    }
    l->fd = fd;
    SDL_strlcpy(l->path, ep, sizeof l->path);
    return l;
}

void mux_ipc_listener_close(MuxListener *l)
{
    if (!l)
        return;
    if (l->fd >= 0)
        close(l->fd);
    if (l->path[0])
        unlink(l->path);
    free(l);
}

static MuxConn *wrap_fd(int fd)
{
    MuxConn *c = (MuxConn *)calloc(1, sizeof *c);

    if (!c) {
        close(fd);
        return NULL;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
#endif
    c->fd = fd;
    c->write_lock = SDL_CreateMutex();
    if (!c->write_lock) {
        close(fd);
        free(c);
        return NULL;
    }
    return c;
}

MuxConn *mux_ipc_accept(MuxListener *l, int timeout_ms)
{
    struct pollfd pfd;
    int rc;
    int cfd;

    if (!l || l->fd < 0)
        return NULL;
    pfd.fd = l->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    rc = poll(&pfd, 1, timeout_ms);
    if (rc <= 0 || !(pfd.revents & POLLIN))
        return NULL;
    cfd = accept(l->fd, NULL, NULL);
    if (cfd < 0)
        return NULL;
    return wrap_fd(cfd);
}

MuxConn *mux_ipc_connect(const char *session_name, int timeout_ms)
{
    char ep[256];
    struct sockaddr_un sa;
    int fd;

    (void)timeout_ms;
    if (!mux_ipc_endpoint(session_name, ep, sizeof ep))
        return NULL;
    if (!fill_sockaddr(ep, &sa))
        return NULL;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return NULL;
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return NULL;
    }
    return wrap_fd(fd);
}

void mux_ipc_conn_shutdown(MuxConn *c)
{
    if (!c || c->fd < 0)
        return;
    shutdown(c->fd, SHUT_RDWR);
}

void mux_ipc_conn_close(MuxConn *c)
{
    if (!c)
        return;
    if (c->fd >= 0) {
        shutdown(c->fd, SHUT_RDWR);
        close(c->fd);
    }
    if (c->write_lock)
        SDL_DestroyMutex(c->write_lock);
    free(c);
}

bool mux_ipc_is_listening(const char *session_name)
{
    MuxConn *c = mux_ipc_connect(session_name, 50);

    if (!c)
        return false;
    mux_ipc_conn_close(c);
    return true;
}

static int posix_read_exact(int fd, uint8_t *buf, size_t len, int timeout_ms,
                            bool allow_first_timeout)
{
    size_t got_total = 0;

    while (got_total < len) {
        ssize_t n;
        if (got_total == 0 && timeout_ms >= 0) {
            struct pollfd pfd;
            int pr;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            pr = poll(&pfd, 1, timeout_ms);
            if (pr == 0 && allow_first_timeout)
                return 0;
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                return -1;
            }
        }
        n = read(fd, buf + got_total, len - got_total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        got_total += (size_t)n;
    }
    return 1;
}

static bool posix_write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t sent = 0;

    while (sent < len) {
        int flags = 0;
        ssize_t n;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
        n = send(fd, buf + sent, len - sent, flags);
#else
        (void)flags;
        n = write(fd, buf + sent, len - sent);
#endif
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        sent += (size_t)n;
    }
    return true;
}

bool mux_ipc_send(MuxConn *c, uint32_t type, const void *payload,
                  uint32_t length)
{
    uint8_t hdr[8];
    bool ok;

    if (!c || c->fd < 0 || length > MUX_MAX_MSG_BYTES)
        return false;
    mux_put_u32(hdr, type);
    mux_put_u32(hdr + 4, length);

    SDL_LockMutex(c->write_lock);
    ok = posix_write_all(c->fd, hdr, sizeof hdr);
    if (ok && length > 0 && payload)
        ok = posix_write_all(c->fd, (const uint8_t *)payload, length);
    SDL_UnlockMutex(c->write_lock);
    return ok;
}

int mux_ipc_recv(MuxConn *c, uint32_t *out_type, void **out_payload,
                 uint32_t *out_length, int timeout_ms)
{
    uint8_t hdr[8];
    uint32_t type, len;
    int rc;
    void *buf = NULL;

    if (out_payload)
        *out_payload = NULL;
    if (out_length)
        *out_length = 0;
    if (!c || c->fd < 0)
        return -1;

    rc = posix_read_exact(c->fd, hdr, sizeof hdr, timeout_ms, timeout_ms >= 0);
    if (rc <= 0)
        return rc;

    type = mux_get_u32(hdr);
    len = mux_get_u32(hdr + 4);
    if (len > MUX_MAX_MSG_BYTES)
        return -1;

    if (len > 0) {
        buf = malloc(len + 1u);
        if (!buf)
            return -1;
        if (posix_read_exact(c->fd, (uint8_t *)buf, len, -1, false) <= 0) {
            free(buf);
            return -1;
        }
        ((char *)buf)[len] = '\0';
    }
    if (out_type)
        *out_type = type;
    if (out_payload)
        *out_payload = buf;
    else
        free(buf);
    if (out_length)
        *out_length = len;
    return 1;
}

int mux_ipc_list_sessions(char names[][64], int max_names)
{
    char user[48];
    char prefix[96];
    const char *rt = SDL_getenv("XDG_RUNTIME_DIR");
    const char *dir = (rt && rt[0]) ? rt : "/tmp";
    DIR *d;
    struct dirent *ent;
    size_t plen;
    int count = 0;

    if (!names || max_names <= 0)
        return 0;
    get_sanitized_user(user, sizeof user);
    snprintf(prefix, sizeof prefix, "termica-mux-%s-", user);
    plen = strlen(prefix);
    d = opendir(dir);
    if (!d)
        return 0;
    while (count < max_names && (ent = readdir(d)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        if (nlen > plen + 5 && strncmp(ent->d_name, prefix, plen) == 0 &&
            strcmp(ent->d_name + nlen - 5, ".sock") == 0) {
            size_t slen = nlen - plen - 5;
            if (slen > 0 && slen < 64) {
                memcpy(names[count], ent->d_name + plen, slen);
                names[count][slen] = '\0';
                if (mux_ipc_is_listening(names[count]))
                    count++;
            }
        }
    }
    closedir(d);
    return count;
}

bool mux_ipc_spawn_server(const char *session_name, char *error,
                          size_t error_cap)
{
    char sess[64];
    pid_t pid;
    uint64_t start;

    sanitize_token(session_name, sess, sizeof sess, "default");
    pid = fork();
    if (pid < 0) {
        if (error && error_cap)
            snprintf(error, error_cap, "fork failed");
        return false;
    }
    if (pid == 0) {
        const char *exe = "/proc/self/exe";
        setsid();
        execl(exe, "termica", "--mux-server", sess, (char *)NULL);
        execlp("termica", "termica", "--mux-server", sess, (char *)NULL);
        _exit(127);
    }

    start = SDL_GetTicks();
    while (SDL_GetTicks() - start < 2500) {
        if (mux_ipc_is_listening(sess))
            return true;
        SDL_Delay(20);
    }
    if (error && error_cap)
        snprintf(error, error_cap, "mux server did not start in time");
    return false;
}

#endif
