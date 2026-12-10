#ifndef TERMICA_FS_WORKER_H
#define TERMICA_FS_WORKER_H

/* Bounded background directory scanner obeying ADR-007 and ADR-026:
 * - Zero shared state with Lua VM or VT parsers;
 * - Single dedicated worker thread signaled via SDL_Condition;
 * - Deterministic join on fs_worker_destroy();
 * - Bounded request queue (FS_QUEUE_CAP) and result cap (FS_MAX_ENTRIES).
 */

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    FS_MAX_ENTRIES = 512,
    FS_QUEUE_CAP   = 16,
};

typedef struct FsDirEntry {
    char     name[260];
    bool     is_dir;
    bool     is_symlink;
    uint64_t size;
    int64_t  mtime;
} FsDirEntry;

typedef struct FsListResult {
    uint64_t    req_id;
    uint32_t    gen;
    char        path[1024];
    FsDirEntry *entries;
    size_t      count;
    bool        truncated;
    bool        cancelled;
    int         error_code;
    char        error[256];
} FsListResult;

typedef struct FsWorker FsWorker;

FsWorker *fs_worker_create(Sint32 user_event_code);
void      fs_worker_destroy(FsWorker *worker);

/* Enqueue an async directory scan. Returns request ID (>0), or 0 on error.
 * If the pending queue is full, the oldest queued unstarted request is
 * cancelled and dropped so rapid CWD navigation always serves the latest. */
uint64_t fs_worker_list_dir_async(FsWorker *worker, const char *path,
                                  bool include_hidden, bool dirs_first,
                                  size_t max_entries, uint32_t gen);

void fs_worker_cancel(FsWorker *worker, uint64_t req_id);
bool fs_worker_poll_result(FsWorker *worker, FsListResult *out);
void fs_list_result_free(FsListResult *res);

#endif /* TERMICA_FS_WORKER_H */
