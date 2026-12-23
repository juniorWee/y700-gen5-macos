// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which threads of one process use the processor: baldur-threads [seconds] [pid]   (4 s, pid 0: the kernel; the kernel needs root)
// top and spindump show the kernel as one line, or nothing at all here; the names and times are kept for every thread.
#include <libproc.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <unistd.h>

enum { kMost = 4096 };
struct one { uint64_t handle, time; int priority; char name[64]; };

static int look(int pid, struct one *t)
{
    static uint64_t handles[kMost];
    const int bytes = proc_pidinfo(pid, PROC_PIDLISTTHREADS, 0, handles, sizeof handles);
    int n = 0;
    for (int i = 0; i < bytes / (int)sizeof *handles; ++i) {
        struct proc_threadinfo info;
        if (proc_pidinfo(pid, PROC_PIDTHREADINFO, handles[i], &info, sizeof info) != sizeof info) continue;
        t[n].handle = handles[i], t[n].time = info.pth_user_time + info.pth_system_time, t[n].priority = info.pth_curpri;
        snprintf(t[n].name, sizeof t[n].name, "%.63s", info.pth_name);
        ++n;
    }
    return n;
}
static int byTime(const void *a, const void *b)
{
    const uint64_t x = ((const struct one *)a)->time, y = ((const struct one *)b)->time;
    return x < y ? 1 : x > y ? -1 : 0;
}

int main(int argc, char **argv)
{
    static struct one before[kMost], after[kMost];
    const double seconds = argc > 1 ? atof(argv[1]) : 4;
    const int pid = argc > 2 ? atoi(argv[2]) : 0;
    const int n = look(pid, before);
    if (!n) { fprintf(stderr, "no threads of %d to be seen\n", pid); return 1; }
    const uint64_t began = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    usleep((useconds_t)(seconds * 1e6));
    const int m = look(pid, after);
    const double span = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - began);
    static struct one whole[kMost];
    memcpy(whole, after, sizeof whole);
    uint64_t sum = 0;
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < n; ++j)
            if (before[j].handle == after[i].handle) { after[i].time -= before[j].time < after[i].time ? before[j].time : after[i].time; break; }
        sum += after[i].time;
    }
    qsort(after, (size_t)m, sizeof *after, byTime);
    qsort(whole, (size_t)m, sizeof *whole, byTime);
    printf("process %d, %d threads, %.1f s: %.1f %% of a core\n", pid, m, span / 1e9, (double)sum * 100 / span);
    for (int i = 0; i < m && i < 40 && after[i].time; ++i)
        printf("%6.2f %%  priority %3d  %s\n", (double)after[i].time * 100 / span, after[i].priority, *after[i].name ? after[i].name : "(no name)");
    printf("since the start:\n");
    for (int i = 0; i < m && i < 25 && whole[i].time; ++i)
        printf("%8.2f s  priority %3d  %s\n", (double)whole[i].time / 1e9, whole[i].priority, *whole[i].name ? whole[i].name : "(no name)");
    return 0;
}
