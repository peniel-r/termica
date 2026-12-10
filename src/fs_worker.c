#include "fs_worker.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

typedef struct FsRequest {
    uint64_t id;
    uint32_t gen;
    char     path[1024];
    bool     include_hidden;
    bool     dirs_first;
    size_t   max_entries;
    bool     cancelled;
} FsRequest;

struct FsWorker {
    SDL_Mutex     *lock;
    SDL_Condition *cond;
    SDL_Thread    *thread;
    Sint32         wake_code;
    bool           stop;
    uint64_t       next_id;

    FsRequest      pending[FS_QUEUE_CAP];
    size_t         pending_count;
    uint64_t       active_id;
    bool           active_cancelled;

    FsListResult   done[FS_QUEUE_CAP];
    size_t         done_count;
};

static int cmp_entries_dirs_first(const void *a, const void *b)
{
    const FsDirEntry *ea = (const FsDirEntry *)a;
    const FsDirEntry *eb = (const FsDirEntry *)b;
    if (ea->is_dir != eb->is_dir)
        return ea->is_dir ? -1 : 1;
    int c = SDL_strcasecmp(ea->name, eb->name);
    if (c != 0)
        return c;
    return strcmp(ea->name, eb->name);
}

static int cmp_entries_alpha(const void *a, const void *b)
{
    const FsDirEntry *ea = (const FsDirEntry *)a;
    const FsDirEntry *eb = (const FsDirEntry *)b;
    int c = SDL_strcasecmp(ea->name, eb->name);
    if (c != 0)
        return c;
    return strcmp(ea->name, eb->name);
}

