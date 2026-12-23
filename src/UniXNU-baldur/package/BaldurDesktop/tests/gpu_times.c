// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of pace/GpuTimes.h and of the walk through the driver's ring (adreno840/GpuCalls.h).
#include <assert.h>
#include <unistd.h>
#include "../pace/GpuTimes.h"

int main(void)
{
    const mach_timebase_info_data_t base = {125, 3};                        // 24 MHz, as on Apple's machines; the tablet's 19.2 MHz is 625/12
#define AT(us) ((uint64_t)(us) * 1000 * 3 / 125)
    const int me = getpid();
    const GpuCall calls[] = {
        {AT(1000), 500, 0, 2, 0, me, 0, 23000}, {AT(2000), 40000, 100, 3, 0, me, 0, 0},   {AT(50000), 1500, 1400, 21, 0, me, 0, 0},
        {AT(52000), 1000, 0, 19, 0, me, 0, 0},  {AT(90000), 20000, 0, 6, 0, 99999, 0, 0}, {AT(300000), 5000, 0, 3, 0, me, 0, 0},
    };
    static GpuTimesRow rows[GpuTimesRows];
    unsigned used = gpu_times_add(calls, 6, 0, 100000000, base, rows);
    assert(used == 4 && rows[0].method == 3 && rows[0].count == 1 && rows[0].us >= 39999 && rows[0].us <= 40001);
    assert(rows[1].pid == 99999 && rows[1].us >= 9999 && rows[1].us <= 10001);          // cut at the end of the span
    assert(rows[2].count == 2 && rows[2].us >= 2499 && rows[2].us <= 2501 && rows[2].lock == 1400);      // both kinds of submit
    assert(rows[3].kib == 23000);
    gpu_times_print("    graphics: ", rows, used, 400);
    used = gpu_times_add(calls, 6, 10000000, 20000000, base, rows);         // inside the long one
    assert(used == 1 && rows[0].us >= 9999 && rows[0].us <= 10001);

    // The walk: newest first, a few out of order, ends after enough old ones.
    uint32_t old = 0, seen = 0, looked = 0;
    for (int back = 0; back < 1000 && old < GpuCallsEnough; ++back, ++looked) {
        const uint64_t ended = 100000 - (uint64_t)back * 10 + (back % 7 == 3 ? 35 : 0);
        const GpuCall c = {.entered = ended - 5};
        seen += gpu_call_within(&c, 99000, 99500, ended, &old);
    }
    assert(seen >= 49 && seen <= 55 && looked < 180);
    assert(!gpu_times("", 0, 1, 1));                                        // no such record on a Mac
    puts("gpu times: all right");
}
