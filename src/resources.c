/* termica - the local resource provider. See resources.h. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "resources.h"

#include <SDL3/SDL.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#else
#include <sys/statvfs.h>
#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/host_info.h>
#include <mach/vm_statistics.h>
#include <sys/sysctl.h>
#endif
#endif

struct Resources {
    SDL_Thread *thread;
    SDL_Mutex *lock;
    SDL_Condition *wake;
    bool closing;
    bool has_request;
    unsigned flags;
    uint64_t revision;
    uint64_t cpu_epoch;
    bool disk_path_valid;
    size_t directory_length;
    char directory[4096];
    bool result_ready;
    ResourceStats result;
};

typedef struct ResourceNative {
    ResourceCpuBaseline cpu;
#ifdef __APPLE__
    mach_port_t host;
    uint64_t page_bytes;
    uint64_t memory_total;
#endif
} ResourceNative;

/* ------------------------------------------------------------------------- */
/* Pure accounting and Linux parsers                                          */
/* ------------------------------------------------------------------------- */

static bool add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (b > UINT64_MAX - a)
        return false;
    *out = a + b;
    return true;
}

static bool usage_from_free(ResourceUsage *out, uint64_t total,
                            uint64_t physical_free, uint64_t available)
{
    memset(out, 0, sizeof *out);
    if (!total || physical_free > total || available > total)
        return false;
    out->used = total - physical_free;
    out->total = total;
    out->free = available;
    out->valid = true;
    return true;
}

bool resources_cpu_delta(ResourceCpuBaseline *baseline,
                         const ResourceCpuCounters *counters, double *percent)
{
    uint64_t elapsed = 0, idle = 0;
    size_t i;

    if (!baseline || !percent)
        return false;
    if (!counters) {
        memset(baseline, 0, sizeof *baseline);
        return false;
    }
    if (!baseline->valid) {
        baseline->previous = *counters;
        baseline->valid = true;
        return false;
    }
    for (i = 0; i < 8; ++i) {
        uint64_t delta;
        if (counters->ticks[i] < baseline->previous.ticks[i])
            goto reset;
        delta = counters->ticks[i] - baseline->previous.ticks[i];
        if (!add_u64(elapsed, delta, &elapsed))
            goto reset;
        if ((i == 3 || i == 4) && !add_u64(idle, delta, &idle))
            goto reset;
    }
    baseline->previous = *counters;
    if (!elapsed)
        return false;
    *percent = 100.0 * ((double)(elapsed - idle) / (double)elapsed);
    return true;

reset:
    memset(baseline, 0, sizeof *baseline);
    return false;
}

static const char *skip_spaces(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
        ++p;
    return p;
}

