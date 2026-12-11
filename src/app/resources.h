/*
 * termica - local system resource samples for the status bar.
 *
 * Native calls run only on a request-driven background thread. Requests and
 * results are coalesced; an unchanged refresh does not invalidate an in-flight
 * sample. The caller supplies the sampling cadence and resolves disk paths.
 * Strict C99.
 */
#ifndef TERMICA_RESOURCES_H
#define TERMICA_RESOURCES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ResourceUsage {
    uint64_t used;
    uint64_t total;
    uint64_t free;
    bool valid;
} ResourceUsage;

typedef struct ResourceStats {
    ResourceUsage ram;
    ResourceUsage disk;
    double cpu_percent;
    bool cpu_valid;
    char directory[4096];
} ResourceStats;

typedef struct Resources Resources;

enum {
    RESOURCES_RAM = 1,
    RESOURCES_CPU = 2,
    RESOURCES_DISK = 4
};

/* Start an idle worker. No samples are taken until requested. */
bool resources_init(Resources **out);

/* Request the selected modules. Unknown flag bits are ignored. The disk path
 * is UTF-8 and must already be resolved by the caller. NULL, empty, or paths
 * too large for ResourceStats.directory produce an invalid disk sample, never
 * a sample of a truncated path. Disabling CPU resets its sampling baseline,
 * even when a later request re-enables it before the worker catches up.
 * Changed flags or paths discard both pending and in-flight obsolete results.
 */
void resources_request(Resources *resources, unsigned flags, const char *directory);

/* Copy the latest new result and consume it. Safe on NULL; out may be NULL.
 * directory is the exact requested disk path, or empty when it was rejected
 * for size, omitted, or disk sampling was disabled. Invalid/unrequested values
 * have valid == false (cpu_valid for CPU) and must not be displayed.
 */
bool resources_poll(Resources *resources, ResourceStats *out);

/* Stop and free the worker. Safe on NULL. Shutdown waits for an outstanding
 * native call; filesystem calls, including calls on network-mounted paths,
 * cannot be portably cancelled. Ordinary requests/polls never wait for them.
 */
void resources_close(Resources *resources);

/* RAM used = total - available. Linux requires MemAvailable, which includes
 * reclaimable caches rather than merely MemFree. macOS available is free +
 * inactive pages: inactive caches/pages are treated as reclaimable, while
 * wired, active and compressed memory remains used. No swap is included.
 * Disk used = total - physical free, whereas free is available to the caller
 * and may differ because of reserved blocks or quotas. Windows reports the
 * capacity supplied by GetDiskFreeSpaceExW (caller-scoped on quota volumes).
 * All samples describe this machine, not an SSH host.
 */

/* CPU counters in Linux order: user, nice, system, idle, iowait, irq, softirq,
 * steal. Every tick belongs to exactly one bucket; guest time is already in
 * user/nice. Windows kernel time includes idle and is split before use.
 * macOS uses host-wide 32-bit tick counters; their wrap resets the baseline.
 */
typedef struct ResourceCpuCounters {
    uint64_t ticks[8];
} ResourceCpuCounters;

typedef struct ResourceCpuBaseline {
    ResourceCpuCounters previous;
    bool valid;
} ResourceCpuBaseline;

/* Pure, allocation-free delta calculation, normalized to 0..100 across all
 * sampled cores. A zero-initialized baseline needs one successful read to
 * prime; that first read is not a CPU percentage. NULL counters reset after
 * a read failure or disable. Regression/overflow also resets. Zero elapsed
 * time is invalid but preserves the baseline. percent is untouched on false.
 */
bool resources_cpu_delta(ResourceCpuBaseline *baseline,
                         const ResourceCpuCounters *counters, double *percent);

/* Pure bounded parsers, available on every platform for deterministic tests.
 * Linux memory sizes are kB (1024 bytes), regardless of display units. The CPU
 * parser takes the aggregate "cpu" line and ignores guest/guest_nice buckets
 * rather than double-counting them. Invalid input leaves an empty output.
 */
bool resources_parse_linux_memory(const char *text, size_t length, ResourceUsage *out);
bool resources_parse_linux_cpu(const char *text, size_t length, ResourceCpuCounters *out);

/* Deterministic checks, included in --selftest; no live sampling or sleeps. */
int resources_selftest(void);

#endif /* TERMICA_RESOURCES_H */
