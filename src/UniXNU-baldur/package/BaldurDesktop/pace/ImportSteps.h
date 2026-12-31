// SPDX-License-Identifier: BSD-2-Clause-Patent
// The parts of every import and map of WindowServer's main thread in a span of time (package/adreno840/ImportSteps.h, baldur-gpu-calls=2), and their sums for each program.
// Judged by work/drivers/resize-lab/tools/read_steps.py, not here. Plain C: tests/import_steps.c.
#pragma once
#include "DriverLock.h"
#include "../../adreno840/ImportSteps.h"

enum {StepPrograms = 32, StepShown = 12, StepPlaces = 9, StepBack = 8192, StepCallImport = 16, StepCallMap = 3};
typedef struct {int32_t pid; uint8_t kind; unsigned calls, bare; uint64_t pages, runs; double wait, ran, us[StepPlaces], all;} StepSum;
typedef struct {double us, ran;} StepPart;

static inline double step_us(uint64_t from, uint64_t to, mach_timebase_info_data_t base) { return to > from ? (double)(to - from) * base.numer / base.denom / 1000 : 0; }

// The parts of the call all[at], which wrote them just before it was over itself; all is newest first. NULL: it has none, or the import did not come to the client's books.
static inline const ImportStep *step_parts(const ImportStep *all, size_t count, size_t at)
{
    const uint8_t kind = all[at].kind == StepImport ? StepPages : StepTables;
    if (kind == StepPages && (!all[at].t[3] || !all[at].t[4])) return NULL;
    for (size_t i = at + 1; i < count && i - at <= StepBack; ++i)
        if (all[i].kind == kind && all[i].tid == all[at].tid) return all[i].t[0] >= all[at].t[0] && import_step_ended(&all[i]) <= all[at].t[1] ? &all[i] : NULL;
    return NULL;
}
// Its time in pieces, from entering the driver to leaving it. An import 9: before, make, pin, room, walk, look, between, books, after; a map 8: before, checks, routes, place, cache, tables,
// lists, after; 1 where the parts are not known.
static inline unsigned step_split(const ImportStep *call, const ImportStep *parts, StepPart *to, mach_timebase_info_data_t base)
{
    uint64_t t[StepPlaces + 1], ran[StepPlaces + 1];
    unsigned n = 0;
#define STEP_AT(from, place) (t[n] = (from)->t[place], ran[n++] = (from)->ran[place])
    STEP_AT(call, 0);
    for (unsigned i = 0; parts && i < (parts->kind == StepPages ? 6u : 7u); ++i) STEP_AT(parts, i);
    if (parts && parts->kind == StepPages) STEP_AT(call, 3), STEP_AT(call, 4);
    STEP_AT(call, 1);
#undef STEP_AT
    for (unsigned i = 0; i + 1 < n; ++i) to[i] = (StepPart){step_us(t[i], t[i + 1], base), step_us(ran[i], ran[i + 1], base)};
    return n - 1;
}
static inline bool step_in(const ImportStep *t, uint64_t from, uint64_t to, mach_timebase_info_data_t base)
{
    return t->kind <= StepMap && driver_ns(t->t[1], base) > from * 1000 && driver_ns(t->t[0], base) < to * 1000;
}
// Calls of the program that lie within the span and are in one of the two records only; each call is matched once, with the first of its kind that began inside it.
static inline unsigned step_lone(const ImportStep *all, size_t count, const GpuCall *calls, size_t told, uint64_t from, uint64_t to, int32_t pid, mach_timebase_info_data_t base)
{
    static bool taken[ImportStepsKept];
    unsigned lone = 0;
    memset(taken, 0, sizeof taken);
    for (size_t i = told; i--;) {
        const GpuCall *const c = &calls[i];
        if (c->pid != pid || (c->method != StepCallImport && c->method != StepCallMap)) continue;
        const uint8_t kind = c->method == StepCallImport ? StepImport : StepMap;
        const uint64_t began = driver_ns(c->entered, base), ended = began + (c->us + 1ull) * 1000;
        size_t best = count;
        for (size_t j = 0; j < count; ++j) {
            const uint64_t at = driver_ns(all[j].t[0], base);
            if (!taken[j] && all[j].pid == pid && all[j].kind == kind && all[j].status == c->status && at >= began && at <= ended && (best == count || all[j].t[0] < all[best].t[0])) best = j;
        }
        if (best < count) taken[best] = true;
        else lone += began > from * 1000 && ended < to * 1000;
    }
    for (size_t j = 0; j < count; ++j)
        lone += !taken[j] && all[j].pid == pid && all[j].kind <= StepMap && driver_ns(all[j].t[0], base) > from * 1000 && driver_ns(all[j].t[1], base) < to * 1000;
    return lone;
}
// all: newest first, and with some time before the span, for the parts of its first call. from, to: microseconds of the kernel's clock. main: the thread. others: how many of these calls of
// WindowServer the record of all calls has; lone: step_lone. For each call: when it began, in microseconds after `from`:its parts, each with the time that its thread ran on a processor:4 KiB pages:runs of them:how often
// the descriptor was asked:how (ImportSteps.h):us it waited for the lock:what it answered.
static inline void step_tell(const ImportStep *all, size_t count, uint64_t from, uint64_t to, int32_t server, uint64_t main, unsigned others, unsigned lone, mach_timebase_info_data_t base)
{
    static StepSum sums[StepPrograms];
    unsigned used = 0, mine[3] = {0, 0, 0}, bare = 0, here = 0, lost = 0;
    for (uint8_t kind = StepImport; kind <= StepMap; ++kind) {
        printf(kind == StepImport ? "    imports, us:" : "    maps, us:");
        for (size_t i = count; i--;) {
            const ImportStep *const t = &all[i];
            if (t->kind != kind || !step_in(t, from, to, base)) continue;
            const ImportStep *const parts = step_parts(all, count, i);
            StepPart us[StepPlaces];
            const unsigned n = step_split(t, parts, us, base);
            const double wait = step_us(0, t->t[2], base);
            here += t->pid == server;
            unsigned k = 0;
            while (k < used && (sums[k].pid != t->pid || sums[k].kind != kind)) ++k;
            if (k == StepPrograms) ++lost;
            else {
                if (k == used) sums[used++] = (StepSum){.pid = t->pid, .kind = kind};
                StepSum *const s = &sums[k];
                ++s->calls, s->bare += !parts, s->wait += wait, s->ran += step_us(t->ran[0], t->ran[1], base), s->all += step_us(t->t[0], t->t[1], base);
                if (parts) s->pages += parts->pages, s->runs += parts->runs;
                for (unsigned j = 0; j < n; ++j) s->us[j] += us[j].us;
            }
            if (t->pid != server || !main || t->tid != main) continue;
            ++mine[kind], bare += !parts;
            printf(" %.2f:", (double)driver_ns(t->t[0], base) / 1000 - (double)from);
            for (unsigned j = 0; j < n; ++j) printf("%s%.2f/%.2f", j ? "," : "", us[j].us, us[j].ran);
            printf(":%u:%u:%u:%u:%.2f:%x", parts ? parts->pages : 0, parts ? parts->runs : 0, parts ? parts->asks : 0, parts ? parts->how : 0, wait, t->status);
        }
        printf("\n");
    }
    for (unsigned shown = 0; shown < StepShown; ++shown) {
        unsigned most = used;
        for (unsigned k = 0; k < used; ++k) if (sums[k].all > 0 && (most == used || sums[k].all > sums[most].all)) most = k;
        if (most == used) break;
        StepSum *const s = &sums[most];
        char name[40];
        driver_program(s->pid, name, sizeof name);
        printf("    steps of %s %s: %u calls, %u without parts, %llu pages in %llu runs; ms: %.3f, waited %.3f, ran %.3f;", name, s->kind == StepImport ? "import" : "map", s->calls, s->bare,
               (unsigned long long)s->pages, (unsigned long long)s->runs, s->all / 1000, s->wait / 1000, s->ran / 1000);
        for (unsigned j = 0; j < (s->kind == StepImport ? 9u : 8u); ++j) printf(" %.3f", s->us[j] / 1000);
        printf("\n");
        s->all = 0;
    }
    printf("    steps: %llu to %llu: %u imports and %u maps of WindowServer's main thread, %u without parts; %u calls of WindowServer here, %u in the record of all calls, %u in one of them only; %zu records%s\n",
           (unsigned long long)from, (unsigned long long)to, mine[StepImport], mine[StepMap], bare, here, others, lone, count, lost ? ", MORE PROGRAMS THAN FIT" : "");
}

