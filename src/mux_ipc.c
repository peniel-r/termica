#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "mux_ipc.h"
#include "mux_proto.h"

#include <stdio.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#endif

#define MUX_BACKLOG 16
#define MUX_RETRY_MS 10

typedef struct Deadline {
    uint64_t end_ms;
    bool poll;
} Deadline;

static uint64_t monotonic_ms(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
#endif
}

static Deadline deadline_after(int ms)
{
    return (Deadline){ms < 0 ? UINT64_MAX : monotonic_ms() + (uint64_t)ms, ms == 0};
}

static int deadline_remaining(Deadline d)
{
    if (d.end_ms == UINT64_MAX)
        return -1;
    const uint64_t now = monotonic_ms();
    return now < d.end_ms ? (int)(d.end_ms - now) : 0;
}

static bool deadline_expired(Deadline d)
{
    return !d.poll && deadline_remaining(d) == 0;
}

static bool retry_before(Deadline d)
{
    const int remaining = deadline_remaining(d);
    if (remaining <= 0)
        return false;
    const int delay = remaining < MUX_RETRY_MS ? remaining : MUX_RETRY_MS;
#ifdef _WIN32
    Sleep((DWORD)delay);
#else
    const struct timespec wait = {.tv_nsec = (long)delay * 1000000L};
    nanosleep(&wait, NULL);
#endif
    return !deadline_expired(d);
}

static bool canonical_name(const char *name, char out[MUX_IPC_NAME_CAP])
{
    if (!name || !*name)
        return false;
    for (size_t i = 0; i < MUX_IPC_NAME_CAP; ++i) {
        char c = name[i];
        if (c == '\0') {
            out[i] = c;
            return true;
        }
        if (c >= 'A' && c <= 'Z')
            c = (char)(c + ('a' - 'A'));
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
        out[i] = c;
    }
    return false;
}

#ifdef _WIN32

#define PIPE_ROOT "\\\\.\\pipe\\"
#define PIPE_PREFIX "termica-mux-"
#define PIPE_CHUNK_BYTES 65536u

typedef union UserSid {
    SID align;
    BYTE bytes[SECURITY_MAX_SID_SIZE];
} UserSid;

struct MuxListener {
    UserSid user;
    char path[MUX_IPC_ENDPOINT_CAP];
    HANDLE pipe;
    HANDLE stop;
    OVERLAPPED accept;
    bool pending;
};

struct MuxConn {
    HANDLE pipe;
    HANDLE stop;
    HANDLE read_event;
    HANDLE write_event;
    HANDLE writer;
};

static bool current_sid(UserSid *user)
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    union {
        TOKEN_USER user;
        BYTE bytes[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    } info;
    DWORD length;
    const bool ok = GetTokenInformation(token, TokenUser, &info, sizeof info, &length) &&
                    CopySid(sizeof user->bytes, user->bytes, info.user.User.Sid);
    CloseHandle(token);
    return ok;
}

static size_t user_pipe_prefix(const UserSid *user, char *out, size_t cap)
{
    static const char hex[] = "0123456789abcdef";
    size_t pos = sizeof(PIPE_ROOT PIPE_PREFIX) - 1;
    const DWORD len = GetLengthSid((PSID)user->bytes);
    if (pos + (size_t)len * 2 + 1 > cap)
        return 0;
    memcpy(out, PIPE_ROOT PIPE_PREFIX, pos);
    for (DWORD i = 0; i < len; ++i) {
        out[pos++] = hex[user->bytes[i] >> 4];
        out[pos++] = hex[user->bytes[i] & 15];
    }
    out[pos++] = '-';
    return pos;
}

static bool pipe_path(const UserSid *user, const char *name, char *out, size_t cap)
{
    char session[MUX_IPC_NAME_CAP];
    if (!out || !canonical_name(name, session))
        return false;
    const size_t size = strlen(session) + 1;
    if (size >= cap)
        return false;
    const size_t prefix = user_pipe_prefix(user, out, cap - size);
    if (!prefix)
        return false;
    memcpy(out + prefix, session, size);
    return true;
}

bool mux_ipc_endpoint(const char *session_name, char *out, size_t capacity)
{
    UserSid user;
    return current_sid(&user) && pipe_path(&user, session_name, out, capacity);
}

