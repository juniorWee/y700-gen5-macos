// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of pace/LockTimes.h and adreno840/LockTimes.h: who waited, who held the lock meanwhile, and what is told of it.
#include <assert.h>
#include <unistd.h>
#include "../pace/LockTimes.h"

int main(void)
{
    const mach_timebase_info_data_t base = {625, 12};                       // the tablet's 19.2 MHz
#define AT(us) ((uint64_t)(us) * 1000 * 12 / 625)
    // newest first, as the kernel hands them out
    static const LockTime all[] = {
        {AT(1050000), 100, 0, 7, 1, 10, 6, 0, 0, 0, 5, "x", "AGXDeviceUserClient"},                 // too short for a line
        {AT(1040000), 2000, 0, 9, 1, 10, 3, 1, 0, 0, 6, "a|b;c<d", "IOSurfaceRootUserClient"},      // another connection: nobody seen
        {AT(1030000), 9000, 0, 7, 1, 11, LockMap, 1, 1, 0, 1, "", "AGXDeviceUserClient"},           // another program
        {AT(1005000), 9000, 300, 7, 1, 10, LockMap, 1, 1, 0, 1, "", "AGXDeviceUserClient"},         // waits 1005 to 1014 ms
        {AT(1007000), 100, 1900, 7, 1, 10, 5, 0, 0, 0, 5, "", "AGXDeviceUserClient"},               // holds 1007.1 to 1009, inside the next one's time
        {AT(1000000), 0, 13000, 7, 1, 10, 6, 0, 0, 0, 4, "V2.rt-completion", "AGXDeviceUserClient"},        // holds until 1013
        {AT(1004000), 0, 20000, 8, 1, 10, 6, 0, 0, 0, 4, "V2.rt-completion", "AGXDeviceUserClient"},        // another connection
    };
    const size_t count = sizeof all / sizeof all[0];
    const LockHeld held = lock_holders(all, count, 3, base, 0, 2000000);
    const LockHolder *const holders = held.holders;
    assert(held.kinds == 2 && !held.full);
    assert(holders[0].who == &all[5] && holders[0].us >= 7999 && holders[0].us <= 8001 && holders[1].who == &all[4] && holders[1].us >= 1899 && holders[1].us <= 1901);
    assert(held.covered >= 7999 && held.covered <= 8001 && held.fence == held.covered);     // two at once count once
    const LockHeld part = lock_holders(all, count, 3, base, 1006000, 1010000);          // only what lies in the span
    assert(part.us == 4000 && part.fence >= 3999 && part.fence <= 4001 && part.covered == part.fence);
    static LockTime many[80];                                               // two fences one after the other, both seen last, behind 70 others
    for (unsigned i = 0; i < 80; ++i) many[i] = (LockTime){AT(1000000), 0, 200, 7, 1, 10, 5, 0, 0, 0, 100 + i, "", "AGXDeviceUserClient"};
    many[0] = (LockTime){AT(1000000), 10000, 1, 7, 1, 10, LockMap, 1, 1, 0, 1, "", "AGXDeviceUserClient"};
    many[78] = (LockTime){AT(1000000), 0, 4000, 7, 1, 10, 6, 0, 0, 0, 4, "", "AGXDeviceUserClient"};
    many[79] = (LockTime){AT(1004000), 0, 4000, 7, 1, 10, 6, 0, 0, 0, 5, "", "AGXDeviceUserClient"};
    const LockHeld crowd = lock_holders(many, 80, 0, base, 0, 2000000);
    assert(crowd.full && crowd.fence >= 7998 && crowd.fence <= 8001 && crowd.covered == crowd.fence);
    char text[4096] = "";
    fflush(stdout);
    int pipes[2];
    assert(!pipe(pipes));
    const int out = dup(1);
    dup2(pipes[1], 1);
    const unsigned waits = lock_waits_print(all, count, 1000000, 1200000, 10, base), none = lock_waits_print(all, count, 1100000, 1200000, 10, base);
    fflush(stdout);
    // WindowServer belongs to another user here as on the tablet: it has to be found all the same, and its records with it. Where none runs, that has to be said.
    LockTime hers[2] = {all[3], all[5]};
    const int32_t server = hers[0].pid = hers[1].pid = lock_server();
    lock_tell(hers, 2, 1000000, 1200000, base);
    fflush(stdout);
    dup2(out, 1);
    assert(read(pipes[0], text, sizeof text - 1) > 0);
    fputs(text, stdout);
    assert(waits == 2 && !none);
    assert(strstr(text, "locks, us: 1000000 to 1200000: 2 waits of WindowServer from 500 us on, 2 shorter ones (from 50) of 200 us together; 7 records\n"));
    assert(strstr(text, "    lock 5000+9000 main|AGXDeviceUserClient|map into|alone < V2.rt-completion#4|AGXDeviceUserClient|wait|shared ") || strstr(text, "    lock 4999+9000 main|"));
    assert(strstr(text, "us|shared") == NULL && strstr(text, "; #5|AGXDeviceUserClient|submit|shared "));
    assert(strstr(text, "+2000 a_b_c_d#6|IOSurfaceRootUserClient|method 3|alone < fence 0, nobody seen 2000\n"));

    FILE *const other = popen("/usr/bin/pgrep -x WindowServer", "r");       // the same by another way
    int theirs = 0;
    assert(other && (fscanf(other, "%d", &theirs) == 1 || !theirs));
    (void)pclose(other);
    assert(server == theirs);
    if (server) assert(strstr(text, "locks: 1 records of the main thread alone on the graphics driver\n") && strstr(text, ": 1 waits of WindowServer from 500 us on, 0 shorter"));
    else assert(strstr(text, "locks: WindowServer was not found\n"));

    uint32_t tunnel[2] = {0x4e544e4c, 6};
    assert(lock_time_method(3, true, tunnel, 8) == 6 && lock_time_method(3, false, tunnel, 8) == 3 && lock_time_method(3, true, tunnel, 4) == 3 && lock_time_method(3, true, NULL, 8) == 3 && lock_time_method(70000, true, NULL, 0) == 200);
    assert(lock_time_method(0x80000001, true, NULL, 0) == LockMap && lock_time_method(0x80000002, true, NULL, 0) == LockUnmap && lock_time_method(0x80000003, true, NULL, 0) == LockShared);
    char name[32];
    lock_time_name(name, sizeof name, "org.blu-sharky.NativeAdrenoMetalV2.rt-completion", 64);
    assert(!strcmp(name, "tiveAdrenoMetalV2.rt-completion"));
    lock_time_name(name, sizeof name, "", 64);
    assert(!*name);
    assert(!lock_times(0, 1));                                              // no such record on a Mac
    puts("lock times: all right");
}
