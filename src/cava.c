/*
 * termica - live audio spectrum provider backed by cava. See cava.h.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "cava.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
#endif

struct Cava {
    SDL_Thread       *thread;
    SDL_Mutex        *lock;
    CavaFrameCallback on_frame;
    void             *userdata;

    int               bars;
    int               framerate;
    int               max_level;
    char              cava_path[512];
    char              config_path[512];

    bool              closing;
    bool              have_frame;
    bool              silent;
    uint8_t           levels[CAVA_MAX_BARS];
    int               level_count;

#ifdef _WIN32
    HANDLE            child_process;
    HANDLE            stdout_read;
#else
    pid_t             child_pid;
    int               stdout_fd;
#endif
};

/* ------------------------------------------------------------------------- */
/* Frame parser                                                               */
/* ------------------------------------------------------------------------- */

int cava_parse_frame(const char *line, size_t length, int max_level,
                     uint8_t *out_levels, int max_bars)
{
    size_t pos = 0;
    int count = 0;

    if (!line || !out_levels || max_bars <= 0)
        return 0;
    if (max_level < 1)
        max_level = 1;
    if (max_level > 255)
        max_level = 255;

    while (pos < length && count < max_bars) {
        int val = 0;
        bool has_digit = false;

        while (pos < length && (line[pos] == ' ' || line[pos] == '\t'))
            pos++;
        if (pos >= length || line[pos] == '\r' || line[pos] == '\n')
            break;
        while (pos < length && line[pos] >= '0' && line[pos] <= '9') {
            has_digit = true;
            if (val < 10000)
                val = val * 10 + (line[pos] - '0');
            pos++;
        }
        if (!has_digit)
            return 0;
        if (val < 0)
            val = 0;
        if (val > max_level)
            val = max_level;
        out_levels[count++] = (uint8_t)val;

        while (pos < length && (line[pos] == ' ' || line[pos] == '\t'))
            pos++;
        if (pos < length && line[pos] == ';')
            pos++;
        else if (pos < length && line[pos] != '\r' && line[pos] != '\n')
            return 0;
    }
    return count;
}

/* ------------------------------------------------------------------------- */
/* Temporary config writer                                                    */
/* ------------------------------------------------------------------------- */

static bool write_temp_config(Cava *cava)
{
    char body[512];
    FILE *fp = NULL;

    snprintf(body, sizeof body,
             "[general]\n"
             "framerate = %d\n"
             "bars = %d\n"
             "autosens = 1\n"
             "sleep_timer = 0\n"
             "\n"
             "[output]\n"
             "method = raw\n"
             "raw_target = /dev/stdout\n"
             "data_format = ascii\n"
             "ascii_max_range = %d\n"
             "bar_delimiter = 59\n",
             cava->framerate, cava->bars, cava->max_level);

#ifdef _WIN32
    {
        wchar_t temp_dir[MAX_PATH];
        wchar_t wpath[MAX_PATH];
        DWORD len = GetTempPathW(MAX_PATH, temp_dir);

        if (len == 0 || len >= MAX_PATH)
            return false;
        _snwprintf(wpath, MAX_PATH, L"%stermica-cava-%lu-%llu.ini",
                   temp_dir, (unsigned long)GetCurrentProcessId(),
                   (unsigned long long)(uintptr_t)cava);
        wpath[MAX_PATH - 1] = L'\0';
        if (WideCharToMultiByte(CP_UTF8, 0, wpath, -1, cava->config_path,
                                (int)sizeof cava->config_path, NULL, NULL) <= 0)
            return false;
        fp = _wfopen(wpath, L"wb");
    }
#else
    {
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !tmp[0])
            tmp = "/tmp";
        snprintf(cava->config_path, sizeof cava->config_path,
                 "%s/termica-cava-%ld-%llu.ini", tmp, (long)getpid(),
                 (unsigned long long)(uintptr_t)cava);
        fp = fopen(cava->config_path, "wb");
    }
#endif
    if (!fp) {
        cava->config_path[0] = '\0';
        return false;
    }
    if (fwrite(body, 1, strlen(body), fp) != strlen(body)) {
        fclose(fp);
        remove(cava->config_path);
        cava->config_path[0] = '\0';
        return false;
    }
    fclose(fp);
    return true;
}