static HANDLE new_pipe(MuxListener *l, bool first)
{
    /* The default pipe DACL grants access to other accounts. Use only our SID. */
    union {
        ACL align;
        BYTE bytes[sizeof(ACL) + offsetof(ACCESS_ALLOWED_ACE, SidStart) + SECURITY_MAX_SID_SIZE];
    } acl;
    SECURITY_DESCRIPTOR sd;
    if (!InitializeAcl(&acl.align, sizeof acl, ACL_REVISION) ||
        !AddAccessAllowedAce(&acl.align, ACL_REVISION, GENERIC_ALL, l->user.bytes) ||
        !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&sd, l->user.bytes, FALSE) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, &acl.align, FALSE))
        return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa = {sizeof sa, &sd, FALSE};
    const DWORD access = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                         (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    return CreateNamedPipeA(l->path, access,
                           PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                           PIPE_UNLIMITED_INSTANCES, PIPE_CHUNK_BYTES, PIPE_CHUNK_BYTES, 0, &sa);
}

static bool arm_pipe(MuxListener *l, bool first)
{
    l->pipe = new_pipe(l, first);
    if (l->pipe == INVALID_HANDLE_VALUE)
        return false;
    const HANDLE event = l->accept.hEvent;
    ResetEvent(event);
    l->accept = (OVERLAPPED){.hEvent = event};
    if (ConnectNamedPipe(l->pipe, &l->accept)) {
        SetEvent(event);
        return true;
    }
    switch (GetLastError()) {
    case ERROR_PIPE_CONNECTED:
        SetEvent(event);
        return true;
    case ERROR_IO_PENDING:
        l->pending = true;
        return true;
    default:
        CloseHandle(l->pipe);
        l->pipe = INVALID_HANDLE_VALUE;
        return false;
    }
}

static DWORD wait_for_stop_or(HANDLE stop, HANDLE ready, Deadline d)
{
    const HANDLE events[] = {stop, ready};
    return WaitForMultipleObjects(2, events, FALSE, (DWORD)deadline_remaining(d));
}

MuxListener *mux_ipc_listen(const char *session_name)
{
    UserSid user;
    char path[MUX_IPC_ENDPOINT_CAP];
    if (!current_sid(&user) || !pipe_path(&user, session_name, path, sizeof path))
        return NULL;
    MuxListener *l = calloc(1, sizeof *l);
    if (!l)
        return NULL;
    l->user = user;
    memcpy(l->path, path, strlen(path) + 1);
    l->pipe = INVALID_HANDLE_VALUE;
    l->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    l->accept.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!l->stop || !l->accept.hEvent || !arm_pipe(l, true)) {
        mux_ipc_listener_close(l);
        return NULL;
    }
    return l;
}

void mux_ipc_listener_shutdown(MuxListener *l)
{
    if (l)
        SetEvent(l->stop);
}

void mux_ipc_listener_close(MuxListener *l)
{
    if (!l)
        return;
    if (l->pipe != INVALID_HANDLE_VALUE) {
        if (l->pending) {
            DWORD ignored;
            CancelIoEx(l->pipe, &l->accept);
            GetOverlappedResult(l->pipe, &l->accept, &ignored, TRUE);
        }
        CloseHandle(l->pipe);
    }
    if (l->accept.hEvent)
        CloseHandle(l->accept.hEvent);
    if (l->stop)
        CloseHandle(l->stop);
    free(l);
}

static MuxConn *wrap_pipe(HANDLE handle)
{
    MuxConn *c = calloc(1, sizeof *c);
    if (!c) {
        CloseHandle(handle);
        return NULL;
    }
    c->pipe = handle;
    c->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->read_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->write_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->writer = CreateSemaphoreW(NULL, 1, 1, NULL);
    if (!c->stop || !c->read_event || !c->write_event || !c->writer) {
        mux_ipc_conn_close(c);
        return NULL;
    }
    return c;
}