static void scan_directory(FsWorker *w, const FsRequest *req, FsListResult *res)
{
    res->req_id = req->id;
    res->gen = req->gen;
    SDL_strlcpy(res->path, req->path, sizeof res->path);
    size_t cap = req->max_entries;
    if (cap == 0 || cap > FS_MAX_ENTRIES)
        cap = FS_MAX_ENTRIES;

    FsDirEntry *items = calloc(cap, sizeof *items);
    if (!items) {
        res->error_code = ENOMEM;
        SDL_strlcpy(res->error, "out of memory", sizeof res->error);
        return;
    }

    size_t count = 0;
    bool truncated = false;

#ifdef _WIN32
    wchar_t wdir[1024];
    int wlen = MultiByteToWideChar(CP_UTF8, 0, req->path, -1, wdir, 1020);
    if (wlen <= 0) {
        free(items);
        res->error_code = (int)GetLastError();
        SDL_snprintf(res->error, sizeof res->error, "invalid UTF-8 path (%d)", res->error_code);
        return;
    }

    wchar_t pattern[1030];
    size_t base_len = (size_t)(wlen - 1);
    memcpy(pattern, wdir, base_len * sizeof(wchar_t));
    if (base_len > 0 && pattern[base_len - 1] != L'\\' && pattern[base_len - 1] != L'/')
        pattern[base_len++] = L'\\';
    pattern[base_len++] = L'*';
    pattern[base_len] = L'\0';

    WIN32_FIND_DATAW ffd;
    HANDLE h = FindFirstFileExW(pattern, FindExInfoBasic, &ffd,
                                FindExSearchNameMatch, NULL,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        free(items);
        res->error_code = (int)err;
        SDL_snprintf(res->error, sizeof res->error, "cannot open directory (win32 %lu)",
                     (unsigned long)err);
        return;
    }

    do {
        SDL_LockMutex(w->lock);
        bool abort_scan = w->stop || (w->active_id == req->id && w->active_cancelled);
        SDL_UnlockMutex(w->lock);
        if (abort_scan) {
            res->cancelled = true;
            break;
        }

        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0)
            continue;

        bool is_hidden_attr = (ffd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0 ||
                              ffd.cFileName[0] == L'.';
        if (!req->include_hidden && is_hidden_attr)
            continue;

        if (count >= cap) {
            truncated = true;
            break;
        }

        char utf8_name[260];
        int n = WideCharToMultiByte(CP_UTF8, 0, ffd.cFileName, -1,
                                    utf8_name, sizeof utf8_name, NULL, NULL);
        if (n <= 0)
            continue;

        FsDirEntry *e = &items[count++];
        SDL_strlcpy(e->name, utf8_name, sizeof e->name);
        e->is_dir = (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e->is_symlink = (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        e->size = ((uint64_t)ffd.nFileSizeHigh << 32) | (uint64_t)ffd.nFileSizeLow;

        ULARGE_INTEGER ft = {
            .LowPart = ffd.ftLastWriteTime.dwLowDateTime,
            .HighPart = ffd.ftLastWriteTime.dwHighDateTime,
        };
        /* Windows FILETIME (100ns since 1601) -> Unix seconds. */
        e->mtime = ft.QuadPart >= 116444736000000000ULL
                       ? (int64_t)((ft.QuadPart - 116444736000000000ULL) / 10000000ULL)
                       : 0;
    } while (FindNextFileW(h, &ffd));

    FindClose(h);
#else
    DIR *dir = opendir(req->path);
    if (!dir) {
        int err = errno;
        free(items);
        res->error_code = err;
        SDL_strlcpy(res->error, strerror(err), sizeof res->error);
        return;
    }

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        SDL_LockMutex(w->lock);
        bool abort_scan = w->stop || (w->active_id == req->id && w->active_cancelled);
        SDL_UnlockMutex(w->lock);
        if (abort_scan) {
            res->cancelled = true;
            break;
        }

        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            continue;
        if (!req->include_hidden && name[0] == '.')
            continue;
        if (count >= cap) {
            truncated = true;
            break;
        }

        FsDirEntry *e = &items[count++];
        SDL_strlcpy(e->name, name, sizeof e->name);

        char full[1300];
        SDL_snprintf(full, sizeof full, "%s/%s", req->path, name);
        struct stat st;
        if (lstat(full, &st) == 0) {
            e->is_symlink = S_ISLNK(st.st_mode);
            e->is_dir = S_ISDIR(st.st_mode);
            e->size = (uint64_t)st.st_size;
            e->mtime = (int64_t)st.st_mtime;
            if (e->is_symlink) {
                struct stat target;
                if (stat(full, &target) == 0 && S_ISDIR(target.st_mode))
                    e->is_dir = true;
            }
        }
    }
    closedir(dir);
#endif

    if (res->cancelled) {
        free(items);
        return;
    }

    if (count > 1) {
        qsort(items, count, sizeof *items,
              req->dirs_first ? cmp_entries_dirs_first : cmp_entries_alpha);
    }

    res->entries = items;
    res->count = count;
    res->truncated = truncated;
}

static int SDLCALL fs_thread_main(void *data)
{
    FsWorker *w = (FsWorker *)data;
    for (;;) {
        FsRequest req = {0};
        SDL_LockMutex(w->lock);
        while (!w->stop && w->pending_count == 0)
            SDL_WaitCondition(w->cond, w->lock);
        if (w->stop) {
            SDL_UnlockMutex(w->lock);
            break;
        }
        req = w->pending[0];
        if (w->pending_count > 1)
            memmove(&w->pending[0], &w->pending[1], (w->pending_count - 1) * sizeof w->pending[0]);
        w->pending_count--;
        w->active_id = req.id;
        w->active_cancelled = req.cancelled;
        SDL_UnlockMutex(w->lock);

        FsListResult res = {0};
        if (req.cancelled) {
            res.req_id = req.id;
            res.gen = req.gen;
            SDL_strlcpy(res.path, req.path, sizeof res.path);
            res.cancelled = true;
        } else {
            scan_directory(w, &req, &res);
        }

        SDL_LockMutex(w->lock);
        bool push_done = !w->stop;
        w->active_id = 0;
        w->active_cancelled = false;
        if (push_done) {
            if (w->done_count >= FS_QUEUE_CAP) {
                fs_list_result_free(&w->done[0]);
                memmove(&w->done[0], &w->done[1], (FS_QUEUE_CAP - 1) * sizeof w->done[0]);
                w->done_count = FS_QUEUE_CAP - 1;
            }
            w->done[w->done_count++] = res;
        } else {
            fs_list_result_free(&res);
        }
        Sint32 wake = w->wake_code;
        SDL_UnlockMutex(w->lock);

        if (push_done && wake > 0) {
            SDL_Event ev = {0};
            ev.type = SDL_EVENT_USER;
            ev.user.code = wake;
            SDL_PushEvent(&ev);
        }
    }
    return 0;
}

FsWorker *fs_worker_create(Sint32 user_event_code)
{
    FsWorker *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->lock = SDL_CreateMutex();
    w->cond = SDL_CreateCondition();
    if (!w->lock || !w->cond) {
        if (w->cond)
            SDL_DestroyCondition(w->cond);
        if (w->lock)
            SDL_DestroyMutex(w->lock);
        free(w);
        return NULL;
    }
    w->wake_code = user_event_code;
    w->next_id = 1;
    w->thread = SDL_CreateThread(fs_thread_main, "termica-fs", w);
    if (!w->thread) {
        SDL_DestroyCondition(w->cond);
        SDL_DestroyMutex(w->lock);
        free(w);
        return NULL;
    }
    return w;
}

void fs_worker_destroy(FsWorker *w)
{
    if (!w)
        return;
    SDL_LockMutex(w->lock);
    w->stop = true;
    w->active_cancelled = true;
    SDL_BroadcastCondition(w->cond);
    SDL_UnlockMutex(w->lock);

    if (w->thread)
        SDL_WaitThread(w->thread, NULL);

    for (size_t i = 0; i < w->done_count; i++)
        fs_list_result_free(&w->done[i]);
    SDL_DestroyCondition(w->cond);
    SDL_DestroyMutex(w->lock);
    free(w);
}

uint64_t fs_worker_list_dir_async(FsWorker *w, const char *path,
                                  bool include_hidden, bool dirs_first,
                                  size_t max_entries, uint32_t gen)
{
    if (!w || !path || !path[0])
        return 0;

    SDL_LockMutex(w->lock);
    if (w->stop) {
        SDL_UnlockMutex(w->lock);
        return 0;
    }
    if (w->pending_count >= FS_QUEUE_CAP) {
        memmove(&w->pending[0], &w->pending[1], (FS_QUEUE_CAP - 1) * sizeof w->pending[0]);
        w->pending_count = FS_QUEUE_CAP - 1;
    }
    FsRequest *r = &w->pending[w->pending_count++];
    memset(r, 0, sizeof *r);
    r->id = w->next_id++;
    if (r->id == 0)
        r->id = w->next_id++;
    r->gen = gen;
    SDL_strlcpy(r->path, path, sizeof r->path);
    r->include_hidden = include_hidden;
    r->dirs_first = dirs_first;
    r->max_entries = max_entries;
    uint64_t id = r->id;
    SDL_SignalCondition(w->cond);
    SDL_UnlockMutex(w->lock);
    return id;
}

void fs_worker_cancel(FsWorker *w, uint64_t req_id)
{
    if (!w || req_id == 0)
        return;
    SDL_LockMutex(w->lock);
    if (w->active_id == req_id)
        w->active_cancelled = true;
    for (size_t i = 0; i < w->pending_count; i++) {
        if (w->pending[i].id == req_id)
            w->pending[i].cancelled = true;
    }
    for (size_t i = 0; i < w->done_count; i++) {
        if (w->done[i].req_id == req_id)
            w->done[i].cancelled = true;
    }
    SDL_UnlockMutex(w->lock);
}

bool fs_worker_poll_result(FsWorker *w, FsListResult *out)
{
    if (!w || !out)
        return false;
    SDL_LockMutex(w->lock);
    if (w->done_count == 0) {
        SDL_UnlockMutex(w->lock);
        return false;
    }
    *out = w->done[0];
    if (w->done_count > 1)
        memmove(&w->done[0], &w->done[1], (w->done_count - 1) * sizeof w->done[0]);
    w->done_count--;
    SDL_UnlockMutex(w->lock);
    return true;
}

void fs_list_result_free(FsListResult *res)
{
    if (!res)
        return;
    free(res->entries);
    res->entries = NULL;
    res->count = 0;
}