static void remove_temp_config(Cava *cava)
{
    if (!cava->config_path[0])
        return;
#ifdef _WIN32
    {
        wchar_t wpath[MAX_PATH];
        if (MultiByteToWideChar(CP_UTF8, 0, cava->config_path, -1,
                                wpath, MAX_PATH) > 0)
            DeleteFileW(wpath);
    }
#else
    unlink(cava->config_path);
#endif
    cava->config_path[0] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Frame delivery                                                             */
/* ------------------------------------------------------------------------- */

static void handle_line(Cava *cava, const char *line, size_t len)
{
    uint8_t parsed[CAVA_MAX_BARS];
    int count = cava_parse_frame(line, len, cava->max_level, parsed,
                                 cava->bars);
    bool silent = true;
    bool changed = false;
    int i;

    if (count <= 0)
        return;
    for (i = 0; i < count; i++) {
        if (parsed[i] != 0) {
            silent = false;
            break;
        }
    }

    SDL_LockMutex(cava->lock);
    if (!cava->have_frame || count != cava->level_count ||
        memcmp(cava->levels, parsed, (size_t)count) != 0) {
        memcpy(cava->levels, parsed, (size_t)count);
        cava->level_count = count;
        cava->silent = silent;
        cava->have_frame = true;
        changed = true;
    }
    SDL_UnlockMutex(cava->lock);

    if (changed && cava->on_frame)
        cava->on_frame(cava->userdata);
}

/* ------------------------------------------------------------------------- */
/* Subprocess runner                                                          */
/* ------------------------------------------------------------------------- */

#ifdef _WIN32

static int SDLCALL cava_worker(void *userdata)
{
    Cava *cava = (Cava *)userdata;
    SECURITY_ATTRIBUTES sa;
    HANDLE pipe_read = NULL;
    HANDLE pipe_write = NULL;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t cmd[2048];
    wchar_t wexe[512];
    wchar_t wcfg[512];
    char buf[1024];
    char line[512];
    size_t line_len = 0;

    if (!write_temp_config(cava))
        return 0;

    if (cava->cava_path[0]) {
        if (MultiByteToWideChar(CP_UTF8, 0, cava->cava_path, -1,
                                wexe, (int)(sizeof wexe / sizeof wexe[0])) <= 0)
            goto cleanup;
    } else {
        wcscpy(wexe, L"cava.exe");
    }
    if (MultiByteToWideChar(CP_UTF8, 0, cava->config_path, -1,
                            wcfg, (int)(sizeof wcfg / sizeof wcfg[0])) <= 0)
        goto cleanup;

    _snwprintf(cmd, sizeof cmd / sizeof cmd[0], L"\"%ls\" -p \"%ls\"",
               wexe, wcfg);
    cmd[sizeof cmd / sizeof cmd[0] - 1] = L'\0';

    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&pipe_read, &pipe_write, &sa, 0))
        goto cleanup;
    SetHandleInformation(pipe_read, HANDLE_FLAG_INHERIT, 0);

    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = pipe_write;
    si.hStdError = NULL;

    memset(&pi, 0, sizeof pi);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                        NULL, NULL, &si, &pi)) {
        CloseHandle(pipe_read);
        CloseHandle(pipe_write);
        goto cleanup;
    }
    CloseHandle(pipe_write);
    pipe_write = NULL;
    CloseHandle(pi.hThread);

    SDL_LockMutex(cava->lock);
    cava->child_process = pi.hProcess;
    cava->stdout_read = pipe_read;
    if (cava->closing) {
        TerminateProcess(pi.hProcess, 0);
        SDL_UnlockMutex(cava->lock);
        goto wait_exit;
    }
    SDL_UnlockMutex(cava->lock);

    for (;;) {
        DWORD got = 0;
        DWORD i;

        if (!ReadFile(pipe_read, buf, sizeof buf, &got, NULL) || got == 0)
            break;
        for (i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\n') {
                handle_line(cava, line, line_len);
                line_len = 0;
            } else if (c != '\r') {
                if (line_len + 1 < sizeof line)
                    line[line_len++] = c;
            }
        }
    }

wait_exit:
    WaitForSingleObject(pi.hProcess, 1000);

    SDL_LockMutex(cava->lock);
    cava->child_process = NULL;
    cava->stdout_read = NULL;
    SDL_UnlockMutex(cava->lock);

    CloseHandle(pipe_read);
    CloseHandle(pi.hProcess);

cleanup:
    remove_temp_config(cava);
    return 0;
}

#else /* POSIX */