MuxConn *mux_ipc_accept(MuxListener *l, int timeout_ms)
{
    if (!l)
        return NULL;
    const Deadline d = deadline_after(timeout_ms);
    while (!deadline_expired(d)) {
        if (wait_for_stop_or(l->stop, l->accept.hEvent, d) != WAIT_OBJECT_0 + 1)
            return NULL;
        DWORD ignored;
        const bool connected = !l->pending || GetOverlappedResult(l->pipe, &l->accept, &ignored, FALSE);
        l->pending = false;
        HANDLE accepted = l->pipe;
        /* Keep the current instance alive until its replacement has claimed the name. */
        if (!arm_pipe(l, false)) {
            CloseHandle(accepted);
            mux_ipc_listener_shutdown(l);
            return NULL;
        }
        if (connected && WaitForSingleObject(l->stop, 0) == WAIT_TIMEOUT)
            return wrap_pipe(accepted);
        CloseHandle(accepted);
        if (d.poll)
            return NULL;
    }
    return NULL;
}

MuxConn *mux_ipc_connect(const char *session_name, int timeout_ms)
{
    if (timeout_ms < 0)
        return NULL;
    const Deadline d = deadline_after(timeout_ms);
    UserSid user;
    char path[MUX_IPC_ENDPOINT_CAP];
    if (!current_sid(&user) || !pipe_path(&user, session_name, path, sizeof path))
        return NULL;
    while (!deadline_expired(d)) {
        const HANDLE pipe = CreateFileA(path, FILE_READ_DATA | FILE_WRITE_DATA | READ_CONTROL | SYNCHRONIZE,
                                        0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED |
                                        SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (pipe != INVALID_HANDLE_VALUE) {
            /* A foreign account can squat on the name, not authenticate as its owner. */
            PSID owner = NULL;
            PSECURITY_DESCRIPTOR sd = NULL;
            const bool ours = GetSecurityInfo(pipe, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                              &owner, NULL, NULL, NULL, &sd) == ERROR_SUCCESS &&
                              owner && EqualSid(owner, user.bytes);
            if (sd)
                LocalFree(sd);
            if (ours && !deadline_expired(d))
                return wrap_pipe(pipe);
            CloseHandle(pipe);
            return NULL;
        }
        const DWORD err = GetLastError();
        if ((err != ERROR_FILE_NOT_FOUND && err != ERROR_PIPE_BUSY) || !retry_before(d))
            return NULL;
    }
    return NULL;
}

bool mux_ipc_is_listening(const char *session_name)
{
    char path[MUX_IPC_ENDPOINT_CAP];
    if (!mux_ipc_endpoint(session_name, path, sizeof path))
        return false;
    /* A non-invasive hint: ownership is authenticated by connect, not this probe. */
    return WaitNamedPipeA(path, 1) || GetLastError() == ERROR_SEM_TIMEOUT;
}

int mux_ipc_list_sessions(char names[][MUX_IPC_NAME_CAP], int max_names)
{
    UserSid user;
    if (!names || max_names <= 0 || !current_sid(&user))
        return 0;
    char path[MUX_IPC_ENDPOINT_CAP];
    const size_t suffix = user_pipe_prefix(&user, path, sizeof path - 2);
    if (!suffix)
        return 0;
    memcpy(path + suffix, "*", 2);
    WIN32_FIND_DATAA entry;
    HANDLE find = FindFirstFileA(path, &entry);
    if (find == INVALID_HANDLE_VALUE)
        return 0;
    const size_t prefix = suffix - (sizeof(PIPE_ROOT) - 1);
    int count = 0;
    do {
        char session[MUX_IPC_NAME_CAP];
        if (strlen(entry.cFileName) <= prefix ||
            memcmp(entry.cFileName, path + sizeof(PIPE_ROOT) - 1, prefix) != 0 ||
            !canonical_name(entry.cFileName + prefix, session))
            continue;
        int i = 0;
        while (i < count && strcmp(names[i], session) != 0)
            ++i;
        if (i == count)
            memcpy(names[count++], session, strlen(session) + 1);
    } while (count < max_names && FindNextFileA(find, &entry));
    FindClose(find);
    return count;
}

void mux_ipc_conn_shutdown(MuxConn *c)
{
    if (c)
        SetEvent(c->stop);
}

void mux_ipc_conn_close(MuxConn *c)
{
    if (!c)
        return;
    CloseHandle(c->pipe);
    if (c->stop)
        CloseHandle(c->stop);
    if (c->read_event)
        CloseHandle(c->read_event);
    if (c->write_event)
        CloseHandle(c->write_event);
    if (c->writer)
        CloseHandle(c->writer);
    free(c);
}

static bool writer_enter(MuxConn *c, Deadline d)
{
    return !deadline_expired(d) && wait_for_stop_or(c->stop, c->writer, d) == WAIT_OBJECT_0 + 1;
}

static void writer_leave(MuxConn *c)
{
    ReleaseSemaphore(c->writer, 1, NULL);
}

static int conn_io(MuxConn *c, bool writing, const void *buffer, size_t size, Deadline d)
{
    if (WaitForSingleObject(c->stop, 0) != WAIT_TIMEOUT)
        return -1;
    if (deadline_expired(d))
        return 0;
    const HANDLE event = writing ? c->write_event : c->read_event;
    OVERLAPPED ov = {.hEvent = event};
    const DWORD requested = (DWORD)(size < PIPE_CHUNK_BYTES ? size : PIPE_CHUNK_BYTES);
    const BOOL done = writing ? WriteFile(c->pipe, buffer, requested, NULL, &ov) :
                                ReadFile(c->pipe, (void *)buffer, requested, NULL, &ov);
    DWORD wait = WAIT_OBJECT_0 + 1;
    if (!done) {
        if (GetLastError() != ERROR_IO_PENDING)
            return -1;
        wait = wait_for_stop_or(c->stop, event, d);
        if (wait != WAIT_OBJECT_0 + 1)
            CancelIoEx(c->pipe, &ov);
    }
    /* Always reap an issued operation before releasing its stack and buffer. */
    DWORD bytes;
    const BOOL ok = GetOverlappedResult(c->pipe, &ov, &bytes, !done);
    if (wait != WAIT_OBJECT_0 + 1 && wait != WAIT_TIMEOUT)
        return -1;
    if (wait == WAIT_TIMEOUT && !ok && GetLastError() == ERROR_OPERATION_ABORTED)
        return 0;
    return ok && bytes ? (int)bytes : -1;
}

#else /* POSIX */

#define MUX_DIR_CAP 40u
#define MUX_FILE_CAP (MUX_IPC_NAME_CAP + sizeof ".sock" - 1u)

struct MuxListener {
    int fd;
    int stop[2];
    int dir;
    int lock;
    char file[MUX_FILE_CAP];
    dev_t device;
    ino_t inode;
    atomic_bool stopped;
};

struct MuxConn {
    int fd;
    pthread_mutex_t mutex;
    pthread_cond_t writer_ready;
    bool writing;
    atomic_bool stopped;
};

static void user_dir(char out[MUX_DIR_CAP])
{
    snprintf(out, MUX_DIR_CAP, "/tmp/termica-mux-%ju", (uintmax_t)geteuid());
}

static bool socket_file(const char *name, char out[MUX_FILE_CAP])
{
    if (!canonical_name(name, out))
        return false;
    memcpy(out + strlen(out), ".sock", sizeof ".sock");
    return true;
}

static bool socket_path(const char *dir, const char *file, char *out, size_t cap)
{
    if (!out || !cap)
        return false;
    const int len = snprintf(out, cap, "%s/%s", dir, file);
    return len > 0 && (size_t)len < cap && (size_t)len < sizeof ((struct sockaddr_un *)0)->sun_path;
}

bool mux_ipc_endpoint(const char *session_name, char *out, size_t capacity)
{
    char dir[MUX_DIR_CAP];
    char file[MUX_FILE_CAP];
    user_dir(dir);
    return socket_file(session_name, file) && socket_path(dir, file, out, capacity);
}

static socklen_t socket_addr(struct sockaddr_un *addr)
{
    addr->sun_family = AF_UNIX;
    const socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(addr->sun_path) + 1);
#ifdef __APPLE__
    addr->sun_len = (uint8_t)len;
#endif
    return len;
}

