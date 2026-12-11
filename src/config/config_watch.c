/* Directory monitoring for termica.lua, required Lua modules, and bar TOMLs.
 * UI ownership stays on the main thread: filesystem events are harvested by take(). */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include "config_watch.h"
#include "lua_engine.h"
#include "settings.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_WATCH_ALL (CONFIG_WATCH_SETTINGS | CONFIG_WATCH_STATUSBAR | CONFIG_WATCH_TOP_BAR)

typedef struct WatchedExtra {
    char         path[512];
    SDL_Time     modify_time;
    Uint64       size;
    bool         existed;
} WatchedExtra;

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <wchar.h>

struct ConfigWatch {
    HANDLE       directory;
    HANDLE       event;
    OVERLAPPED   operation;
    union { DWORD align; unsigned char bytes[16384]; } buffer;
    bool         pending;
    char         dir_path[512];
    WatchedExtra extras[LUA_MAX_WATCHED_FILES];
    int          extra_count;
};

static bool wcs_ends_with_ci(const wchar_t *s, size_t len, const wchar_t *suffix)
{
    size_t slen = wcslen(suffix);
    if (len < slen)
        return false;
    return _wcsnicmp(s + (len - slen), suffix, slen) == 0;
}

static bool watch_arm(ConfigWatch *watch)
{
    memset(&watch->operation, 0, sizeof watch->operation);
    watch->operation.hEvent = watch->event;
    ResetEvent(watch->event);
    watch->pending = ReadDirectoryChangesW(watch->directory, watch->buffer.bytes,
        (DWORD)sizeof watch->buffer.bytes, TRUE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE |
        FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_CREATION,
        NULL, &watch->operation, NULL) != 0;
    return watch->pending;
}

ConfigWatch *config_watch_start(void)
{
    char path[512], *slash;
    wchar_t directory[512];
    ConfigWatch *watch;

    if (!settings_path(path, sizeof path)) return NULL;
    config_create_directory(path);
    slash = strrchr(path, '/');
    if (!slash) slash = strrchr(path, '\\');
    if (!slash) return NULL;
    *slash = '\0';
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                             directory, (int)(sizeof directory / sizeof directory[0])))
        return NULL;
    watch = (ConfigWatch *)calloc(1, sizeof *watch);
    if (!watch) return NULL;
    SDL_strlcpy(watch->dir_path, path, sizeof watch->dir_path);
    watch->directory = CreateFileW(directory, FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (watch->directory == INVALID_HANDLE_VALUE) { free(watch); return NULL; }
    watch->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!watch->event || !watch_arm(watch)) {
        if (watch->event) CloseHandle(watch->event);
        CloseHandle(watch->directory);
        free(watch);
        return NULL;
    }
    return watch;
}

static bool poll_extra_paths(ConfigWatch *watch)
{
    bool changed = false;
    for (int i = 0; i < watch->extra_count; i++) {
        SDL_PathInfo info;
        bool exists = SDL_GetPathInfo(watch->extras[i].path, &info) &&
                      info.type == SDL_PATHTYPE_FILE;
        if (exists != watch->extras[i].existed ||
            (exists && (info.modify_time != watch->extras[i].modify_time ||
                        info.size != watch->extras[i].size))) {
            watch->extras[i].existed = exists;
            watch->extras[i].modify_time = exists ? info.modify_time : 0;
            watch->extras[i].size = exists ? info.size : 0;
            changed = true;
        }
    }
    return changed;
}

unsigned config_watch_take(ConfigWatch *watch)
{
    DWORD bytes = 0;
    unsigned flags = 0;
    if (!watch) return 0;

    if (poll_extra_paths(watch))
        flags |= CONFIG_WATCH_SETTINGS;

    if (!watch->pending) {
        if (!watch_arm(watch)) return flags;
        return flags | CONFIG_WATCH_ALL;
    }
    if (!GetOverlappedResult(watch->directory, &watch->operation, &bytes, FALSE)) {
        if (GetLastError() == ERROR_IO_INCOMPLETE) return flags;
        watch->pending = false;
        watch_arm(watch);
        return flags | CONFIG_WATCH_ALL;
    }
    watch->pending = false;
    if (!bytes) flags |= CONFIG_WATCH_ALL;
    else {
        DWORD offset = 0;
        while (offset < bytes) {
            FILE_NOTIFY_INFORMATION *entry = (FILE_NOTIFY_INFORMATION *)(watch->buffer.bytes + offset);
            size_t count = entry->FileNameLength / sizeof(wchar_t);
            if (count == sizeof L"termica.lua" / sizeof(wchar_t) - 1 &&
                _wcsnicmp(entry->FileName, L"termica.lua", count) == 0)
                flags |= CONFIG_WATCH_SETTINGS;
            else if (wcs_ends_with_ci(entry->FileName, count, L".lua"))
                flags |= CONFIG_WATCH_SETTINGS;
            else if (count == sizeof L"statusbar.toml" / sizeof(wchar_t) - 1 &&
                     _wcsnicmp(entry->FileName, L"statusbar.toml", count) == 0)
                flags |= CONFIG_WATCH_STATUSBAR;
            else if (count == sizeof L"top_bar.toml" / sizeof(wchar_t) - 1 &&
                     _wcsnicmp(entry->FileName, L"top_bar.toml", count) == 0)
                flags |= CONFIG_WATCH_TOP_BAR;
            if (!entry->NextEntryOffset || entry->NextEntryOffset > bytes - offset) break;
            offset += entry->NextEntryOffset;
        }
    }
    if (!watch_arm(watch)) flags |= CONFIG_WATCH_ALL;
    return flags;
}

