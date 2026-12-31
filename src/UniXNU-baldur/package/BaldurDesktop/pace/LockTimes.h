// SPDX-License-Identifier: BSD-2-Clause-Patent
// The waits of WindowServer's threads for the lock of a driver's connection: half a millisecond and more one line each, with who held it (package/adreno840/LockTimes.h,
// baldur-gpu-calls=1): to lay them beside the pictures. Judged by work of its own, not here. Plain C: tests/lock_times.c.
#pragma once
#include <errno.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include "../../adreno840/GpuCalls.h"
#include "../../adreno840/LockTimes.h"

enum {LockHolders = 64, LockShown = 8, LockTold = 3000, LockLineLeast = 500};
typedef struct {const LockTime *who; uint32_t us;} LockHolder;

static inline const char *lock_method_name(uint8_t method)
{
    return method == LockMap ? "map into" : method == LockUnmap ? "unmap from" : method == LockShared ? "map shared" : gpu_call_name(method);
}
// main, or the thread's name and number|the driver's class|what it called|alone or shared
static inline void lock_who(const LockTime *t)
{
    char thread[33] = "", method[24];
    snprintf(thread, sizeof thread, "%.32s", t->thread);
    for (char *c = thread; *c; ++c) if (strchr("|;<\n", *c)) *c = '_';
    if (lock_time_gpu(t->driver) || t->method >= LockMap) snprintf(method, sizeof method, "%s", lock_method_name(t->method));
    else snprintf(method, sizeof method, "method %u", t->method);
    if (t->first) printf("main");
    else printf("%s#%llu", thread, (unsigned long long)t->tid);
    printf("|%.24s|%s|%s", t->driver, method, t->alone ? "alone" : "shared");
}
static int lock_by_start(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
typedef struct {uint64_t spans[8192][2]; size_t used; bool full;} LockSpans;
static inline void lock_span(LockSpans *to, uint64_t from, uint64_t end)
{
    if (to->used == sizeof to->spans / sizeof to->spans[0]) to->full = true;
    else to->spans[to->used][0] = from, to->spans[to->used++][1] = end;
}
// How long at least one of them lasts, in microseconds: two at once count once.
static inline uint32_t lock_spans_us(LockSpans *of)
{
    uint64_t sum = 0, end = 0;
    qsort(of->spans, of->used, sizeof of->spans[0], lock_by_start);
    for (size_t i = 0; i < of->used; ++i) {
        const uint64_t a = of->spans[i][0] > end ? of->spans[i][0] : end;
        if (of->spans[i][1] > a) sum += of->spans[i][1] - a, end = of->spans[i][1];
    }
    return (uint32_t)(sum / 1000);
}
typedef struct {LockHolder holders[LockHolders]; unsigned kinds; uint32_t us, covered, fence; bool full;} LockHeld;
// Who held the lock while record w waited, inside the span (microseconds): by thread, method and way, the longest first. covered: the microseconds in which anybody did, fence: in which a call that waits for the GPU
// did. A hold under 100 us is in the record only if it waited long itself. full: there were more than fit, so the numbers are too small.
static inline LockHeld lock_holders(const LockTime *all, size_t count, size_t w, mach_timebase_info_data_t base, uint64_t begin, uint64_t end)
{
    static LockSpans any, fences;
    LockHeld held = {.kinds = 0};
    any.used = fences.used = 0, any.full = fences.full = false;
    const uint64_t asked = all[w].asked * base.numer / base.denom, had = asked + all[w].wait_us * 1000ull;
    const uint64_t from = asked > begin * 1000 ? asked : begin * 1000, to = had < end * 1000 ? had : end * 1000;
    held.us = to > from ? (uint32_t)((to - from) / 1000) : 0;
    for (size_t i = 0; i < count; ++i) {
        if (i == w || all[i].client != all[w].client || strncmp(all[i].driver, all[w].driver, sizeof all[w].driver)) continue;
        const uint64_t got = all[i].asked * base.numer / base.denom + all[i].wait_us * 1000ull, left = got + all[i].held_us * 1000ull;
        const uint64_t a = got > from ? got : from, b = left < to ? left : to;
        if (b <= a) continue;
        lock_span(&any, a, b);
        if (lock_time_gpu(all[i].driver) && all[i].method == 6) lock_span(&fences, a, b);
        unsigned k = 0;
        while (k < held.kinds && (held.holders[k].who->method != all[i].method || held.holders[k].who->alone != all[i].alone || held.holders[k].who->tid != all[i].tid)) ++k;
        if (k == LockHolders) { held.full = true; continue; }
        if (k == held.kinds) held.holders[held.kinds++] = (LockHolder){&all[i], 0};
        held.holders[k].us += (uint32_t)((b - a) / 1000);
    }
    held.covered = lock_spans_us(&any), held.fence = lock_spans_us(&fences), held.full |= any.full || fences.full;
    for (unsigned i = 1; i < held.kinds; ++i)
        for (unsigned k = i; k && held.holders[k].us > held.holders[k - 1].us; --k) {
            const LockHolder t = held.holders[k];
            held.holders[k] = held.holders[k - 1], held.holders[k - 1] = t;
        }
    return held;
}

// from, to: microseconds of the kernel's clock. One line for each wait of `pid` that reaches into the span: when it began after `from`, its length, who waited, then the eight who held
// it longest, then, of what lies in the span, how much a call that waits for the GPU held it ("fence"), and how much nobody in the record accounts for. The first line has the number of these lines and what is too short for one.
static inline unsigned lock_waits_print(const LockTime *all, size_t count, uint64_t from, uint64_t to, int32_t pid, mach_timebase_info_data_t base)
{
    unsigned waits = 0, brief = 0;
    uint64_t briefly = 0;
    for (int told = 0; told < 2; ++told) {
        unsigned n = 0;
        for (size_t back = count; back--;) {                        // the newest came first
            const LockTime *const t = &all[back];
            const uint64_t at = t->asked * base.numer / base.denom / 1000;
            if (t->pid != pid || t->wait_us < LockWaitLeast || at + t->wait_us <= from || at >= to) continue;
            if (t->wait_us < LockLineLeast) { brief += !told, briefly += told ? 0 : t->wait_us; continue; }
            if (n++ >= LockTold || !told) continue;
            const LockHeld held = lock_holders(all, count, back, base, from, to);
            printf("    lock %lld+%u ", (long long)(at - from), t->wait_us);
            lock_who(t);
            printf(" <");
            for (unsigned k = 0; k < held.kinds && k < LockShown; ++k) printf(" "), lock_who(held.holders[k].who), printf(" %u;", held.holders[k].us);
            printf(" fence %u, nobody seen %u%s\n", held.fence, held.us > held.covered ? held.us - held.covered : 0, held.full ? ", MORE THAN FIT" : "");
        }
        if (!told) waits = n, printf("    locks, us: %llu to %llu: %u waits of WindowServer from %u us on, %u shorter ones (from %u) of %llu us together; %zu records\n",
                                      (unsigned long long)from, (unsigned long long)to, waits, LockLineLeast, brief, LockWaitLeast, (unsigned long long)briefly, count);
    }
    return waits;
}

// The number of WindowServer; 0: there is none. From the list of all processes: proc_name() has no name for another user's program (rounds 187 and 188).
static inline int32_t lock_server(void)
{
    int name[] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL};
    int32_t found = 0;
    for (int once = 0; once < 5 && !found; ++once) {                // the list can grow between the two calls
        size_t bytes = 0;
        if (sysctl(name, 3, NULL, &bytes, NULL, 0)) continue;
        bytes += bytes / 4;
        struct kinfo_proc *const all = malloc(bytes);
        if (!all) break;
        if (!sysctl(name, 3, all, &bytes, NULL, 0))
            for (size_t i = 0; i < bytes / sizeof *all && !found; ++i)
                if (!strcmp(all[i].kp_proc.p_comm, "WindowServer")) found = all[i].kp_proc.p_pid;
        free(all);
    }
    return found;
}
static inline void lock_tell(const LockTime *all, size_t count, uint64_t from, uint64_t to, mach_timebase_info_data_t base)
{
    const int32_t server = lock_server();
    if (!server) { puts("    locks: WindowServer was not found"); return; }
    unsigned main = 0;                                              // none: then "no wait" would say nothing
    for (size_t i = 0; i < count; ++i) main += all[i].pid == server && all[i].first && all[i].alone && lock_time_gpu(all[i].driver);
    printf("    locks: %u records of the main thread alone on the graphics driver\n", main);
    (void)lock_waits_print(all, count, from, to, server, base);
}

// False: this kernel keeps no such record, and nothing is printed. Waits a tenth of a second first: a hold is written when it ends.
static inline bool lock_times(uint64_t from, uint64_t to)
{
    static LockTime all[LockTimesKept];
    size_t bytes = sizeof all, none = 0;
    mach_timebase_info_data_t base;
    if (sysctlbyname("debug.baldur_lock_times", NULL, &none, NULL, 0) && errno == ENOENT) return false;
    struct timespec tenth = {0, 100000000};
    (void)nanosleep(&tenth, NULL);
    mach_timebase_info(&base);
    uint64_t span[2] = {from * 1000 * base.denom / base.numer, to * 1000 * base.denom / base.numer};
    if (sysctlbyname("debug.baldur_lock_times", all, &bytes, span, sizeof span)) return printf("    locks: not read: %s\n", strerror(errno)), true;
    lock_tell(all, bytes / sizeof all[0], from, to, base);
    return true;
}