static int open_user_dir(const char *path, bool create)
{
    if (create && mkdir(path, 0700) < 0 && errno != EEXIST)
        return -1;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_uid == geteuid() && (st.st_mode & 07777) == 0700)
        return fd;
    close(fd);
    errno = EACCES;
    return -1;
}

static bool private_socket(const struct stat *st)
{
    return S_ISSOCK(st->st_mode) && st->st_uid == geteuid() && (st->st_mode & 07777) == 0600;
}

static int open_session_lock(int dir, const char *file, bool create)
{
    char path[MUX_FILE_CAP];
    const size_t base = strlen(file) - (sizeof ".sock" - 1);
    memcpy(path, file, base);
    memcpy(path + base, ".lock", sizeof ".lock");
    const int flags = O_RDWR | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW;
    const int fd = openat(dir, path, flags | (create ? O_CREAT : 0), 0600);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
        st.st_uid == geteuid() && (st.st_mode & 07777) == 0600)
        return fd;
    close(fd);
    return -1;
}

#ifndef __linux__
static bool configure_fd(int fd)
{
    return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 && fcntl(fd, F_SETFL, O_NONBLOCK) == 0;
}
#endif

static int new_socket(void)
{
#ifdef __linux__
    return socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
#else
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0 && !configure_fd(fd)) {
        close(fd);
        return -1;
    }
    return fd;
