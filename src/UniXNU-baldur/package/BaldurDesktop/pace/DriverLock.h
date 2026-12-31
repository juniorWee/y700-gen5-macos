// SPDX-License-Identifier: BSD-2-Clause-Patent
// How long WindowServer's main thread stands before the graphics driver's own lock, and in which moments a call that frees memory holds it
// (package/adreno840/DriverLock.h, baldur-gpu-calls=1): to lay it beside the pictures. Judged by work/drivers/resize-lab/tools/read_free.py, not here. Plain C: tests/driver_lock.c.
#pragma once
#include "LockTimes.h"
#include "../../adreno840/DriverLock.h"

enum {DriverFree = 4, DriverStands = 20000, DriverKinds = 256, DriverShown = 12};
typedef struct {int32_t pid; uint8_t method; double us;} DriverHolder;
typedef struct {double at, us; uint64_t tid; int32_t pid; uint8_t method;} DriverPart;

static int driver_by_got(const void *a, const void *b)
{
    const DriverLock *x = a, *y = b;
    return x->got < y->got ? -1 : x->got > y->got ? 1 : x->left < y->left ? -1 : x->left > y->left;
}
static inline uint64_t driver_ns(uint64_t ticks, mach_timebase_info_data_t base) { return ticks * base.numer / base.denom; }
static inline void driver_program(int32_t pid, char *name, size_t room)
{
    int which[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    struct kinfo_proc one;
    size_t bytes = sizeof one;
    if (pid > 0 && !sysctl(which, 4, &one, &bytes, NULL, 0) && bytes == sizeof one && *one.kp_proc.p_comm) snprintf(name, room, "%.16s#%d", one.kp_proc.p_comm, pid);
    else snprintf(name, room, pid > 0 ? "#%d" : "kernel", pid);
}
// The number of WindowServer's main thread, from what it noted itself; 0: it was not seen.
static inline uint64_t driver_main(const DriverLock *all, size_t count, int32_t pid)
{
    for (size_t i = 0; i < count; ++i) if (all[i].pid == pid && all[i].first == 1) return all[i].tid;
    return 0;
}
static inline double driver_inside(uint64_t a, uint64_t b, uint64_t from, uint64_t to)     // us
{
    a = a > from ? a : from, b = b < to ? b : to;
    return b > a ? (double)(b - a) / 1000 : 0;
}
// all is put in order of time. from, to: microseconds of the kernel's clock. A line "stand" for each wait of the main thread that reaches into the span: when it asked, in microseconds after `from`,
// how long, its call; the time it slept after it gave the lock away itself is no stand and is told as a sum, and so is what is unsure of it; behind "free" each part in which a call that frees memory held the lock, behind "nobody" each part without a holder in the record. Parts are begin+length.
// The line "holders" has every such part with a holder, whoever it was: begin+length:program:thread:method (the driver by itself is 0:0:0), to lay beside what programs say of their own calls.
static inline void driver_tell(DriverLock *all, size_t count, uint64_t from, uint64_t to, int32_t server, mach_timebase_info_data_t base)
{
    static DriverHolder kinds[DriverKinds];
    static DriverPart parts[DriverStands];
    unsigned held = 0;
    const uint64_t main = driver_main(all, count, server), zero = from * 1000;
    unsigned used = 0, stands = 0, pieces = 0, seen = 0, slept = 0, unsure = 0, crossed = 0;
    double nobody = 0, lost = 0, sleeping = 0;
    qsort(all, count, sizeof *all, driver_by_got);
    // One holder at a time: where the record says otherwise, it is broken.
    for (size_t i = 1; i < count; ++i) crossed += all[i].got < all[i - 1].left;
    for (size_t i = 0; main && i < count; ++i) {
        const DriverLock *const t = &all[i];
        if (t->pid != server || t->tid != main) continue;
        ++seen;
        const uint64_t asked = driver_ns(t->asked, base), got = driver_ns(t->got, base);
        if (got <= zero || asked >= to * 1000) continue;
        slept += (t->how & LockSlept) != 0, sleeping += t->slept / 1000.0;
        if (t->how & LockUnsure) { ++unsure; continue; }
        if (got == asked || stands++ >= DriverStands) continue;
        printf("    stand %.3f+%.3f %s; free", ((double)asked - (double)zero) / 1000, (double)(got - asked) / 1000, gpu_call_name(t->method));
        size_t first = i;                                           // the holds in that time stand right before it
        while (first && all[first - 1].left > t->asked) --first;
        double gaps[64][2];
        unsigned n = 0, more = 0;
        uint64_t at = asked;
        for (size_t k = first; k <= i; ++k) {
            const uint64_t a = k == i ? got : driver_ns(all[k].got, base), b = k == i ? got : driver_ns(all[k].left, base), begin = a > asked ? a : asked, end = b < got ? b : got;
            if (begin > at) {
                if (n < 64) gaps[n][0] = ((double)at - (double)zero) / 1000, gaps[n++][1] = (double)(begin - at) / 1000;
                else ++more;
                ++pieces, nobody += driver_inside(at, begin, zero, to * 1000);
            }
            if (end > at) at = end;
            if (k == i || end <= begin) continue;
            if (all[k].method == DriverFree) ++pieces, printf(" %.3f+%.3f", ((double)begin - (double)zero) / 1000, (double)(end - begin) / 1000);
            if (held++ < DriverStands) parts[held - 1] = (DriverPart){((double)begin - (double)zero) / 1000, (double)(end - begin) / 1000, all[k].tid, all[k].pid, all[k].method};
            const double us = driver_inside(begin, end, zero, to * 1000);
            unsigned j = 0;
            while (j < used && (kinds[j].pid != all[k].pid || kinds[j].method != all[k].method)) ++j;
            if (j == DriverKinds) { lost += us; continue; }
            if (j == used) kinds[used++] = (DriverHolder){all[k].pid, all[k].method, 0};
            kinds[j].us += us;
        }
        printf("; nobody");
        for (unsigned k = 0; k < n; ++k) printf(" %.3f+%.3f", gaps[k][0], gaps[k][1]);
        printf("%s\n", more ? " MORE THAN FIT" : "");
    }
    printf("    held while the main thread stood, ms:");
    for (unsigned shown = 0; shown < DriverShown; ++shown) {
        unsigned most = used;
        for (unsigned k = 0; k < used; ++k) if (kinds[k].us > 0 && (most == used || kinds[k].us > kinds[most].us)) most = k;
        if (most == used) break;
        char name[40];
        driver_program(kinds[most].pid, name, sizeof name);
        printf(" %s %s %.2f,", name, kinds[most].method ? gpu_call_name(kinds[most].method) : "by itself", kinds[most].us / 1000);
        kinds[most].us = 0;
    }
    for (unsigned k = 0; k < used; ++k) lost += kinds[k].us;
    printf(" others %.2f, nobody seen %.2f\n", lost / 1000, nobody / 1000);
    printf("    holders, us, %u parts:", held);
    for (unsigned k = 0; k < held && k < DriverStands; ++k)
        printf(" %.3f+%.3f:%d:%llu:%u", parts[k].at, parts[k].us, parts[k].pid, (unsigned long long)parts[k].tid, parts[k].method);
    printf("%s\n", held > DriverStands ? " MORE THAN FIT" : "");
    printf("    driver lock, us: %llu to %llu: %u stands of WindowServer's main thread, %u parts; %u records of it, %u sleeps of %.2f ms, %u unsure; %zu records in all, %u at the same time\n",
           (unsigned long long)from, (unsigned long long)to, stands, pieces, seen, slept, sleeping, unsure, count, crossed);
}
// The main thread's own calls of 0.1 ms and more, in one line: begin+length:method (from LockTimes.h's record, whose hold is the call).
static inline void driver_calls_tell(const LockTime *all, size_t count, uint64_t from, uint64_t to, int32_t server, mach_timebase_info_data_t base)
{
    printf("    main thread's calls, us:");
    for (size_t back = count; back--;) {
        const LockTime *const t = &all[back];
        const double got = (double)driver_ns(t->asked, base) / 1000 + t->wait_us - (double)from;
        if (t->pid == server && t->first && !t->alone && lock_time_gpu(t->driver) && t->held_us >= LockHoldLeast && got + t->held_us > 0 && got < (double)(to - from))
            printf(" %.0f+%u:%s", got, t->held_us, gpu_call_name(t->method));
    }
    printf("\n");
}

// After lock_times(), which has waited for the last holds to be written. The number of WindowServer's main thread, 0: not known.
static inline uint64_t driver_times(uint64_t from, uint64_t to)
{
    static DriverLock all[DriverLocksKept];
    static LockTime calls[LockTimesKept];
    size_t bytes = sizeof all, none = 0;
    mach_timebase_info_data_t base;
    if (sysctlbyname("debug.baldur_driver_lock", NULL, &none, NULL, 0) && errno == ENOENT) return 0;
    mach_timebase_info(&base);
    uint64_t span[2] = {from * 1000 * base.denom / base.numer, to * 1000 * base.denom / base.numer};
    const int32_t server = lock_server();
    if (!server) { puts("    driver lock: WindowServer was not found"); return 0; }
    if (sysctlbyname("debug.baldur_driver_lock", all, &bytes, span, sizeof span)) { printf("    driver lock: not read: %s\n", strerror(errno)); return 0; }
    driver_tell(all, bytes / sizeof all[0], from, to, server, base);
    const uint64_t main = driver_main(all, bytes / sizeof all[0], server);
    bytes = sizeof calls;
    if (sysctlbyname("debug.baldur_lock_times", calls, &bytes, span, sizeof span)) { printf("    main thread's calls: not read: %s\n", strerror(errno)); return main; }
    driver_calls_tell(calls, bytes / sizeof calls[0], from, to, server, base);
    return main;
}
