// SPDX-License-Identifier: BSD-2-Clause-Patent
// What some processes do in every 10 ms, and who else works in every 100: baldur-watch SECONDS NAME...   (root, for other people's processes)
// It only reads the kernel's counters every 2 ms, so nobody is stopped for it as by sample, and it says when, which sample does not. Which function it was it
// cannot say: that is for spindump. Told at the end, so that nothing is written while something is measured. Lab: baldur-lab=690.
#include <libproc.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <time.h>
#include <unistd.h>

#ifndef PROC_PIDLISTTHREADIDS
#define PROC_PIDLISTTHREADIDS 28            // bsd/sys/proc_info_private.h: the threads' numbers, 64 bits each
#endif

enum { kLook = 2000, kRow = 10000, kOthers = 100000, kWatched = 16, kPids = 4096, kTop = 6, kSeconds = 30, kThreads = 512, kStale = 20000 };     // between two looks: more, and nothing is said about the time between them
struct Row { uint32_t main, all, ready, looks, faults, reads, messages, switches; };      // main, all: microseconds of processor; ready: looks in which the main thread had one or waited for one
struct Watched { int pid; char name[40]; uint64_t thread, main, all, at; int32_t faults, reads, messages, switches; bool known; struct Row *row; };
struct Used { int pid; uint64_t time; };
struct Top { int pid; uint32_t used; char name[40]; };

static uint64_t gStart;
static mach_timebase_info_data_t gBase;
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000; }
static uint64_t micro(uint64_t ticks) { return ticks * gBase.numer / gBase.denom / 1000; }     // a process's times are in ticks of the clock, a thread's in nanoseconds
static void nameOf(int pid, char *name, size_t size)
{
    char path[PROC_PIDPATHINFO_MAXSIZE];
    const char *last = proc_pidpath(pid, path, sizeof path) > 0 ? strrchr(path, '/') : NULL;
    if (last) snprintf(name, size, "%s", last + 1);
    else if (proc_name(pid, name, (uint32_t)size) <= 0) snprintf(name, size, "%s", pid ? "?" : "kernel_task");
}
static struct Watched gWatched[kWatched];
static atomic_uint gCount;
static char **gNames;
static int gNamed;
static unsigned gRows, gBlocks;
static struct Top (*gTop)[kTop];
static uint32_t *gSum, *gCost;

static void find(void)                                      // processes that came since are taken in, too
{
    struct Watched *const w = gWatched;
    static int pids[kPids];
    const int all = proc_listpids(PROC_ALL_PIDS, 0, pids, sizeof pids) / (int)sizeof *pids;
    for (int i = 0; i < all; ++i) {
        const unsigned n = atomic_load(&gCount);
        char name[40];
        bool there = pids[i] <= 0;
        if (n == kWatched) return;
        for (unsigned j = 0; j < n; ++j) there |= w[j].pid == pids[i];
        if (there) continue;
        nameOf(pids[i], name, sizeof name);
        for (int j = 0; j < gNamed; ++j)
            if (!strcmp(name, gNames[j])) {
                struct Row *const row = calloc(gRows, sizeof *row);
                if (!row) return;
                w[n] = (struct Watched){.pid = pids[i], .row = row};
                snprintf(w[n].name, sizeof w->name, "%s", name);
                atomic_store(&gCount, n + 1);               // the other thread sees it whole
                break;
            }
    }
}
static void share(struct Watched *w, uint64_t from, uint64_t to, uint32_t main, uint32_t all)      // what was used from one look to the next, over the rows it lies in
{
    for (uint64_t at = from; at < to;) {
        const uint64_t row = at / kRow, end = (row + 1) * kRow < to ? (row + 1) * kRow : to;
        if (row >= gRows) return;
        w->row[row].main += (uint32_t)(main * (end - from) / (to - from) - main * (at - from) / (to - from));
        w->row[row].all += (uint32_t)(all * (end - from) / (to - from) - all * (at - from) / (to - from));
        at = end;
    }
}
static void look(struct Watched *w)
{
    struct proc_taskinfo t;
    struct proc_threadinfo m;
    if (!w->thread) {                                       // the main thread is the oldest: the lowest number
        uint64_t id[kThreads];
        const int n = proc_pidinfo(w->pid, PROC_PIDLISTTHREADIDS, 0, id, sizeof id) / (int)sizeof *id;
        for (int i = 0; i < n; ++i) if (!w->thread || id[i] < w->thread) w->thread = id[i];
    }
    const uint64_t at = now() - gStart;
    if (at / kRow >= gRows || proc_pidinfo(w->pid, PROC_PIDTASKINFO, 0, &t, sizeof t) != sizeof t || !w->thread || proc_pidinfo(w->pid, PROC_PIDTHREADID64INFO, w->thread, &m, sizeof m) != sizeof m) return;
    const uint64_t all = micro(t.pti_total_user + t.pti_total_system), main = (m.pth_user_time + m.pth_system_time) / 1000;
    const int32_t messages = t.pti_messages_sent + t.pti_messages_received;
    struct Row *const row = &w->row[at / kRow];
    if (w->known && at > w->at && at - w->at <= kStale) {
        share(w, w->at, at, (uint32_t)(main > w->main ? main - w->main : 0), (uint32_t)(all > w->all ? all - w->all : 0));
        ++row->looks, row->ready += m.pth_run_state == 1;   // TH_STATE_RUNNING: on a processor or waiting for one
        row->faults += (uint32_t)(t.pti_faults - w->faults), row->reads += (uint32_t)(t.pti_pageins - w->reads);
        row->messages += (uint32_t)(messages - w->messages), row->switches += (uint32_t)(t.pti_csw - w->switches);
    }
    w->at = at, w->main = main, w->all = all, w->faults = t.pti_faults, w->reads = t.pti_pageins, w->messages = messages, w->switches = t.pti_csw, w->known = true;
}
static unsigned everybody(struct Used *u)
{
    static int pids[kPids];
    const int all = proc_listpids(PROC_ALL_PIDS, 0, pids, sizeof pids) / (int)sizeof *pids;
    unsigned n = 0;
    for (int i = 0; i < all; ++i) {
        struct proc_taskinfo t;
        if (pids[i] >= 0 && proc_pidinfo(pids[i], PROC_PIDTASKINFO, 0, &t, sizeof t) == sizeof t) u[n++] = (struct Used){pids[i], micro(t.pti_total_user + t.pti_total_system)};
    }
    return n;
}
static uint32_t most(const struct Used *before, unsigned n, const struct Used *after, unsigned m, struct Top *top)  // the sum; top: the largest
{
    uint64_t sum = 0;
    for (unsigned i = 0; i < m; ++i) {
        uint64_t used = after[i].time;
        for (unsigned j = 0; j < n; ++j) if (before[j].pid == after[i].pid) { used = used > before[j].time ? used - before[j].time : 0; break; }
        sum += used;
        for (unsigned k = 0; k < kTop; ++k)
            if (used > top[k].used) {
                memmove(top + k + 1, top + k, (kTop - 1 - k) * sizeof *top);
                top[k] = (struct Top){.pid = after[i].pid, .used = (uint32_t)used};
                break;
            }
    }
    for (unsigned k = 0; k < kTop && top[k].used; ++k) nameOf(top[k].pid, top[k].name, sizeof top->name);     // now: it may end
    return (uint32_t)sum;
}

