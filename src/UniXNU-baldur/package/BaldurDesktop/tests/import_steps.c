// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of pace/ImportSteps.h: every call of the main thread with its parts, a call without parts, other threads and programs in the sums only.
#include <assert.h>
#include <unistd.h>
#include <sys/sysctl.h>
static int made(const char *name, void *to, size_t *bytes, void *span, size_t length);
#define sysctlbyname made
#include "../pace/ImportSteps.h"

#define AT(us) ((uint64_t)(us) * 12 / 625 * 1000 + (uint64_t)(us) * 12 % 625 * 1000 / 625)      // the tablet's 19.2 MHz
static char text[1 << 16];
static int pipes[2], out;
static void listen_(void) { fflush(stdout); assert(!pipe(pipes)); out = dup(1); dup2(pipes[1], 1); }
static void heard(void)
{
    fflush(stdout), dup2(out, 1);
    memset(text, 0, sizeof text);
    close(pipes[1]);
    size_t had = 0;
    for (ssize_t n; (n = read(pipes[0], text + had, sizeof text - 1 - had)) > 0;) had += (size_t)n;
    close(pipes[0]), close(out);
    fputs(text, stdout);
}
static bool none;
static int32_t server;
static mach_timebase_info_data_t real;
#define TICKS(us) ((uint64_t)(us) * 1000 * real.denom / real.numer)
static int made(const char *name, void *to, size_t *bytes, void *span, size_t length)
{
    if (none) return errno = ENOENT, -1;
    if (!to) return errno = EINVAL, -1;
    assert(length == 16 && ((uint64_t *)span)[0] == TICKS(6800000));
    const ImportStep steps[] = {{{TICKS(7000100), TICKS(7000300), 0, TICKS(7000280), TICKS(7000290)}, {0, TICKS(150)}, 1, server, 2, 0, 0, 0, 0, StepImport, 0, {0}},
                                {{TICKS(7000110), TICKS(7000120), TICKS(7000200), TICKS(7000210), TICKS(7000250), TICKS(7000251)}, {0}, 1, server, 1, 2048, 9, 9, 0, StepPages, 0, {0}}};
    const GpuCall calls[] = {{TICKS(7000100), 201, 0, StepCallImport, 1, server, 0, 0}, {TICKS(7000100), 201, 0, 5, 1, server, 0, 0}, {TICKS(7000100), 201, 0, StepCallMap, 1, server + 1, 0, 0}, {TICKS(6900000), 201, 0, StepCallMap, 1, server, 0, 0}};
    const bool mine = !strcmp(name, "debug.baldur_import_steps");
    assert(mine || !strcmp(name, "debug.baldur_gpu_calls"));
    *bytes = mine ? sizeof steps : sizeof calls;
    memcpy(to, mine ? (const void *)steps : (const void *)calls, *bytes);
    return 0;
}

