/*
 * termica - the agent run ledger on disk (IP-306). See agent_ledger_store.h.
 *
 * Strict C23.
 */
#include "agent_ledger_store.h"

#include "json.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AGENT_LEDGER_PATH_MAX 1024

struct AgentLedgerStore {
    AgentLedger   *ledger;
    bool           loaded;                 /* the files have been read in   */
    bool           have_dir;
    char           dir[AGENT_LEDGER_PATH_MAX];
    char           path[AGENT_LEDGER_PATH_MAX];
    char           old_path[AGENT_LEDGER_PATH_MAX];
    /* Writer thread. `pending` is shared under `mutex`; `io` serialises the
     * file between the thread and a flush on the UI thread. */
    SDL_Mutex     *mutex;
    SDL_Mutex     *io;
    SDL_Condition *cond;
    SDL_Thread    *thread;
    bool           stopping;
    JsonBuf        pending;
    uint64_t       last_write_ms;
    bool           failed_once;
};

/* ---- files ------------------------------------------------------------- */

bool agent_ledger_append_file(const char *path, const char *old_path, const char *data,
                              size_t length, size_t rotate_bytes)
{
    SDL_IOStream *io;
    SDL_PathInfo info;
    bool ok;

    if (!path || !data)
        return false;
    if (length == 0)
        return true;
    io = SDL_IOFromFile(path, "ab");
    if (!io)
        return false;
    ok = SDL_WriteIO(io, data, length) == length;
    if (!SDL_CloseIO(io))
        ok = false;
    if (ok && old_path && rotate_bytes > 0 && SDL_GetPathInfo(path, &info) &&
        info.size >= (Uint64)rotate_bytes) {
        /* One old file is kept; SDL_RenamePath replaces it. */
        (void)SDL_RemovePath(old_path);
        ok = SDL_RenamePath(path, old_path);
    }
    return ok;
}

static int read_one(AgentLedger *ledger, const char *path)
{
    size_t size = 0;
    void *data;
    int skipped;

    if (!path || !path[0])
        return 0;
    data = SDL_LoadFile(path, &size);
    if (!data)
        return 0;
    skipped = agent_ledger_load_text(ledger, (const char *)data, size);
    SDL_free(data);
    return skipped;
}

int agent_ledger_read_files(AgentLedger *ledger, const char *path, const char *old_path)
{
    if (!ledger)
        return 0;
    return read_one(ledger, old_path) + read_one(ledger, path);
}

/* ---- writer ------------------------------------------------------------ */

/* Writes what is pending; the caller holds no lock. */
static void write_pending(AgentLedgerStore *s)
{
    JsonBuf out;

    SDL_LockMutex(s->io);
    SDL_LockMutex(s->mutex);
    out = s->pending;
    jbuf_init(&s->pending, AGENT_LEDGER_BUFFER_BYTES);
    s->last_write_ms = SDL_GetTicks();
    SDL_UnlockMutex(s->mutex);
    if (out.len > 0 && s->have_dir) {
        (void)SDL_CreateDirectory(s->dir);
        if (!agent_ledger_append_file(s->path, s->old_path, out.data, out.len,
                                      AGENT_LEDGER_ROTATE_BYTES) && !s->failed_once) {
            s->failed_once = true;
            SDL_Log("agent ledger: could not write %s", s->path);
        }
    }
    jbuf_free(&out);
    SDL_UnlockMutex(s->io);
}

static int SDLCALL writer_main(void *data)
{
    AgentLedgerStore *s = (AgentLedgerStore *)data;

    for (;;) {
        bool stop;
        bool due;

        SDL_LockMutex(s->mutex);
        while (!s->stopping && s->pending.len == 0)
            SDL_WaitCondition(s->cond, s->mutex);
        /* At most once a second, unless the buffer is full or we stop. */
        for (;;) {
            uint64_t now = SDL_GetTicks();
            uint64_t next = s->last_write_ms + AGENT_LEDGER_FLUSH_MS;

            due = s->stopping || s->pending.len >= AGENT_LEDGER_BUFFER_BYTES || now >= next;
            if (due)
                break;
            (void)SDL_WaitConditionTimeout(s->cond, s->mutex, (Sint32)(next - now));
        }
        stop = s->stopping;
        SDL_UnlockMutex(s->mutex);
        write_pending(s);
        if (stop)
            return 0;
    }
}

/* ---- store ------------------------------------------------------------- */

AgentLedgerStore *agent_ledger_store_open(const char *directory)
{
    AgentLedgerStore *s = (AgentLedgerStore *)calloc(1, sizeof *s);

    if (!s)
        return nullptr;
    s->ledger = agent_ledger_create();
    if (!s->ledger) {
        free(s);
        return nullptr;
    }
    jbuf_init(&s->pending, AGENT_LEDGER_BUFFER_BYTES);
    if (directory && directory[0] &&
        snprintf(s->dir, sizeof s->dir, "%s", directory) < (int)sizeof s->dir &&
        snprintf(s->path, sizeof s->path, "%s/%s", directory, AGENT_LEDGER_FILE) <
            (int)sizeof s->path &&
        snprintf(s->old_path, sizeof s->old_path, "%s/%s", directory, AGENT_LEDGER_FILE_OLD) <
            (int)sizeof s->old_path)
        s->have_dir = true;
    s->mutex = SDL_CreateMutex();
    s->io = SDL_CreateMutex();
    s->cond = SDL_CreateCondition();
    if (!s->mutex || !s->io || !s->cond)
        s->have_dir = false;
    if (s->have_dir) {
        s->thread = SDL_CreateThread(writer_main, "termica-ledger", s);
        if (!s->thread)
            s->have_dir = false;    /* written on flush instead */
    }
    return s;
}