#endif
}

static bool stop_pipe(int fd[2])
{
#ifdef __linux__
    return pipe2(fd, O_CLOEXEC | O_NONBLOCK) == 0;
#else
    if (pipe(fd) < 0)
        return false;
    if (configure_fd(fd[0]) && configure_fd(fd[1]))
        return true;
    close(fd[0]);
    close(fd[1]);
    return false;
#endif
}

static bool same_user_peer(int fd)
{
#ifdef __linux__
    struct ucred peer;
    socklen_t len = sizeof peer;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0 &&
           len == sizeof peer && peer.uid == geteuid();
#else
    uid_t uid;
    gid_t gid;
    return getpeereid(fd, &uid, &gid) == 0 && uid == geteuid();
#endif
}

static int fd_wait(int fd, short events, int stop, Deadline d)
{
    struct pollfd fds[] = {{.fd = fd, .events = events}, {.fd = stop, .events = POLLIN}};
    for (;;) {
        const int remaining = deadline_remaining(d);
        if (!d.poll && remaining == 0)
            return 0;
        const int rc = poll(fds, stop < 0 ? 1 : 2, remaining);
        if (rc < 0 && errno == EINTR) {
            if (d.poll)
                return 0;
            continue;
        }
        if (fds[1].revents || (fds[0].revents & POLLNVAL))
            return -1;
        return rc;
    }
}

MuxListener *mux_ipc_listen(const char *session_name)
{
    char dir[MUX_DIR_CAP];
    char file[MUX_FILE_CAP];
    struct sockaddr_un addr = {0};
    user_dir(dir);
    if (!socket_file(session_name, file) || !socket_path(dir, file, addr.sun_path, sizeof addr.sun_path))
        return NULL;
    const socklen_t addr_len = socket_addr(&addr);
    int dir_fd = open_user_dir(dir, true);
    if (dir_fd < 0)
        return NULL;
    int lock_fd = open_session_lock(dir_fd, file, true);
    int fd = -1;
    bool bound = false;
    MuxListener *l = NULL;
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) < 0)
        goto fail;

    /* Keep the lockfile inode across daemon lifetimes. Only the lock holder
     * may remove a crashed listener's socket or publish a replacement. */
    struct stat st;
    if (fstatat(dir_fd, file, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid != geteuid() || unlinkat(dir_fd, file, 0) < 0)
            goto fail;
    } else if (errno != ENOENT) {
        goto fail;
    }
    fd = new_socket();
    if (fd < 0 || bind(fd, (const struct sockaddr *)&addr, addr_len) < 0)
        goto fail;
    bound = true;
    if (listen(fd, MUX_BACKLOG) < 0 ||
        fchmodat(dir_fd, file, 0600, 0) < 0 ||
        fstatat(dir_fd, file, &st, AT_SYMLINK_NOFOLLOW) < 0)
        goto fail;
    l = malloc(sizeof *l);
    if (!l || !stop_pipe(l->stop))
        goto fail;
    l->fd = fd;
    l->dir = dir_fd;
    l->lock = lock_fd;
    l->device = st.st_dev;
    l->inode = st.st_ino;
    atomic_init(&l->stopped, false);
    memcpy(l->file, file, strlen(file) + 1);
    return l;