static bool parse_number(const char **position, const char *end, uint64_t *out)
{
    const char *p = *position;
    uint64_t value = 0;
    if (p == end || *p < '0' || *p > '9')
        return false;
    do {
        unsigned digit = (unsigned)(*p - '0');
        if (value > (UINT64_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
        ++p;
    } while (p < end && *p >= '0' && *p <= '9');
    *position = p;
    *out = value;
    return true;
}

static bool parse_kib(const char *p, const char *end, uint64_t *bytes)
{
    uint64_t value;
    p = skip_spaces(p, end);
    if (!parse_number(&p, end, &value) || p == end ||
        (*p != ' ' && *p != '\t'))
        return false;
    p = skip_spaces(p, end);
    if ((size_t)(end - p) < 2 || p[0] != 'k' || p[1] != 'B')
        return false;
    p = skip_spaces(p + 2, end);
    if (p != end || value > UINT64_MAX / 1024)
        return false;
    *bytes = value * 1024;
    return true;
}

bool resources_parse_linux_memory(const char *text, size_t length, ResourceUsage *out)
{
    const char *p, *end;
    uint64_t total = 0, available = 0;
    bool have_total = false, have_available = false;

    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!text || !length)
        return false;
    p = text;
    end = text + length;
    while (p < end) {
        const char *line_end = memchr(p, '\n', (size_t)(end - p));
        size_t line_length;
        if (!line_end)
            line_end = end;
        line_length = (size_t)(line_end - p);
        if (line_length >= 9 && memcmp(p, "MemTotal:", 9) == 0) {
            if (have_total || !parse_kib(p + 9, line_end, &total))
                return false;
            have_total = true;
        } else if (line_length >= 13 && memcmp(p, "MemAvailable:", 13) == 0) {
            if (have_available || !parse_kib(p + 13, line_end, &available))
                return false;
            have_available = true;
        }
        p = line_end < end ? line_end + 1 : end;
    }
    return have_total && have_available &&
           usage_from_free(out, total, available, available);
}

bool resources_parse_linux_cpu(const char *text, size_t length, ResourceCpuCounters *out)
{
    ResourceCpuCounters counters = {{0}};
    const char *p, *end;
    size_t count = 0;

    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!text || length < 4 || memcmp(text, "cpu", 3) != 0 ||
        (text[3] != ' ' && text[3] != '\t'))
        return false;
    p = text + 3;
    end = text + length;
    while (p < end) {
        uint64_t value;
        p = skip_spaces(p, end);
        if (p == end || *p == '\n')
            break;
        if (!parse_number(&p, end, &value))
            return false;
        if (count < 8)
            counters.ticks[count] = value;
        ++count;
        if (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
            return false;
    }
    if (p < end && *p == '\n')
        ++p;
    if (p != end || count < 4)
        return false;
    *out = counters;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Native samples. All calls here are made outside the worker's mutex.         */
/* ------------------------------------------------------------------------- */

#ifdef _WIN32
static uint64_t filetime_ticks(FILETIME time)
{
    return ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

static bool windows_cpu_times(uint64_t *idle, uint64_t *kernel, uint64_t *user)
{
    FILETIME idle_time, kernel_time, user_time;
    WORD groups = GetActiveProcessorGroupCount();
    GROUP_AFFINITY previous;
    WORD group;
    bool success = true;

    *idle = *kernel = *user = 0;
    if (!groups)
        return false;
    if (groups == 1) {
        if (!GetSystemTimes(&idle_time, &kernel_time, &user_time))
            return false;
        *idle = filetime_ticks(idle_time);
        *kernel = filetime_ticks(kernel_time);
        *user = filetime_ticks(user_time);
        return true;
    }
    /* GetSystemTimes covers the calling thread's processor group on machines
     * with more than 64 CPUs. Visit each group on this dedicated worker, so
     * the percentage still represents every core, not just the first group. */
    if (!GetThreadGroupAffinity(GetCurrentThread(), &previous))
        return false;
    for (group = 0; group < groups; ++group) {
        GROUP_AFFINITY affinity;
        DWORD processors = GetActiveProcessorCount(group);
        unsigned mask_bits = (unsigned)(sizeof(KAFFINITY) * 8);
        memset(&affinity, 0, sizeof affinity);
        if (!processors || processors > mask_bits) {
            success = false;
            break;
        }
        affinity.Group = group;
        affinity.Mask = processors == mask_bits ? ~(KAFFINITY)0 :
                        (((KAFFINITY)1 << processors) - 1);
        if (!SetThreadGroupAffinity(GetCurrentThread(), &affinity, NULL) ||
            !GetSystemTimes(&idle_time, &kernel_time, &user_time) ||
            !add_u64(*idle, filetime_ticks(idle_time), idle) ||
            !add_u64(*kernel, filetime_ticks(kernel_time), kernel) ||
            !add_u64(*user, filetime_ticks(user_time), user)) {
            success = false;
            break;
        }
    }
    if (!SetThreadGroupAffinity(GetCurrentThread(), &previous, NULL))
        success = false;
    return success;
}

static bool native_cpu(ResourceNative *native, ResourceCpuCounters *out)
{
    uint64_t idle, kernel, user;
    (void)native;
    if (!windows_cpu_times(&idle, &kernel, &user) || kernel < idle)
        return false;
    memset(out, 0, sizeof *out);
    out->ticks[0] = user;
    out->ticks[2] = kernel - idle;
    out->ticks[3] = idle;
    return true;
}

static bool native_ram(ResourceNative *native, ResourceUsage *out)
{
    MEMORYSTATUSEX memory;
    (void)native;
    memset(&memory, 0, sizeof memory);
    memory.dwLength = (DWORD)sizeof memory;
    if (!GlobalMemoryStatusEx(&memory))
        return false;
    return usage_from_free(out, memory.ullTotalPhys,
                           memory.ullAvailPhys, memory.ullAvailPhys);
}

static bool native_disk(const char *directory, ResourceUsage *out)
{
    WCHAR path[4096];
    ULARGE_INTEGER available, total, physical_free;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, directory, -1,
                             path, (int)(sizeof path / sizeof path[0])) ||
        !GetDiskFreeSpaceExW(path, &available, &total, &physical_free))
        return false;
    return usage_from_free(out, total.QuadPart, physical_free.QuadPart,
                           available.QuadPart);
}
#else
#ifdef __linux__
/* Read bounded proc data without stdio's per-open heap buffers. CPU sampling
 * stops at the aggregate line, never scans thousands of per-core rows. */
static bool read_proc(const char *path, char *buffer, size_t capacity,
                      bool first_line, size_t *length)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t used = 0;
    bool success = false;
    if (fd < 0)
        return false;
    while (used < capacity) {
        ssize_t count = read(fd, buffer + used, capacity - used);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            goto done;
        }
        if (!count) {
            success = used > 0;
            goto done;
        }
        if (first_line) {
            char *newline = memchr(buffer + used, '\n', (size_t)count);
            if (newline) {
                used = (size_t)(newline - buffer);
                success = used > 0;
                goto done;
            }
        }
        used += (size_t)count;
    }
    if (!first_line) {
        char extra;
        ssize_t count;
        do {
            count = read(fd, &extra, 1);
        } while (count < 0 && errno == EINTR);
        success = count == 0;
    }