void agent_ledger_store_flush(AgentLedgerStore *s)
{
    if (s && s->mutex && s->io)
        write_pending(s);
}

void agent_ledger_store_close(AgentLedgerStore *s)
{
    if (!s)
        return;
    if (s->thread) {
        SDL_LockMutex(s->mutex);
        s->stopping = true;
        SDL_SignalCondition(s->cond);
        SDL_UnlockMutex(s->mutex);
        SDL_WaitThread(s->thread, nullptr);
    }
    agent_ledger_store_flush(s);
    jbuf_free(&s->pending);
    if (s->cond)
        SDL_DestroyCondition(s->cond);
    if (s->mutex)
        SDL_DestroyMutex(s->mutex);
    if (s->io)
        SDL_DestroyMutex(s->io);
    agent_ledger_destroy(s->ledger);
    free(s);
}

void agent_ledger_store_add(AgentLedgerStore *s, const AgentLedgerEntry *e, bool on_disk)
{
    JsonBuf line;

    if (!s || !e)
        return;
    (void)agent_ledger_add(s->ledger, e);
    if (!on_disk || !s->have_dir || !s->mutex)
        return;
    jbuf_init(&line, 1024u);
    agent_ledger_format(e, &line);
    if (!line.oom && line.len > 0) {
        SDL_LockMutex(s->mutex);
        jbuf_append_mem(&s->pending, line.data, line.len);
        SDL_SignalCondition(s->cond);
        SDL_UnlockMutex(s->mutex);
    }
    jbuf_free(&line);
}

AgentLedger *agent_ledger_store_ledger(AgentLedgerStore *s)
{
    AgentLedger *fresh;
    int skipped;

    if (!s)
        return nullptr;
    if (s->loaded || !s->have_dir)
        return s->ledger;
    s->loaded = true;
    /* Everything recorded so far is in the files once they are written, so
     * reading them back gives the whole ledger in order. */
    agent_ledger_store_flush(s);
    fresh = agent_ledger_create();
    if (!fresh)
        return s->ledger;
    SDL_LockMutex(s->io);
    skipped = agent_ledger_read_files(fresh, s->path, s->old_path);
    SDL_UnlockMutex(s->io);
    if (skipped > 0)
        SDL_Log("agent ledger: skipped %d unreadable line%s", skipped, skipped == 1 ? "" : "s");
    /* Entries kept only in memory (agent_ledger = false at the time) are not
     * in the files; keep them, newest last. */
    for (int i = s->ledger->count - 1; i >= 0; i--) {
        const AgentLedgerEntry *e = agent_ledger_get(s->ledger, i);

        if (e && !agent_ledger_find(fresh, e->id))
            (void)agent_ledger_add(fresh, e);
    }
    agent_ledger_destroy(s->ledger);
    s->ledger = fresh;
    return s->ledger;
}

/* ---- self test ---------------------------------------------------------- */

static int check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    return ok ? 0 : 1;
}

int agent_ledger_store_selftest(void)
{
    int failures = 0;
    char dir[AGENT_LEDGER_PATH_MAX - 64];
    char path[AGENT_LEDGER_PATH_MAX];
    char old_path[AGENT_LEDGER_PATH_MAX];
    const char *base = SDL_GetPrefPath("termica-selftest", "ledger");
    AgentLedgerEntry e;
    JsonBuf line;
    AgentLedger *ledger;
    SDL_PathInfo info;
    bool rotated = false;

    if (!base) {
        printf("SKIP  agent ledger files: no folder to write in\n");
        return 0;
    }
    snprintf(dir, sizeof dir, "%s", base);
    SDL_free((void *)base);
    snprintf(path, sizeof path, "%s%s", dir, AGENT_LEDGER_FILE);
    snprintf(old_path, sizeof old_path, "%s%s", dir, AGENT_LEDGER_FILE_OLD);
    (void)SDL_RemovePath(path);
    (void)SDL_RemovePath(old_path);

    memset(&e, 0, sizeof e);
    snprintf(e.kind, sizeof e.kind, "command");
    snprintf(e.source, sizeof e.source, "hook");
    snprintf(e.agent, sizeof e.agent, "claude");
    snprintf(e.decided_by, sizeof e.decided_by, "user");
    e.created_ms = 1797284061123ull;
    e.decided_ms = 1797284062123ull;
    e.state = AGENT_LEDGER_APPROVED;
    agent_ledger_set_command(&e, "zig build test", 14);

    /* Rotation: write past a small limit, the first file moves aside. */
    for (int i = 1; i <= 40 && !rotated; i++) {
        snprintf(e.id, sizeof e.id, "selftest-%d", i);
        jbuf_init(&line, 512u);
        agent_ledger_format(&e, &line);
        failures += line.oom;
        if (!agent_ledger_append_file(path, old_path, line.data, line.len, 4096u)) {
            jbuf_free(&line);
            failures += check(false, "agent ledger file can be written");
            break;
        }
        jbuf_free(&line);
        rotated = SDL_GetPathInfo(old_path, &info);
    }
    failures += check(rotated, "agent ledger file rotates at its limit, keeping one old file");
    (void)agent_ledger_append_file(path, old_path, "not json\n", 9, 4096u);

    ledger = agent_ledger_create();
    if (ledger) {
        int skipped = agent_ledger_read_files(ledger, path, old_path);
        const AgentLedgerEntry *newest = agent_ledger_get(ledger, 0);

        failures += check(skipped == 1 && ledger->count > 1 && newest &&
                              strncmp(newest->id, "selftest-", 9) == 0,
                          "agent ledger reads both files back, newest last, skipping a bad line");
        agent_ledger_destroy(ledger);
    }
    (void)SDL_RemovePath(path);
    (void)SDL_RemovePath(old_path);
    return failures;
}
