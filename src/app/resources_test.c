/* Pure resource-accounting checks, included in --selftest. */
#include "resources.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void check(bool passed, const char *description)
{
    printf("%s  %s\n", passed ? "PASS" : "FAIL", description);
    if (!passed)
        ++failures;
}

static bool near(double actual, double expected)
{
    return fabs(actual - expected) < 0.000001;
}

static bool memory(const char *text, uint64_t used, uint64_t total, uint64_t available)
{
    ResourceUsage usage;
    return resources_parse_linux_memory(text, strlen(text), &usage) &&
           usage.valid && usage.used == used && usage.total == total &&
           usage.free == available;
}

static bool rejects_memory(const char *text)
{
    ResourceUsage usage = {1, 2, 1, true};
    return !resources_parse_linux_memory(text, strlen(text), &usage) &&
           !usage.valid && !usage.used && !usage.total && !usage.free;
}

static bool rejects_cpu(const char *text)
{
    ResourceCpuCounters counters = {{1, 2, 3, 4, 5, 6, 7, 8}};
    ResourceCpuCounters empty = {{0}};
    return !resources_parse_linux_cpu(text, strlen(text), &counters) &&
           memcmp(&counters, &empty, sizeof counters) == 0;
}

int resources_selftest(void)
{
    ResourceCpuBaseline baseline = {{{0}}, false};
    ResourceCpuCounters before = {{100, 20, 40, 500, 30, 5, 10, 15}};
    ResourceCpuCounters after = {{400, 70, 140, 900, 80, 25, 60, 45}};
    ResourceCpuCounters guest_before, guest_after;
    double percent = -1.0;
    bool passed;
    failures = 0;

    check(!resources_cpu_delta(&baseline, &before, &percent) &&
          baseline.valid && percent == -1.0,
          "CPU first successful counter read primes without a fabricated percentage");
    /* Eight cores accumulated 1000 ticks: 550 busy and 450 idle/iowait. */
    check(resources_cpu_delta(&baseline, &after, &percent) && near(percent, 55.0),
          "CPU aggregates all cores and counts iowait as idle");

    percent = -1.0;
    check(!resources_cpu_delta(&baseline, &after, &percent) &&
          baseline.valid && percent == -1.0,
          "CPU zero elapsed time is invalid, not invented idle");
    before = after;
    after.ticks[3] += 800;
    check(resources_cpu_delta(&baseline, &after, &percent) && near(percent, 0.0),
          "CPU real all-idle interval produces zero percent");
    after.ticks[0] += 800;
    check(resources_cpu_delta(&baseline, &after, &percent) && near(percent, 100.0),
          "CPU all-busy interval is normalized to one hundred percent");

    before = after;
    --after.ticks[4];
    after.ticks[0] += 1000;
    percent = -1.0;
    passed = !resources_cpu_delta(&baseline, &after, &percent) &&
             !baseline.valid && percent == -1.0;
    after = before;
    passed = passed && !resources_cpu_delta(&baseline, &after, &percent) && baseline.valid;
    after.ticks[0] += 100;
    after.ticks[3] += 100;
    passed = passed && resources_cpu_delta(&baseline, &after, &percent) && near(percent, 50.0);
    check(passed, "CPU individual counter regression resets even if aggregate time increases");

    percent = -1.0;
    passed = !resources_cpu_delta(&baseline, NULL, &percent) &&
             !baseline.valid && percent == -1.0;
    passed = passed && !resources_cpu_delta(&baseline, &after, &percent) &&
             baseline.valid && percent == -1.0;
    check(passed, "CPU read failure or disable requires a fresh priming read");

    resources_cpu_delta(&baseline, NULL, &percent);
    memset(&before, 0, sizeof before);
    resources_cpu_delta(&baseline, &before, &percent);
    after = before;
    after.ticks[0] = UINT64_MAX;
    after.ticks[3] = 1;
    check(!resources_cpu_delta(&baseline, &after, &percent) && !baseline.valid,
          "CPU elapsed counter sum overflow is invalid and resets the baseline");

    resources_cpu_delta(&baseline, NULL, &percent);
    passed = resources_parse_linux_cpu("cpu 100 20 30 400 5 6 7 8 50 10\n",
                                      strlen("cpu 100 20 30 400 5 6 7 8 50 10\n"), &guest_before) &&
             resources_parse_linux_cpu("cpu 200 40 60 450 5 6 7 8 110 30\n",
                                      strlen("cpu 200 40 60 450 5 6 7 8 110 30\n"), &guest_after);
    passed = passed && !resources_cpu_delta(&baseline, &guest_before, &percent) &&
             resources_cpu_delta(&baseline, &guest_after, &percent) && near(percent, 75.0);
    check(passed, "Linux guest and guest_nice are not double-counted as additional busy time");
    check(resources_parse_linux_cpu("cpu\t1 2 3 4", 11, &before) &&
          before.ticks[0] == 1 && before.ticks[3] == 4 && before.ticks[7] == 0,
          "Linux aggregate CPU accepts missing optional buckets");
    check(rejects_cpu("cpu0 1 2 3 4") && rejects_cpu("cpu 1 2 3") &&
          rejects_cpu("cpu 1 -2 3 4") && rejects_cpu("cpu 1 2 3 4junk") &&
          rejects_cpu("cpu 18446744073709551616 2 3 4") &&
          rejects_cpu("cpu 1 2 3 4\ncpu0 1 2 3 4"),
          "Linux CPU rejects malformed, overflowing and nonaggregate samples");

    check(memory("MemTotal: 1000 kB\nMemFree: 100 kB\nBuffers: 50 kB\n"
                 "Cached: 400 kB\nMemAvailable: 700 kB\n",
                 300 * 1024, 1000 * 1024, 700 * 1024),
          "Linux RAM uses reclaimable MemAvailable, not MemFree or a cache sum");
    check(memory("MemAvailable:\t0 kB\nMemTotal: 1 kB", 1024, 1024, 0) &&
          memory("MemTotal: 1 kB\nMemAvailable: 1 kB\n", 0, 1024, 1024),
          "Linux RAM handles fully used and fully available memory in binary kB");
    check(rejects_memory("MemTotal: 1000 kB\nMemFree: 900 kB\n") &&
          rejects_memory("MemAvailable: 1 kB\n") &&
          rejects_memory("MemTotal: 0 kB\nMemAvailable: 0 kB\n") &&
          rejects_memory("MemTotal: 1 kB\nMemAvailable: 2 kB\n"),
          "Linux RAM rejects absent availability and impossible totals");
    check(rejects_memory("MemTotal: -1 kB\nMemAvailable: 0 kB\n") &&
          rejects_memory("MemTotal: 2 MB\nMemAvailable: 1 kB\n") &&
          rejects_memory("MemTotal: 2 kBjunk\nMemAvailable: 1 kB\n") &&
          rejects_memory("MemTotal: 18446744073709551616 kB\nMemAvailable: 0 kB\n") &&
          rejects_memory("MemTotal: 18014398509481984 kB\nMemAvailable: 0 kB\n") &&
          rejects_memory("MemTotal: 2 kB\nMemTotal: 3 kB\nMemAvailable: 1 kB\n"),
          "Linux RAM rejects malformed units, duplicates and byte conversion overflow");
    return failures;
}