void config_watch_set_extra_paths(ConfigWatch *watch,
                                  const char *const *paths, int count)
{
    if (!watch)
        return;
    watch->extra_count = 0;
    if (!paths || count <= 0)
        return;
    for (int i = 0; i < count && watch->extra_count < LUA_MAX_WATCHED_FILES; i++) {
        if (!paths[i] || !paths[i][0])
            continue;
        SDL_PathInfo info;
        WatchedExtra *slot = &watch->extras[watch->extra_count++];
        SDL_strlcpy(slot->path, paths[i], sizeof slot->path);
        slot->existed = SDL_GetPathInfo(slot->path, &info) &&
                        info.type == SDL_PATHTYPE_FILE;
        slot->modify_time = slot->existed ? info.modify_time : 0;
        slot->size = slot->existed ? info.size : 0;
    }
}

void config_watch_stop(ConfigWatch *watch)
{
    DWORD ignored;
    if (!watch) return;
    if (watch->pending) {
        CancelIoEx(watch->directory, &watch->operation);
        GetOverlappedResult(watch->directory, &watch->operation, &ignored, TRUE);
    }
    CloseHandle(watch->event);
    CloseHandle(watch->directory);
    free(watch);
}
#elif defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <unistd.h>

#define MAX_EXTRA_DIR_WATCHES 32

typedef struct ExtraDirWatch {
    int  wd;
    char dir[512];
} ExtraDirWatch;

struct ConfigWatch {
    int           fd;
    int           directory;
    char          path[512];
    ExtraDirWatch extra_dirs[MAX_EXTRA_DIR_WATCHES];
    int           extra_dir_count;
    char          extra_paths[LUA_MAX_WATCHED_FILES][512];
    int           extra_count;
};

static bool watch_arm(ConfigWatch *watch)
{
    watch->directory = inotify_add_watch(watch->fd, watch->path,
        IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE | IN_DELETE |
        IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF);
    return watch->directory >= 0;
}

static bool str_ends_with(const char *s, const char *suffix)
{
    size_t len = strlen(s), slen = strlen(suffix);
    return len >= slen && strcmp(s + len - slen, suffix) == 0;
}