done:
    close(fd);
    if (!success || memchr(buffer, '\0', used))
        return false;
    *length = used;
    return true;
}

static bool native_cpu(ResourceNative *native, ResourceCpuCounters *out)
{
    char buffer[1024];
    size_t length;
    (void)native;
    return read_proc("/proc/stat", buffer, sizeof buffer, true, &length) &&
           resources_parse_linux_cpu(buffer, length, out);
}

static bool native_ram(ResourceNative *native, ResourceUsage *out)
{
    char buffer[8192];
    size_t length;
    (void)native;
    return read_proc("/proc/meminfo", buffer, sizeof buffer, false, &length) &&
           resources_parse_linux_memory(buffer, length, out);
}
#elif defined(__APPLE__)
static bool mac_host(ResourceNative *native)
{
    if (native->host == MACH_PORT_NULL)
        native->host = mach_host_self();
    return native->host != MACH_PORT_NULL;
}

static bool native_cpu(ResourceNative *native, ResourceCpuCounters *out)
{
    host_cpu_load_info_data_t cpu;
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    if (!mac_host(native) ||
        host_statistics(native->host, HOST_CPU_LOAD_INFO,
                        (host_info_t)&cpu, &count) != KERN_SUCCESS ||
        count != HOST_CPU_LOAD_INFO_COUNT)
        return false;
    memset(out, 0, sizeof *out);
    out->ticks[0] = (uint32_t)cpu.cpu_ticks[CPU_STATE_USER];
    out->ticks[1] = (uint32_t)cpu.cpu_ticks[CPU_STATE_NICE];
    out->ticks[2] = (uint32_t)cpu.cpu_ticks[CPU_STATE_SYSTEM];
    out->ticks[3] = (uint32_t)cpu.cpu_ticks[CPU_STATE_IDLE];
    return true;
}

static bool native_ram(ResourceNative *native, ResourceUsage *out)
{
    vm_statistics64_data_t memory;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    uint64_t pages, available;
    if (!mac_host(native))
        return false;
    if (!native->page_bytes) {
        vm_size_t page_bytes;
        if (host_page_size(native->host, &page_bytes) != KERN_SUCCESS || !page_bytes)
            return false;
        native->page_bytes = page_bytes;
    }
    if (!native->memory_total) {
        uint64_t total;
        size_t size = sizeof total;
        if (sysctlbyname("hw.memsize", &total, &size, NULL, 0) != 0 ||
            size != sizeof total || !total)
            return false;
        native->memory_total = total;
    }
    if (host_statistics64(native->host, HOST_VM_INFO64,
                          (host_info64_t)&memory, &count) != KERN_SUCCESS ||
        count != HOST_VM_INFO64_COUNT ||
        !add_u64(memory.free_count, memory.inactive_count, &pages) ||
        pages > UINT64_MAX / native->page_bytes)
        return false;
    available = pages * native->page_bytes;
    return usage_from_free(out, native->memory_total, available, available);
}
#else
static bool native_cpu(ResourceNative *native, ResourceCpuCounters *out)
{
    (void)native;
    (void)out;
    return false;
}

static bool native_ram(ResourceNative *native, ResourceUsage *out)
{
    (void)native;
    (void)out;
    return false;
}
#endif

static bool native_disk(const char *directory, ResourceUsage *out)
{
    struct statvfs filesystem;
    uint64_t unit, total, physical_free, available;
    if (statvfs(directory, &filesystem) != 0)
        return false;
    unit = filesystem.f_frsize ? filesystem.f_frsize : filesystem.f_bsize;
    if (!unit || (uint64_t)filesystem.f_blocks > UINT64_MAX / unit ||
        (uint64_t)filesystem.f_bfree > UINT64_MAX / unit ||
        (uint64_t)filesystem.f_bavail > UINT64_MAX / unit)
        return false;
    total = (uint64_t)filesystem.f_blocks * unit;
    physical_free = (uint64_t)filesystem.f_bfree * unit;
    available = (uint64_t)filesystem.f_bavail * unit;
    return usage_from_free(out, total, physical_free, available);
}
#endif

/* ------------------------------------------------------------------------- */
/* Request-only worker                                                        */
/* ------------------------------------------------------------------------- */

