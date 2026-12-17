/*
 * termica - managed background Copilot usage poller subprocess.
 * See copilot_poll.h.
 *
 * Strict C23.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* kill under strict C23 */
#endif

#include "copilot_poll.h"

#include "settings.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

struct CopilotPoll {
    char host[256];
    int  interval_seconds;
#ifdef _WIN32
    HANDLE process;
    HANDLE job;
#else
    pid_t pid;
#endif
};

bool copilot_poll_valid_host(const char *host)
{
    size_t len;

    if (!host)
        return false;
    len = strlen(host);
    if (len == 0 || len > 253)
        return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)host[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok)
            return false;
    }
    return host[0] != '-' && host[0] != '.' &&
           host[len - 1] != '-' && host[len - 1] != '.';
}

static bool file_exists(const char *path)
{
    SDL_PathInfo info;
    return path && path[0] && SDL_GetPathInfo(path, &info) &&
           info.type == SDL_PATHTYPE_FILE;
}

static bool resolve_poller_script(char *out, size_t cap)
{
#ifdef _WIN32
    const char *rel = "integrations\\copilot\\ghe-usage-poll.ps1";
#else
    const char *rel = "integrations/copilot/ghe-usage-poll.sh";
#endif
    if (config_path(rel, out, cap) && file_exists(out))
        return true;

    const char *base = SDL_GetBasePath();
    if (base && base[0]) {
        int n = snprintf(out, cap, "%s%s", base, rel);
        if (n > 0 && (size_t)n < cap && file_exists(out))
            return true;
    }
    return false;
}

#ifdef _WIN32

static bool spawn_win_poller(const wchar_t *exe, const char *script,
                             const char *host, int interval,
                             HANDLE *out_proc, HANDLE *out_job)
{
    char cmd_utf8[1024];
    wchar_t cmd_wide[1024];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE job = nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;

    int n = snprintf(cmd_utf8, sizeof cmd_utf8,
                     "\"%ls\" -NoProfile -NonInteractive -WindowStyle Hidden "
                     "-ExecutionPolicy Bypass -File \"%s\" "
                     "-HostName \"%s\" -IntervalSeconds %d",
                     exe, script, host, interval);
    if (n <= 0 || (size_t)n >= sizeof cmd_utf8)
        return false;
    if (MultiByteToWideChar(CP_UTF8, 0, cmd_utf8, -1,
                            cmd_wide, (int)SDL_arraysize(cmd_wide)) <= 0)
        return false;

    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    ZeroMemory(&pi, sizeof pi);

    if (!CreateProcessW(nullptr, cmd_wide, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        nullptr, nullptr, &si, &pi))
        return false;

    job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        ZeroMemory(&info, sizeof info);
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                    &info, sizeof info)) {
            (void)AssignProcessToJobObject(job, pi.hProcess);
        }
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    *out_proc = pi.hProcess;
    *out_job = job;
    return true;
}

#endif

CopilotPoll *copilot_poll_start(const char *host, int interval_seconds)
{
    char script[512];
    CopilotPoll *p;

    if (!copilot_poll_valid_host(host))
        return nullptr;
    if (interval_seconds < 15)
        interval_seconds = 15;
    if (interval_seconds > 86400)
        interval_seconds = 86400;
    if (!resolve_poller_script(script, sizeof script))
        return nullptr;

    p = (CopilotPoll *)calloc(1u, sizeof *p);
    if (!p)
        return nullptr;
    SDL_strlcpy(p->host, host, sizeof p->host);
    p->interval_seconds = interval_seconds;

#ifdef _WIN32
    if (!spawn_win_poller(L"pwsh.exe", script, p->host, p->interval_seconds,
                          &p->process, &p->job) &&
        !spawn_win_poller(L"powershell.exe", script, p->host, p->interval_seconds,
                          &p->process, &p->job)) {
        free(p);
        return nullptr;
    }
#else
    char interval_str[16];
    snprintf(interval_str, sizeof interval_str, "%d", p->interval_seconds);
    char *argv[] = {
        (char *)"sh", script,
        (char *)"--host", p->host,
        (char *)"--interval", interval_str,
        nullptr
    };
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    int rc = posix_spawnp(&p->pid, "sh", &actions, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        free(p);
        return nullptr;
    }
#endif
    return p;
}

void copilot_poll_stop(CopilotPoll *p)
{
    if (!p)
        return;
#ifdef _WIN32
    if (p->job) {
        CloseHandle(p->job);
        p->job = nullptr;
    }
    if (p->process) {
        (void)TerminateProcess(p->process, 0);
        (void)WaitForSingleObject(p->process, 1000);
        CloseHandle(p->process);
        p->process = nullptr;
    }
#else
    if (p->pid > 0) {
        kill(p->pid, SIGTERM);
        (void)waitpid(p->pid, nullptr, 0);
        p->pid = 0;
    }
#endif
    free(p);
}

const char *copilot_poll_host(const CopilotPoll *p)
{
    return p ? p->host : "";
}

int copilot_poll_interval(const CopilotPoll *p)
{
    return p ? p->interval_seconds : 0;
}