static int SDLCALL cava_worker(void *userdata)
{
    Cava *cava = (Cava *)userdata;
    int pipefd[2];
    posix_spawn_file_actions_t actions;
    pid_t pid = -1;
    const char *exe = cava->cava_path[0] ? cava->cava_path : "cava";
    char *argv[4];
    char buf[1024];
    char line[512];
    size_t line_len = 0;
    int rc;

    if (!write_temp_config(cava))
        return 0;
    if (pipe(pipefd) != 0)
        goto cleanup;

    fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                     O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null",
                                     O_RDONLY, 0);

    argv[0] = (char *)exe;
    argv[1] = (char *)"-p";
    argv[2] = cava->config_path;
    argv[3] = NULL;

    rc = posix_spawnp(&pid, exe, &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(pipefd[1]);
    if (rc != 0) {
        close(pipefd[0]);
        goto cleanup;
    }

    SDL_LockMutex(cava->lock);
    cava->child_pid = pid;
    cava->stdout_fd = pipefd[0];
    if (cava->closing) {
        kill(pid, SIGTERM);
        SDL_UnlockMutex(cava->lock);
        goto wait_exit;
    }
    SDL_UnlockMutex(cava->lock);

    for (;;) {
        ssize_t got = read(pipefd[0], buf, sizeof buf);
        ssize_t i;

        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            break;
        for (i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\n') {
                handle_line(cava, line, line_len);
                line_len = 0;
            } else if (c != '\r') {
                if (line_len + 1 < sizeof line)
                    line[line_len++] = c;
            }
        }
    }

wait_exit:
    {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }

    SDL_LockMutex(cava->lock);
    cava->child_pid = -1;
    cava->stdout_fd = -1;
    SDL_UnlockMutex(cava->lock);

    close(pipefd[0]);

cleanup:
    remove_temp_config(cava);
    return 0;
}

#endif

/* ------------------------------------------------------------------------- */
/* Public lifecycle                                                           */
/* ------------------------------------------------------------------------- */

Cava *cava_open(int bars, int framerate, int max_level, const char *cava_path,
                CavaFrameCallback on_frame, void *userdata)
{
    Cava *cava = (Cava *)calloc(1, sizeof *cava);

    if (!cava)
        return NULL;
    if (bars < CAVA_MIN_BARS)
        bars = CAVA_MIN_BARS;
    if (bars > CAVA_MAX_BARS)
        bars = CAVA_MAX_BARS;
    if (framerate < CAVA_MIN_FPS)
        framerate = CAVA_MIN_FPS;
    if (framerate > CAVA_MAX_FPS)
        framerate = CAVA_MAX_FPS;
    if (max_level < 1)
        max_level = 1;
    if (max_level > 31)
        max_level = 31;

    cava->bars = bars;
    cava->framerate = framerate;
    cava->max_level = max_level;
    cava->on_frame = on_frame;
    cava->userdata = userdata;
    cava->silent = true;
    if (cava_path && cava_path[0])
        SDL_strlcpy(cava->cava_path, cava_path, sizeof cava->cava_path);

#ifndef _WIN32
    cava->child_pid = -1;
    cava->stdout_fd = -1;
#endif

    cava->lock = SDL_CreateMutex();
    if (!cava->lock) {
        free(cava);
        return NULL;
    }
    cava->thread = SDL_CreateThread(cava_worker, "termica-cava", cava);
    if (!cava->thread) {
        SDL_DestroyMutex(cava->lock);
        free(cava);
        return NULL;
    }
    return cava;
}

void cava_close(Cava *cava)
{
    if (!cava)
        return;

    SDL_LockMutex(cava->lock);
    cava->closing = true;
#ifdef _WIN32
    if (cava->child_process)
        TerminateProcess(cava->child_process, 0);
#else
    if (cava->child_pid > 0)
        kill(cava->child_pid, SIGTERM);
#endif
    SDL_UnlockMutex(cava->lock);

    SDL_WaitThread(cava->thread, NULL);
    SDL_DestroyMutex(cava->lock);
    remove_temp_config(cava);
    free(cava);
}

bool cava_snapshot(Cava *cava, uint8_t *out_levels, int max_bars,
                   int *out_count, bool *out_silent)
{
    bool have = false;

    if (out_count)
        *out_count = 0;
    if (out_silent)
        *out_silent = true;
    if (!cava)
        return false;

    SDL_LockMutex(cava->lock);
    have = cava->have_frame;
    if (have) {
        int n = cava->level_count;
        if (n > max_bars)
            n = max_bars;
        if (out_levels && n > 0)
            memcpy(out_levels, cava->levels, (size_t)n);
        if (out_count)
            *out_count = n;
        if (out_silent)
            *out_silent = cava->silent;
    }
    SDL_UnlockMutex(cava->lock);
    return have;
}