// After driver_times(), which knows the main thread. Nothing is said by a kernel, or with a boot word, that keeps no such record.
static inline void step_times(uint64_t from, uint64_t to, uint64_t main)
{
    static ImportStep all[ImportStepsKept];
    static GpuCall calls[GpuCallsKept];
    size_t bytes = sizeof all, none = 0;
    mach_timebase_info_data_t base;
    if (sysctlbyname("debug.baldur_import_steps", NULL, &none, NULL, 0) && errno == ENOENT) return;
    mach_timebase_info(&base);
    const int32_t server = lock_server();
    if (!server || !main) { puts("    steps: WindowServer's main thread was not found"); return; }
    uint64_t span[2] = {(from - 200000) * 1000 * base.denom / base.numer, to * 1000 * base.denom / base.numer};
    if (sysctlbyname("debug.baldur_import_steps", all, &bytes, span, sizeof span)) { printf("    steps: not read: %s\n", strerror(errno)); return; }
    const size_t count = bytes / sizeof all[0];
    bytes = sizeof calls;
    if (sysctlbyname("debug.baldur_gpu_calls", calls, &bytes, span, sizeof span)) { printf("    steps: the record of all calls was not read: %s\n", strerror(errno)); return; }
    unsigned others = 0;
    for (size_t i = 0; i < bytes / sizeof calls[0]; ++i) {
        const uint64_t began = driver_ns(calls[i].entered, base);
        others += calls[i].pid == server && (calls[i].method == StepCallImport || calls[i].method == StepCallMap) && began < to * 1000 && began + calls[i].us * 1000ull > from * 1000;
    }
    step_tell(all, count, from, to, server, main, others, step_lone(all, count, calls, bytes / sizeof calls[0], from, to, server, base), base);
}