fail:
    free(l);
    if (bound)
        unlinkat(dir_fd, file, 0);
    if (fd >= 0)
        close(fd);
    if (lock_fd >= 0)
        close(lock_fd);
    close(dir_fd);
    return NULL;
}

void mux_ipc_listener_shutdown(MuxListener *l)
{
    if (!l || atomic_exchange(&l->stopped, true))
        return;
    ssize_t rc;
    do {
        rc = write(l->stop[1], "\0", 1);
    } while (rc < 0 && errno == EINTR);
}

void mux_ipc_listener_close(MuxListener *l)
{
    if (!l)
        return;
    struct stat st;
    if (fstatat(l->dir, l->file, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
        st.st_dev == l->device && st.st_ino == l->inode)
        unlinkat(l->dir, l->file, 0);
    close(l->fd);
    close(l->stop[0]);
    close(l->stop[1]);
    close(l->lock);
    close(l->dir);
    free(l);
}

static MuxConn *wrap_fd(int fd)
{
#ifdef SO_NOSIGPIPE
    const int on = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on) < 0) {
        close(fd);
        return NULL;
    }
#endif
    MuxConn *c = malloc(sizeof *c);
    if (!c) {
        close(fd);
        return NULL;
    }
    c->fd = fd;
    c->writing = false;
    atomic_init(&c->stopped, false);
    if (pthread_mutex_init(&c->mutex, NULL) != 0)
        goto fail;
#ifdef __linux__
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0)
        goto fail_mutex;
    int rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (rc == 0)
        rc = pthread_cond_init(&c->writer_ready, &attr);
    pthread_condattr_destroy(&attr);
#else
    const int rc = pthread_cond_init(&c->writer_ready, NULL);
#endif
    if (rc == 0)
        return c;

fail_mutex:
    pthread_mutex_destroy(&c->mutex);
fail:
    close(fd);
    free(c);
    return NULL;
}

MuxConn *mux_ipc_accept(MuxListener *l, int timeout_ms)
{
    if (!l)
        return NULL;
    const Deadline d = deadline_after(timeout_ms);
    while (!atomic_load(&l->stopped) && fd_wait(l->fd, POLLIN, l->stop[0], d) > 0) {
#ifdef __linux__
        const int fd = accept4(l->fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
        const int fd = accept(l->fd, NULL, NULL);
#endif
        if (fd < 0) {
            if (!d.poll && (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED))
                continue;
            return NULL;
        }
#ifndef __linux__
        if (!configure_fd(fd)) {
            close(fd);
            return NULL;
        }
#endif
        if (!atomic_load(&l->stopped) && same_user_peer(fd))
            return wrap_fd(fd);
        close(fd);
        if (d.poll)
            break;
    }
    return NULL;
}

static int connect_socket(const char *dir, const char *file, const struct sockaddr_un *addr,
                          socklen_t addr_len, Deadline d)
{
    const int dir_fd = open_user_dir(dir, false);
    if (dir_fd < 0)
        return -1;
    struct stat st;
    const int rc = fstatat(dir_fd, file, &st, AT_SYMLINK_NOFOLLOW);
    const int stat_error = errno;
    close(dir_fd);
    if (rc < 0) {
        errno = stat_error;
        return -1;
    }
    if (!private_socket(&st)) {
        /* The socket pathname appears at bind, before the listener publishes it. */
        errno = S_ISSOCK(st.st_mode) && st.st_uid == geteuid() ? EAGAIN : EACCES;
        return -1;
    }
    const int fd = new_socket();
    if (fd < 0)
        return -1;
    if (connect(fd, (const struct sockaddr *)addr, addr_len) == 0)
        return fd;
    int error = errno;
    if (error == EINPROGRESS || error == EINTR) {
        if (fd_wait(fd, POLLOUT, -1, d) > 0) {
            socklen_t len = sizeof error;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0)
                error = errno;
            if (error == 0)
                return fd;
        } else {
            error = ETIMEDOUT;
        }
    }
    close(fd);
    errno = error;
    return -1;
}