ConfigWatch *config_watch_start(void)
{
    ConfigWatch *watch = (ConfigWatch *)calloc(1, sizeof *watch);
    char *slash;
    int flags;
    if (!watch) return NULL;
    if (!settings_path(watch->path, sizeof watch->path)) { free(watch); return NULL; }
    config_create_directory(watch->path);
    slash = strrchr(watch->path, '/');
    if (!slash) { free(watch); return NULL; }
    *slash = '\0';
    watch->fd = inotify_init();
    if (watch->fd < 0) { free(watch); return NULL; }
    flags = fcntl(watch->fd, F_GETFL);
    if (flags < 0 || fcntl(watch->fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
        fcntl(watch->fd, F_SETFD, FD_CLOEXEC) < 0) {
        close(watch->fd); free(watch); return NULL;
    }
    watch->directory = -1;
    (void)watch_arm(watch);
    return watch;
}

void config_watch_set_extra_paths(ConfigWatch *watch,
                                  const char *const *paths, int count)
{
    if (!watch)
        return;
    for (int i = 0; i < watch->extra_dir_count; i++) {
        if (watch->extra_dirs[i].wd >= 0)
            (void)inotify_rm_watch(watch->fd, watch->extra_dirs[i].wd);
    }
    watch->extra_dir_count = 0;
    watch->extra_count = 0;
    if (!paths || count <= 0)
        return;

    for (int i = 0; i < count && watch->extra_count < LUA_MAX_WATCHED_FILES; i++) {
        char dir[512];
        char *slash;
        bool known_dir = false;

        if (!paths[i] || !paths[i][0])
            continue;
        SDL_strlcpy(watch->extra_paths[watch->extra_count++], paths[i],
                    sizeof watch->extra_paths[0]);
        SDL_strlcpy(dir, paths[i], sizeof dir);
        slash = strrchr(dir, '/');
        if (!slash)
            continue;
        if (slash == dir)
            dir[1] = '\0';
        else
            *slash = '\0';
        if (strcmp(dir, watch->path) == 0)
            continue;
        for (int d = 0; d < watch->extra_dir_count; d++) {
            if (strcmp(watch->extra_dirs[d].dir, dir) == 0) {
                known_dir = true;
                break;
            }
        }
        if (!known_dir && watch->extra_dir_count < MAX_EXTRA_DIR_WATCHES) {
            int wd = inotify_add_watch(watch->fd, dir,
                IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE | IN_DELETE |
                IN_MOVED_FROM | IN_MOVED_TO);
            if (wd >= 0) {
                watch->extra_dirs[watch->extra_dir_count].wd = wd;
                SDL_strlcpy(watch->extra_dirs[watch->extra_dir_count].dir, dir,
                            sizeof watch->extra_dirs[0].dir);
                watch->extra_dir_count++;
            }
        }
    }
}

unsigned config_watch_take(ConfigWatch *watch)
{
    union { struct inotify_event align; char bytes[16384]; } buffer;
    unsigned flags = 0;
    int reads;
    if (!watch) return 0;
    if (watch->directory < 0 && watch_arm(watch))
        flags |= CONFIG_WATCH_ALL;
    for (reads = 0; reads < 4; ++reads) {
        ssize_t size = read(watch->fd, buffer.bytes, sizeof buffer.bytes);
        size_t at = 0;
        if (size < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                flags |= CONFIG_WATCH_ALL;
            break;
        }
        if (!size) break;
        while (at + sizeof(struct inotify_event) <= (size_t)size) {
            const struct inotify_event *event =
                (const struct inotify_event *)(buffer.bytes + at);
            size_t record = sizeof *event + event->len;
            if (record > (size_t)size - at) {
                flags |= CONFIG_WATCH_ALL;
                break;
            }
            if (event->mask & IN_Q_OVERFLOW)
                flags |= CONFIG_WATCH_ALL;
            if (event->wd == watch->directory) {
                if (event->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                    if (!(event->mask & IN_IGNORED))
                        (void)inotify_rm_watch(watch->fd, watch->directory);
                    watch->directory = -1;
                    flags |= CONFIG_WATCH_ALL;
                } else if (event->len && memchr(event->name, '\0', event->len)) {
                    if (strcmp(event->name, "termica.lua") == 0 ||
                        str_ends_with(event->name, ".lua"))
                        flags |= CONFIG_WATCH_SETTINGS;
                    else if (strcmp(event->name, "statusbar.toml") == 0)
                        flags |= CONFIG_WATCH_STATUSBAR;
                    else if (strcmp(event->name, "top_bar.toml") == 0)
                        flags |= CONFIG_WATCH_TOP_BAR;
                }
            } else if (event->len && memchr(event->name, '\0', event->len)) {
                for (int d = 0; d < watch->extra_dir_count; d++) {
                    if (watch->extra_dirs[d].wd == event->wd) {
                        char full[640];
                        snprintf(full, sizeof full, "%s/%s",
                                 watch->extra_dirs[d].dir, event->name);
                        for (int k = 0; k < watch->extra_count; k++) {
                            if (strcmp(watch->extra_paths[k], full) == 0) {
                                flags |= CONFIG_WATCH_SETTINGS;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            at += record;
        }
    }
    return flags;
}

void config_watch_stop(ConfigWatch *watch)
{
    if (!watch) return;
    close(watch->fd);
    free(watch);
}
#elif defined(__APPLE__)
#include <fcntl.h>
#include <stdint.h>
#include <time.h>
#include <sys/event.h>
#include <sys/types.h>
#include <unistd.h>

struct ConfigWatch {
    int  queue;
    int  directory;
    int  files[3];
    int  extra_fds[LUA_MAX_WATCHED_FILES];
    char extra_paths[LUA_MAX_WATCHED_FILES][512];
    int  extra_count;
    char path[512];
};

static int watch_open(ConfigWatch *watch, const char *path)
{
    struct kevent change;
    int fd = open(path, O_EVTONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    EV_SET(&change, (uintptr_t)fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
           NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_DELETE | NOTE_RENAME |
           NOTE_REVOKE, 0, NULL);
    if (kevent(watch->queue, &change, 1, NULL, 0, NULL) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void watch_files(ConfigWatch *watch)
{
    static const char *names[] = { "termica.lua", "statusbar.toml", "top_bar.toml" };
    char path[sizeof watch->path + 16];
    int i;
    for (i = 0; i < 3; ++i) {
        if (watch->files[i] >= 0) close(watch->files[i]);
        snprintf(path, sizeof path, "%s/%s", watch->path, names[i]);
        watch->files[i] = watch_open(watch, path);
    }
    for (i = 0; i < watch->extra_count; ++i) {
        if (watch->extra_fds[i] >= 0) close(watch->extra_fds[i]);
        watch->extra_fds[i] = watch_open(watch, watch->extra_paths[i]);
    }
}

ConfigWatch *config_watch_start(void)
{
    ConfigWatch *watch = (ConfigWatch *)calloc(1, sizeof *watch);
    char *slash;
    if (!watch) return NULL;
    if (!settings_path(watch->path, sizeof watch->path)) { free(watch); return NULL; }
    config_create_directory(watch->path);
    slash = strrchr(watch->path, '/');
    if (!slash) { free(watch); return NULL; }
    *slash = '\0';
    watch->queue = kqueue();
    if (watch->queue < 0) { free(watch); return NULL; }
    if (fcntl(watch->queue, F_SETFD, FD_CLOEXEC) < 0) {
        close(watch->queue); free(watch); return NULL;
    }
    watch->directory = -1;
    watch->files[0] = watch->files[1] = watch->files[2] = -1;
    for (int i = 0; i < LUA_MAX_WATCHED_FILES; i++)
        watch->extra_fds[i] = -1;
    watch->directory = watch_open(watch, watch->path);
    if (watch->directory >= 0) watch_files(watch);
    return watch;
}

void config_watch_set_extra_paths(ConfigWatch *watch,
                                  const char *const *paths, int count)
{
    if (!watch) return;
    for (int i = 0; i < watch->extra_count; i++) {
        if (watch->extra_fds[i] >= 0) {
            close(watch->extra_fds[i]);
            watch->extra_fds[i] = -1;
        }
    }
    watch->extra_count = 0;
    if (!paths || count <= 0) return;
    for (int i = 0; i < count && watch->extra_count < LUA_MAX_WATCHED_FILES; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        int slot = watch->extra_count++;
        SDL_strlcpy(watch->extra_paths[slot], paths[i],
                    sizeof watch->extra_paths[slot]);
        watch->extra_fds[slot] = watch_open(watch, watch->extra_paths[slot]);
    }
}

unsigned config_watch_take(ConfigWatch *watch)
{
    struct kevent events[16];
    struct timespec zero = {0, 0};
    unsigned flags = 0;
    int count, i;
    bool refresh = false;
    if (!watch) return 0;
    if (watch->directory < 0) {
        watch->directory = watch_open(watch, watch->path);
        if (watch->directory >= 0) {
            watch_files(watch);
            flags |= CONFIG_WATCH_ALL;
        }
    }
    count = kevent(watch->queue, NULL, 0, events, 16, &zero);
    if (count < 0) return flags | CONFIG_WATCH_ALL;
    for (i = 0; i < count; ++i) {
        int fd = (int)events[i].ident;
        if (fd == watch->directory) {
            flags |= CONFIG_WATCH_ALL;
            refresh = true;
            if (events[i].fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)) {
                close(watch->directory);
                watch->directory = -1;
            }
        } else if (fd == watch->files[0]) {
            flags |= CONFIG_WATCH_SETTINGS;
            if (events[i].fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)) refresh = true;
        } else if (fd == watch->files[1]) {
            flags |= CONFIG_WATCH_STATUSBAR;
            if (events[i].fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)) refresh = true;
        } else if (fd == watch->files[2]) {
            flags |= CONFIG_WATCH_TOP_BAR;
            if (events[i].fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)) refresh = true;
        } else {
            for (int k = 0; k < watch->extra_count; k++) {
                if (fd == watch->extra_fds[k]) {
                    flags |= CONFIG_WATCH_SETTINGS;
                    if (events[i].fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE))
                        refresh = true;
                    break;
                }
            }
        }
    }
    if (refresh) {
        if (watch->directory >= 0) watch_files(watch);
        else {
            for (i = 0; i < 3; ++i) {
                if (watch->files[i] >= 0) close(watch->files[i]);
                watch->files[i] = -1;
            }
        }
    }
    return flags;
}

void config_watch_stop(ConfigWatch *watch)
{
    int i;
    if (!watch) return;
    for (i = 0; i < watch->extra_count; ++i)
        if (watch->extra_fds[i] >= 0) close(watch->extra_fds[i]);
    for (i = 0; i < 3; ++i) if (watch->files[i] >= 0) close(watch->files[i]);
    if (watch->directory >= 0) close(watch->directory);
    close(watch->queue);
    free(watch);
}
#else
struct ConfigWatch { int unused; };
ConfigWatch *config_watch_start(void) { return NULL; }
unsigned config_watch_take(ConfigWatch *watch) { (void)watch; return 0; }
void config_watch_stop(ConfigWatch *watch) { (void)watch; }
void config_watch_set_extra_paths(ConfigWatch *watch,
                                  const char *const *paths, int count)
{ (void)watch; (void)paths; (void)count; }
#endif