static int SDLCALL resources_thread(void *userdata)
{
    Resources *resources = (Resources *)userdata;
    ResourceNative native;
    uint64_t cpu_epoch = 0;
    memset(&native, 0, sizeof native);

    for (;;) {
        ResourceStats stats;
        ResourceCpuCounters counters;
        unsigned flags;
        uint64_t revision, request_cpu_epoch;
        bool disk_path_valid;
        memset(&stats, 0, sizeof stats);

        SDL_LockMutex(resources->lock);
        while (!resources->has_request && !resources->closing)
            SDL_WaitCondition(resources->wake, resources->lock);
        if (resources->closing) {
            SDL_UnlockMutex(resources->lock);
            break;
        }
        flags = resources->flags;
        revision = resources->revision;
        request_cpu_epoch = resources->cpu_epoch;
        disk_path_valid = resources->disk_path_valid;
        if (disk_path_valid)
            memcpy(stats.directory, resources->directory, resources->directory_length + 1);
        resources->has_request = false;
        SDL_UnlockMutex(resources->lock);

        if (cpu_epoch != request_cpu_epoch) {
            resources_cpu_delta(&native.cpu, NULL, &stats.cpu_percent);
            cpu_epoch = request_cpu_epoch;
        }
        if ((flags & RESOURCES_CPU) && native_cpu(&native, &counters))
            stats.cpu_valid = resources_cpu_delta(&native.cpu, &counters, &stats.cpu_percent);
        else
            resources_cpu_delta(&native.cpu, NULL, &stats.cpu_percent);
        if (flags & RESOURCES_RAM)
            native_ram(&native, &stats.ram);
        if ((flags & RESOURCES_DISK) && disk_path_valid)
            native_disk(stats.directory, &stats.disk);

        SDL_LockMutex(resources->lock);
        /* Only identity changes invalidate samples. Identical refresh requests
         * can queue another sample without starving publication of this one. */
        if (!resources->closing && revision == resources->revision) {
            resources->result = stats;
            resources->result_ready = true;
        }
        SDL_UnlockMutex(resources->lock);
    }
#ifdef __APPLE__
    if (native.host != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), native.host);
#endif
    return 0;
}

bool resources_init(Resources **out)
{
    Resources *resources;
    if (!out)
        return false;
    *out = NULL;
    resources = (Resources *)calloc(1, sizeof *resources);
    if (!resources)
        return false;
    resources->lock = SDL_CreateMutex();
    if (!resources->lock)
        goto fail;
    resources->wake = SDL_CreateCondition();
    if (!resources->wake)
        goto fail;
    resources->thread = SDL_CreateThread(resources_thread, "termica-resources", resources);
    if (!resources->thread)
        goto fail;
    *out = resources;
    return true;

fail:
    if (resources->wake)
        SDL_DestroyCondition(resources->wake);
    if (resources->lock)
        SDL_DestroyMutex(resources->lock);
    free(resources);
    return false;
}

void resources_request(Resources *resources, unsigned flags, const char *directory)
{
    size_t length = 0;
    bool path_valid;
    bool changed;
    if (!resources)
        return;
    flags &= RESOURCES_RAM | RESOURCES_CPU | RESOURCES_DISK;
    if ((flags & RESOURCES_DISK) && directory) {
        while (length < sizeof resources->directory && directory[length])
            ++length;
    }
    path_valid = length > 0 && length < sizeof resources->directory;
    if (!path_valid)
        length = 0;

    SDL_LockMutex(resources->lock);
    changed = flags != resources->flags || path_valid != resources->disk_path_valid ||
              length != resources->directory_length ||
              (length && memcmp(directory, resources->directory, length) != 0);
    if ((flags & RESOURCES_CPU) != (resources->flags & RESOURCES_CPU))
        ++resources->cpu_epoch;
    if (changed) {
        ++resources->revision;
        resources->result_ready = false;
        resources->flags = flags;
        resources->disk_path_valid = path_valid;
        resources->directory_length = length;
        if (length)
            memcpy(resources->directory, directory, length);
        resources->directory[length] = '\0';
    }
    resources->has_request = true;
    SDL_SignalCondition(resources->wake);
    SDL_UnlockMutex(resources->lock);
}

bool resources_poll(Resources *resources, ResourceStats *out)
{
    bool ready;
    if (!resources)
        return false;
    SDL_LockMutex(resources->lock);
    ready = resources->result_ready;
    if (ready) {
        if (out)
            *out = resources->result;
        resources->result_ready = false;
    }
    SDL_UnlockMutex(resources->lock);
    return ready;
}

void resources_close(Resources *resources)
{
    if (!resources)
        return;
    SDL_LockMutex(resources->lock);
    resources->closing = true;
    SDL_SignalCondition(resources->wake);
    SDL_UnlockMutex(resources->lock);
    SDL_WaitThread(resources->thread, NULL);
    SDL_DestroyCondition(resources->wake);
    SDL_DestroyMutex(resources->lock);
    free(resources);
}