static void *census(void *none)                             // beside the looks, so that they do not wait for it
{
    static struct Used used[2][kPids];
    unsigned count[2] = {everybody(used[0]), 0}, turn = 0;
    for (unsigned b = 0; b < gBlocks; ++b) {
        const uint64_t end = (uint64_t)(b + 1) * kOthers, at = now() - gStart;
        if (at < end) usleep((useconds_t)(end - at));
        const uint64_t began = now();
        count[!turn] = everybody(used[!turn]);
        gSum[b] = most(used[turn], count[turn], used[!turn], count[!turn], gTop[b]);
        turn = !turn;
        if (b % 5 == 4) find();
        gCost[b] = (uint32_t)(now() - began);
    }
    return none;
}

int main(int argc, char **argv)
{
    const int seconds = argc > 2 ? atoi(argv[1]) : 0;
    if (seconds < 1 || seconds > kSeconds) return fprintf(stderr, "usage: baldur-watch SECONDS(1 to %d) NAME...\n", kSeconds), 2;
    unsigned late = 0, longest = 0;
    pthread_t other;
    gNames = argv + 2, gNamed = argc - 2, gRows = (unsigned)seconds * 1000000 / kRow, gBlocks = (unsigned)seconds * 1000000 / kOthers;
    gTop = calloc(gBlocks, sizeof *gTop), gSum = calloc(gBlocks, sizeof *gSum), gCost = calloc(gBlocks, sizeof *gCost);
    if (!gTop || !gSum || !gCost) return 1;
    (void)mach_timebase_info(&gBase);
    find();
    gStart = now();
    if (pthread_create(&other, NULL, census, NULL)) return 1;
    for (uint64_t at = 0, before = 0; (at = now() - gStart) < (uint64_t)seconds * 1000000; before = at) {
        if (at - before > longest) longest = (unsigned)(at - before);
        for (unsigned i = 0, n = atomic_load(&gCount); i < n; ++i) look(&gWatched[i]);
        const uint64_t next = at / kLook * kLook + kLook, then = now() - gStart;
        if (then < next) usleep((useconds_t)(next - then));
        else ++late;
    }
    pthread_join(other, NULL);
    printf("watch: from %llu us of the kernel's clock, %d s, a look every %d us (%u came late, the longest wait %u us), rows of %d us\n", (unsigned long long)gStart, seconds, kLook,
           late, longest, kRow);
    puts("p: at us, pid: main thread: us of processor, had or wanted one in n of m looks | the process: us, faults, pages read, messages, switches. No row: nothing is known");
    for (unsigned i = 0; i < atomic_load(&gCount); ++i) {
        printf("process %d %s\n", gWatched[i].pid, gWatched[i].name);
        for (unsigned r = 0; r < gRows; ++r) {
            const struct Row *const x = &gWatched[i].row[r];
            if (x->looks) printf("p %u %d: %u %u/%u | %u %u %u %u %u\n", r * kRow, gWatched[i].pid, x->main, x->ready, x->looks, x->all, x->faults, x->reads, x->messages, x->switches);
        }
    }
    puts("o: at us: all processes together in percent of one core: the largest; what looking at them all took, us");
    for (unsigned b = 0; b < gBlocks; ++b) {
        printf("o %u: %u:", b * kOthers, gSum[b] / (kOthers / 100));
        for (unsigned k = 0; k < kTop && gTop[b][k].used >= kOthers / 50; ++k) printf("%s %s %u", k ? "," : "", gTop[b][k].name, gTop[b][k].used / (kOthers / 100));
        printf("; %u\n", gCost[b]);
    }
    return 0;
}