MuxConn *mux_ipc_connect(const char *session_name, int timeout_ms)
{
    if (timeout_ms < 0)
        return NULL;
    const Deadline d = deadline_after(timeout_ms);
    char dir[MUX_DIR_CAP];
    char file[MUX_FILE_CAP];
    struct sockaddr_un addr = {0};
    user_dir(dir);
    if (!socket_file(session_name, file) || !socket_path(dir, file, addr.sun_path, sizeof addr.sun_path))
        return NULL;
    const socklen_t addr_len = socket_addr(&addr);
    while (!deadline_expired(d)) {
        const int fd = connect_socket(dir, file, &addr, addr_len, d);
        if (fd >= 0) {
            if (same_user_peer(fd) && !deadline_expired(d))
                return wrap_fd(fd);
            close(fd);
            return NULL;
        }
        if ((errno != ENOENT && errno != ECONNREFUSED && errno != EAGAIN) || !retry_before(d))
            return NULL;
    }
    return NULL;
}

static bool active_socket(int dir, const char *file)
{
    struct stat st;
    if (fstatat(dir, file, &st, AT_SYMLINK_NOFOLLOW) < 0 || !private_socket(&st))
        return false;
    const int lock = open_session_lock(dir, file, false);
    if (lock < 0)
        return false;
    const bool active = flock(lock, LOCK_EX | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    close(lock);
    return active;
}

bool mux_ipc_is_listening(const char *session_name)
{
    char file[MUX_FILE_CAP];
    if (!socket_file(session_name, file))
        return false;
    char path[MUX_DIR_CAP];
    user_dir(path);
    const int dir = open_user_dir(path, false);
    if (dir < 0)
        return false;
    const bool active = active_socket(dir, file);
    close(dir);
    return active;
}

int mux_ipc_list_sessions(char names[][MUX_IPC_NAME_CAP], int max_names)
{
    if (!names || max_names <= 0)
        return 0;
    char path[MUX_DIR_CAP];
    user_dir(path);
    const int fd = open_user_dir(path, false);
    if (fd < 0)
        return 0;
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return 0;
    }
    int count = 0;
    struct dirent *entry;
    while (count < max_names && (entry = readdir(dir))) {
        const size_t len = strlen(entry->d_name);
        const size_t ext = sizeof ".sock" - 1;
        if (len <= ext || len >= MUX_FILE_CAP || strcmp(entry->d_name + len - ext, ".sock") != 0)
            continue;
        char session[MUX_IPC_NAME_CAP];
        char canonical[MUX_IPC_NAME_CAP];
        memcpy(session, entry->d_name, len - ext);
        session[len - ext] = '\0';
        if (canonical_name(session, canonical) && strcmp(session, canonical) == 0 &&
            active_socket(fd, entry->d_name))
            memcpy(names[count++], session, len - ext + 1);
    }
    closedir(dir);
    return count;
}

void mux_ipc_conn_shutdown(MuxConn *c)
{
    if (!c || atomic_exchange(&c->stopped, true))
        return;
    shutdown(c->fd, SHUT_RDWR);
    pthread_mutex_lock(&c->mutex);
    pthread_cond_broadcast(&c->writer_ready);
    pthread_mutex_unlock(&c->mutex);
}

void mux_ipc_conn_close(MuxConn *c)
{
    if (!c)
        return;
    close(c->fd);
    pthread_cond_destroy(&c->writer_ready);
    pthread_mutex_destroy(&c->mutex);
    free(c);
}

static bool writer_enter(MuxConn *c, Deadline d)
{
    pthread_mutex_lock(&c->mutex);
    while (c->writing && !atomic_load(&c->stopped)) {
        const int remaining = deadline_remaining(d);
        if (remaining == 0)
            break;
#ifdef __APPLE__
        const struct timespec until = {remaining / 1000, (long)(remaining % 1000) * 1000000L};
        if (pthread_cond_timedwait_relative_np(&c->writer_ready, &c->mutex, &until) != 0)
            break;
#else
        const struct timespec until = {(time_t)(d.end_ms / 1000), (long)(d.end_ms % 1000) * 1000000L};
        if (pthread_cond_timedwait(&c->writer_ready, &c->mutex, &until) != 0)
            break;
#endif
    }
    const bool ready = !c->writing && !atomic_load(&c->stopped) && !deadline_expired(d);
    if (ready)
        c->writing = true;
    pthread_mutex_unlock(&c->mutex);
    return ready;
}

