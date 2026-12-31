// SPDX-License-Identifier: BSD-2-Clause-Patent
// LockTimes.h: the memory for the record, the function that XNU tells of each hold (patches/xnu-12377/0136), and the sysctl that reads it. Input: two
// mach_absolute_time values, from and to; E2BIG: the record is too short for that span, so something of it is gone.
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <sys/sysctl.h>

#define _Static_assert static_assert
#include "LockTimes.h"

extern "C" {
extern void (*baldur_connection_lock_told)(const void *client, uint32_t what, bool alone, const void *input, uint32_t bytes, uint64_t asked, uint64_t got, uint64_t left);
int proc_selfpid(void);
thread_t get_firstthread(task_t);                           // with a reference
void bsd_getthreadname(void *uthread, char *buffer);        // 64 bytes at most
void baldur_lock_times_start(void);
void baldur_driver_lock_start(void);                        // DriverLock.cpp
}

namespace {

LockTime *gRing;
uint32_t gCount;
uint64_t gWaitLeast, gHoldLeast;        // in ticks: most calls are told here and not kept

uint64_t microseconds(uint64_t from, uint64_t to)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(to > from ? to - from : 0, &ns);
    return ns / NSEC_PER_USEC;
}

void told(const void *client, uint32_t what, bool alone, const void *input, uint32_t bytes, uint64_t asked, uint64_t got, uint64_t left)
{
    if (got - asked < gWaitLeast && left - got < gHoldLeast) return;
    const uint64_t wait = microseconds(asked, got), held = microseconds(got, left);
    char name[64] = {};
    if (struct uthread *const thread = get_bsdthread_info(current_thread())) bsd_getthreadname(thread, name);
    const thread_t oldest = get_firstthread(current_task());
    const bool first = oldest == current_thread();
    if (oldest) thread_deallocate(oldest);
    // The connection is the caller's until its call returns (IOUserClient.cpp holds a reference).
    const char *const driver = static_cast<const IOUserClient *>(client)->getMetaClass()->getClassName();
    const uint32_t n = __atomic_fetch_add(&gCount, 1, __ATOMIC_RELAXED);
    LockTime &t = gRing[n & (LockTimesKept - 1)];
    __atomic_store_n(&t.seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    t.asked = asked, t.wait_us = uint32_t(wait), t.held_us = uint32_t(held);
    t.client = uint32_t((reinterpret_cast<uint64_t>(client) * 0x9e3779b97f4a7c15ull) >> 32);
    t.pid = proc_selfpid(), t.method = lock_time_method(what, driver && lock_time_gpu(driver), input, bytes), t.alone = alone, t.first = first, t.none = 0, t.tid = thread_tid(current_thread());
    lock_time_name(t.thread, sizeof t.thread, name, sizeof name);
    lock_time_name(t.driver, sizeof t.driver, driver ? driver : "?", 128);
    __atomic_store_n(&t.seq, n + 1, __ATOMIC_RELEASE);
}

int timesSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    uint64_t span[2] = {};
    if (request->newlen != sizeof span) return EINVAL;
    if (const int error = SYSCTL_IN(request, span, sizeof span)) return error;
    const uint32_t count = __atomic_load_n(&gCount, __ATOMIC_ACQUIRE), kept = count < LockTimesKept ? count : LockTimesKept;
    uint32_t old = 0;
    for (uint32_t back = 1; back <= kept && old < LockTimesEnough; ++back) {        // from the newest; they are written as they end, a few out of order
        const LockTime &from = gRing[(count - back) & (LockTimesKept - 1)];
        const uint32_t seq = __atomic_load_n(&from.seq, __ATOMIC_ACQUIRE);
        if (seq != count - back + 1) {                                              // being written just now, so it ended just now; or already written over
            if ((seq && int32_t(seq - (count - back + 1)) > 0) || __atomic_load_n(&gCount, __ATOMIC_ACQUIRE) - (count - back) > LockTimesKept) return E2BIG;
            continue;
        }
        const LockTime t = from;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&from.seq, __ATOMIC_RELAXED) != count - back + 1) return E2BIG;
        uint64_t took = 0;
        nanoseconds_to_absolutetime((uint64_t(t.wait_us) + t.held_us) * NSEC_PER_USEC, &took);
        if (t.asked + took < span[0]) { ++old; continue; }
        old = 0;
        if (t.asked > span[1]) continue;
        if (const int error = SYSCTL_OUT(request, &t, sizeof t)) return error;
    }
    return old < LockTimesEnough && count > LockTimesKept ? E2BIG : 0;
}
struct sysctl_oid gTimesOid;

}  // namespace

// From baldur_gpu_calls_start, with the same word: the two records are read side by side.
void baldur_lock_times_start(void)
{
    if (gRing) return;
    gRing = static_cast<LockTime *>(IOMallocZeroData(sizeof(LockTime) * LockTimesKept));
    if (!gRing) return;
    nanoseconds_to_absolutetime(uint64_t(LockWaitLeast) * NSEC_PER_USEC, &gWaitLeast);
    nanoseconds_to_absolutetime(uint64_t(LockHoldLeast) * NSEC_PER_USEC, &gHoldLeast);
    gTimesOid.oid_parent = &sysctl__debug_children;
    gTimesOid.oid_number = OID_AUTO;
    gTimesOid.oid_kind = int(CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2);      // only in images made for measuring
    gTimesOid.oid_name = "baldur_lock_times";
    gTimesOid.oid_handler = timesSysctl;
    gTimesOid.oid_fmt = "S,LockTime";
    gTimesOid.oid_descr = "waits for the lock of a driver's connection in a span of time (package/adreno840/LockTimes.h)";
    gTimesOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gTimesOid);
    __atomic_store_n(&baldur_connection_lock_told, told, __ATOMIC_RELEASE);
    IOLog("BALDUR LockTimes: waits for a connection's lock are recorded\n");
    baldur_driver_lock_start();
}
