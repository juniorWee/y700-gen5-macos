// SPDX-License-Identifier: BSD-2-Clause-Patent
// Is it the graphics driver that keeps a picture waiting? Its own record of every call (package/adreno840/GpuCalls.h, baldur-gpu-calls=1), added up
// for one movement and for its longest gap. Plain C: tests/gpu_times.c.
#pragma once
#include <errno.h>
#include <string.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include "../../adreno840/GpuCalls.h"

typedef struct {int32_t pid; uint16_t method; uint32_t count, most, mostKib; uint64_t us, lock, kib;} GpuTimesRow;
enum {GpuTimesRows = 96, GpuTimesShown = 8};

// The calls of a span (nanoseconds of CLOCK_UPTIME_RAW), sorted by the time they took of it. Waits for a fence are left to the caller to judge: a
// program that has nothing else to do waits there.
static inline unsigned gpu_times_add(const GpuCall *calls, size_t count, uint64_t from, uint64_t to, mach_timebase_info_data_t base, GpuTimesRow *rows)
{
    unsigned used = 0;
    for (size_t i = 0; i < count; ++i) {
        const GpuCall c = calls[i];
        const uint64_t start = c.entered * base.numer / base.denom, end = start + c.us * 1000ull;
        const uint64_t a = start > from ? start : from, b = end < to ? end : to;
        if (b <= a) continue;
        unsigned at = 0;
        while (at < used && (rows[at].pid != c.pid || strcmp(gpu_call_name(rows[at].method), gpu_call_name(c.method)))) ++at;
        if (at == used) {
            if (used == GpuTimesRows) continue;
            rows[used++] = (GpuTimesRow){.pid = c.pid, .method = c.method};
        }
        GpuTimesRow *r = &rows[at];
        ++r->count, r->us += (b - a) / 1000, r->lock += c.lock_us, r->kib += c.kib;
        if (c.us > r->most) r->most = c.us, r->mostKib = c.kib;
    }
    for (unsigned i = 1; i < used; ++i)
        for (unsigned k = i; k && rows[k].us > rows[k - 1].us; --k) {
            const GpuTimesRow t = rows[k];
            rows[k] = rows[k - 1], rows[k - 1] = t;
        }
    return used;
}

static inline void gpu_times_print(const char *what, const GpuTimesRow *rows, unsigned used, uint32_t least)
{
    unsigned shown = 0;
    for (unsigned i = 0; i < used && shown < GpuTimesShown; ++i) {
        const GpuTimesRow *r = &rows[i];
        if (r->us < least) break;
        char name[64] = "";
        if (proc_name(r->pid, name, sizeof name) <= 0) snprintf(name, sizeof name, "%d", r->pid);
        printf("%s%s %s %ux %.1f ms", shown++ ? "; " : what, name, gpu_call_name(r->method), r->count, r->us / 1000.0);
        if (r->count > 1) printf(" (longest %.1f)", r->most / 1000.0);
        if (r->lock * 5 > r->us) printf(", %.1f of it behind others", r->lock / 1000.0);
        if (r->kib) printf(", %.1f MB", r->kib / 1024.0);
    }
    if (shown) printf("\n");
    else printf("%snone of %u kinds reached %u us\n", what, used, least);
}

// Everything between two times. False: the kernel keeps no record.
static inline bool gpu_times(const char *what, uint64_t from, uint64_t to, uint32_t least)
{
    static GpuCall calls[GpuCallsKept];       // the whole record: a busy two seconds hold more than 65536 calls, and the kernel refuses a span that does not fit
    mach_timebase_info_data_t base;
    size_t bytes = sizeof calls;
    mach_timebase_info(&base);
    uint64_t span[2] = {from * base.denom / base.numer, to * base.denom / base.numer};
    if (sysctlbyname("debug.baldur_gpu_calls", calls, &bytes, span, sizeof span)) return printf("%snot read: %s\n", what, strerror(errno)), false;
    static GpuTimesRow rows[GpuTimesRows];
    gpu_times_print(what, rows, gpu_times_add(calls, bytes / sizeof calls[0], from, to, base, rows), least);
    return true;
}