static void writer_leave(MuxConn *c)
{
    pthread_mutex_lock(&c->mutex);
    c->writing = false;
    pthread_cond_signal(&c->writer_ready);
    pthread_mutex_unlock(&c->mutex);
}

static int conn_io(MuxConn *c, bool writing, const void *buffer, size_t size, Deadline d)
{
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    while (!atomic_load(&c->stopped)) {
        if (deadline_expired(d))
            return 0;
        const ssize_t n = writing ? send(c->fd, buffer, size, flags) :
                                    recv(c->fd, (void *)buffer, size, 0);
        if (n >= 0)
            return n > 0 ? (int)n : -1;
        if (errno == EINTR) {
            if (d.poll)
                return 0;
            continue;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK)
            return -1;
        if (d.poll)
            return 0;
        const int rc = fd_wait(c->fd, writing ? POLLOUT : POLLIN, -1, d);
        if (rc <= 0)
            return rc;
    }
    return -1;
}

#endif

static bool transfer_exact(MuxConn *c, bool writing, const uint8_t *bytes, size_t size, Deadline d)
{
    while (size) {
        const int n = conn_io(c, writing, bytes, size, d);
        if (n <= 0)
            return false;
        bytes += n;
        size -= (size_t)n;
    }
    return true;
}

bool mux_ipc_send_timeout(MuxConn *c, uint32_t type, const void *payload, uint32_t length, int timeout_ms)
{
    if (!c || length > MUX_MAX_MSG_BYTES || (length && !payload) || timeout_ms < 0)
        return false;
    const Deadline d = deadline_after(timeout_ms);
    if (!writer_enter(c, d))
        return false;
    uint8_t header[MUX_FRAME_HEADER_BYTES];
    mux_put_u32(header, type);
    mux_put_u32(header + 4, length);
    const bool ok = transfer_exact(c, true, header, sizeof header, d) &&
                    transfer_exact(c, true, payload, length, d);
    if (!ok)
        mux_ipc_conn_shutdown(c);
    writer_leave(c);
    return ok;
}

bool mux_ipc_send(MuxConn *c, uint32_t type, const void *payload, uint32_t length)
{
    return mux_ipc_send_timeout(c, type, payload, length, MUX_IPC_FRAME_TIMEOUT_MS);
}

static bool discard_exact(MuxConn *c, uint32_t size, Deadline d)
{
    uint8_t scratch[4096];
    while (size) {
        const size_t chunk = size < sizeof scratch ? size : sizeof scratch;
        if (!transfer_exact(c, false, scratch, chunk, d))
            return false;
        size -= (uint32_t)chunk;
    }
    return true;
}

int mux_ipc_recv(MuxConn *c, uint32_t *out_type, void **out_payload, uint32_t *out_length, int timeout_ms)
{
    if (out_type)
        *out_type = 0;
    if (out_payload)
        *out_payload = NULL;
    if (out_length)
        *out_length = 0;
    if (!c)
        return -1;

    Deadline d = deadline_after(timeout_ms);
    uint8_t header[MUX_FRAME_HEADER_BYTES];
    const int got = conn_io(c, false, header, sizeof header, d);
    if (got == 0)
        return 0;
    void *payload = NULL;
    if (got < 0)
        goto fail;
    if (timeout_ms < 0)
        d = deadline_after(MUX_IPC_FRAME_TIMEOUT_MS);
    if (!transfer_exact(c, false, header + got, sizeof header - (size_t)got, d))
        goto fail;
    const uint32_t length = mux_get_u32(header + 4);
    if (length > MUX_MAX_MSG_BYTES)
        goto fail;
    if (length && out_payload) {
        payload = malloc(length);
        if (!payload || !transfer_exact(c, false, payload, length, d))
            goto fail;
    } else if (length && !discard_exact(c, length, d)) {
        goto fail;
    }

    if (out_type)
        *out_type = mux_get_u32(header);
    if (out_payload)
        *out_payload = payload;
    if (out_length)
        *out_length = length;
    return 1;

fail:
    free(payload);
    mux_ipc_conn_shutdown(c);
    return -1;
}