int main(void)
{
    const mach_timebase_info_data_t base = {625, 12};
    // the thread's own time runs half as fast as the clock, but for the calls that say otherwise
#define RAN(a) (AT(a) / 2)
#define CALL(kind, began, left, wait, books, booked, tid, pid, status) {{AT(began), AT(left), AT(wait), AT(books), AT(booked)}, {RAN(began), RAN(left), 0, RAN(books), RAN(booked)}, tid, pid, 1, 0, 0, 0, status, kind, 0, {0}}
#define PARTS(kind, a, b, c, d, e, f, g, tid, pid, pages, runs, asks, how) {{AT(a), AT(b), AT(c), AT(d), AT(e), AT(f), AT(g)}, {RAN(a), RAN(b), RAN(c), RAN(d), RAN(e), RAN(f), RAN(g)}, tid, pid, 1, pages, runs, asks, 0, kind, how, {0}}
    // newest first; the main thread is 1 of program 999990; nobody has these numbers
    const ImportStep all[] = {
        CALL(StepImport, 6000000, 6000100, 0, 0, 0, 1, 999990, 0),                              // after the span
        CALL(StepImport, 1010000, 1010100, 0, 0, 0, 1, 999990, 0xe00002bc),                     // failed: no parts; those before it are not its own
        CALL(StepMap, 1003000, 1004000, 250, 0, 0, 1, 999990, 0),
        PARTS(StepTables, 1003250, 1003300, 1003325, 1003350, 1003650, 1003900, 1003950, 1, 999990, 2048, 100, 0, 23),
        CALL(StepImport, 1002500, 1003500, 0, 1003100, 1003200, 2, 999990, 0),                  // another thread of it, meanwhile
        PARTS(StepPages, 1002600, 1002700, 1002800, 1002850, 1002900, 1003000, 0, 2, 999990, 16, 1, 1, 0),
        CALL(StepImport, 999000, 1001000, 100, 1000900, 1000950, 1, 999990, 0),                 // begins before the span
        PARTS(StepPages, 999100, 999200, 999700, 999750, 1000700, 1000725, 0, 1, 999990, 2048, 100, 104, 0),
        CALL(StepImport, 1000500, 1000600, 0, 0, 0, 5, 999991, 0),
    };
    listen_(), step_tell(all, sizeof all / sizeof all[0], 1000000, 5000000, 999990, 1, 4, 0, base), heard();
    assert(strstr(text, "    imports, us: -1000.00:100.00/50.00,100.00/50.00,500.00/250.00,50.00/25.00,950.00/475.00,25.00/12.50,175.00/87.50,50.00/25.00,50.00/25.00:2048:100:104:0:100.00:0"
                        " 10000.00:100.00/50.00:0:0:0:0:0.00:e00002bc\n"));
    assert(strstr(text, "    maps, us: 3000.00:250.00/125.00,50.00/25.00,25.00/12.50,25.00/12.50,300.00/150.00,250.00/125.00,50.00/25.00,50.00/25.00:2048:100:0:23:250.00:0\n"));
    assert(strstr(text, "    steps of #999990 import: 3 calls, 1 without parts, 2064 pages in 101 runs; ms: 3.100, waited 0.100, ran 1.550; 0.300 0.200 0.600 0.100 1.000 0.125 0.275 0.150 0.350\n"));
    assert(strstr(text, "    steps of #999990 map: 1 calls, 0 without parts, 2048 pages in 100 runs; ms: 1.000, waited 0.250, ran 0.500; 0.250 0.050 0.025 0.025 0.300 0.250 0.050 0.050\n"));
    assert(strstr(text, "    steps of #999991 import: 1 calls, 1 without parts, 0 pages in 0 runs; ms: 0.100,"));
    assert(strstr(text, "    steps: 1000000 to 5000000: 2 imports and 1 maps of WindowServer's main thread, 1 without parts; 4 calls of WindowServer here, 4 in the record of all calls, 0 in one of them only; 9 records\n"));
    // call by call against the record of all calls: another thread's call overlaps the main thread's; one that is there twice, one that is missing, one of another program, one at the edge
#define TOLD(began, us, method, pid, status) {AT(began), us, 0, method, 0, pid, status, 0}
    GpuCall told[] = {TOLD(1009999, 101, 16, 999990, 0xe00002bc), TOLD(1003000, 1000, 3, 999990, 0), TOLD(1002499, 1001, 16, 999990, 0), TOLD(998999, 2001, 16, 999990, 0), TOLD(1000500, 100, 16, 999991, 0), TOLD(1000500, 100, 5, 999990, 0)};
    const size_t n = sizeof told / sizeof told[0], steps = sizeof all / sizeof all[0];
    assert(step_lone(all, steps, told, n, 1000000, 5000000, 999990, base) == 0);
    assert(step_lone(all, steps, told + 1, n - 1, 1000000, 5000000, 999990, base) == 1);
    told[4] = told[1], assert(step_lone(all, steps, told, n, 1000000, 5000000, 999990, base) == 1);
    told[4] = told[3], assert(step_lone(all, steps, told, n, 1000000, 5000000, 999990, base) == 0);
    told[1].status = 7, assert(step_lone(all, steps, told, n, 1000000, 5000000, 999990, base) == 2);
    // the whole way, as the kernel would hand it out, with this Mac's WindowServer
    mach_timebase_info(&real), server = lock_server();
    assert(server);
    listen_(), step_times(7000000, 11000000, 1), heard();
    assert(strstr(text, "1 imports and 0 maps of WindowServer's main thread, 0 without parts; 1 calls of WindowServer here, 1 in the record of all calls, 0 in one of them only; 2 records\n"));
    listen_(), step_times(7000000, 11000000, 0), heard();
    assert(!strcmp(text, "    steps: WindowServer's main thread was not found\n"));
    none = true;
    listen_(), puts("nothing:"), step_times(7000000, 11000000, 1), heard();
    assert(!strcmp(text, "nothing:\n"));
    puts("import steps: all right");
}
