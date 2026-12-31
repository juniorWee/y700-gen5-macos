// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of pace/DriverLock.h: what the main thread stood behind, in which moments, and what nobody accounts for.
#include <assert.h>
#include <unistd.h>
#include <sys/sysctl.h>
static int made(const char *name, void *to, size_t *bytes, void *span, size_t length);
#define sysctlbyname made
#include "../pace/DriverLock.h"

static char text[1 << 16];
static void caught(DriverLock *all, size_t count, int32_t server, mach_timebase_info_data_t base)
{
    int pipes[2];
    fflush(stdout);
    assert(!pipe(pipes));
    const int out = dup(1);
    dup2(pipes[1], 1);
    driver_tell(all, count, 1000000, 5000000, server, base);
    const LockTime calls[] = {{0, 0, 300, 1, 1, 999990, 16, 0, 1, 0, 1, "", "AGXDeviceUserClient"}, {0, 0, 300, 1, 1, 999990, 16, 0, 0, 0, 2, "", "AGXDeviceUserClient"},
                              {(uint64_t)1000200 * 1000 * 12 / 625, 40, 350, 1, 1, 999990, 16, 0, 1, 0, 1, "", "AGXDeviceUserClient"}};
    driver_calls_tell(calls, 3, 1000000, 5000000, server, base);
    fflush(stdout);
    dup2(out, 1);
    memset(text, 0, sizeof text);
    assert(read(pipes[0], text, sizeof text - 1) > 0);
    close(pipes[0]), close(pipes[1]), close(out);
    fputs(text, stdout);
}

// The whole way with a made-up record of this Mac's WindowServer, as the kernel would hand it out; its times are given in this Mac's ticks. "none": such a kernel has no record.
static bool none;
static int made(const char *name, void *to, size_t *bytes, void *span, size_t length)
{
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const int32_t server = lock_server();
    if (none) return errno = ENOENT, -1;
    if (!to) return errno = EINVAL, -1;
    assert(length == 16 && ((uint64_t *)span)[0] == 7000000ull * 1000 * base.denom / base.numer);
#define TICKS(us) ((uint64_t)(us) * 1000 * base.denom / base.numer)
    const DriverLock locks[] = {{TICKS(7100000), TICKS(7103000), TICKS(7103100), 1, server, 3, DriverFree - 2, 1, 0, 0, 0}, {TICKS(7099000), TICKS(7099000), TICKS(7102900), 2, server, 2, DriverFree, 0, 0, 0, 0}};
    const LockTime calls[] = {{TICKS(7100000), 0, 3200, 1, 1, server, 2, 0, 1, 0, 1, "", "AGXDeviceUserClient"}};
    const bool driver = !strcmp(name, "debug.baldur_driver_lock");
    assert(driver || !strcmp(name, "debug.baldur_lock_times"));
    *bytes = driver ? sizeof locks : sizeof calls;
    memcpy(to, driver ? (const void *)locks : (const void *)calls, *bytes);
    return 0;
}

int main(void)
{
    const mach_timebase_info_data_t base = {625, 12};                       // the tablet's 19.2 MHz
#define AT(us) ((uint64_t)(us) * 1000 * 12 / 625)
#define HOLD(asked, got, left, tid, pid, method, first, how) {AT(asked), AT(got), AT(left), tid, pid, 1, method, first, how, 0, 0}
    // newest first, as the kernel hands them out; the main thread is 1 of program 999990; nobody has these numbers
    DriverLock all[] = {
        HOLD(1005000, 1006000, 1006100, 1, 999990, 16, 1, 0),                   // stands 1 ms: free 5000-5400 (began before), nobody 400-500, submit 500-800, nobody 800-1000
        HOLD(1005100, 1005500, 1005800, 9, 999991, 5, 1, 0),
        HOLD(1002000, 1002000, 1005400, 2, 999990, 4, 0, 0),
        {AT(1001700), AT(1001900), AT(1001950), 1, 999990, 1, 4, 2, LockSlept, 0, 300},        // slept from 1400 on, woken at 1700: that is its stand
        HOLD(1001300, 1001300, 1001400, 1, 999990, 4, 2, LockInside),           // not looked at, but known by its number
        HOLD(999000, 1000500, 1000600, 1, 999990, 3, 1, 0),                     // begins before the span
        HOLD(900000, 900000, 1000500, 0, 0, 0, 2, 0),                       // the driver by itself
    };
    caught(all, sizeof all / sizeof all[0], 999990, base);
    assert(strstr(text, "    stand -1000.000+1500.000 map; free; nobody\n"));
    assert(strstr(text, "    stand 5000.000+1000.000 import; free 5000.000+400.000; nobody 5400.000+100.000 5800.000+200.000\n"));
    assert(strstr(text, "    stand 1700.000+200.000 free; free; nobody 1700.000+200.000\n"));
    assert(strstr(text, "held while the main thread stood, ms: kernel by itself 0.50, #999990 free 0.40, #999991 submit 0.30, others 0.00, nobody seen 0.50\n"));
    assert(strstr(text, "    driver lock, us: 1000000 to 5000000: 3 stands of WindowServer's main thread, 4 parts; 4 records of it, 1 sleeps of 0.30 ms, 0 unsure; 7 records in all, 0 at the same time\n"));
    assert(strstr(text, "    main thread's calls, us: 240+350:import\n"));
    assert(strstr(text, "    holders, us, 3 parts: -1000.000+1500.000:0:0:0 5000.000+400.000:999990:2:4 5500.000+300.000:999991:9:5\n"));
    all[6].got = all[5].got;                                                // in order of time now; two holders at once: broken
    caught(all, 7, 999990, base);
    assert(strstr(text, ", 1 at the same time\n"));
    caught(all, 7, 999992, base);                                               // never seen
    assert(strstr(text, ": 0 stands of WindowServer's main thread, 0 parts; 0 records of it"));
    driver_times(7000000, 11000000);                                        // tools/read_free.py of the lab reads these lines
    none = true;
    driver_times(7000000, 11000000);                                        // a kernel without the record: nothing is said
    puts("driver lock times: all right");
}
