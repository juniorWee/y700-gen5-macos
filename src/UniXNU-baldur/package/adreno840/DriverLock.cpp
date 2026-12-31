// SPDX-License-Identifier: BSD-2-Clause-Patent
// DriverLock.h: the memory for the record, the function that DriverLock.inc tells of each stretch, and the sysctl that reads it. Input: two mach_absolute_time
// values, from and to; E2BIG: the record is too short for that span, so something of it is gone.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <sys/sysctl.h>

#define _Static_assert static_assert
#include "DriverLock.h"

extern "C" {
uint32_t baldur_driver_lock_on;
int proc_selfpid(void);
thread_t get_firstthread(task_t);                           // with a reference; takes the task's lock
boolean_t ml_at_interrupt_context(void);
boolean_t ml_get_interrupts_enabled(void);
int get_preemption_level(void);
void baldur_driver_lock_told(uint32_t method, uint32_t how, uint64_t slept, uint64_t asked, uint64_t got, uint64_t left);
void baldur_driver_lock_start(void);
}

namespace {

DriverLock *gRing;
uint32_t gCount;
uint64_t gWaitLeast, gHoldLeast;        // in ticks

int driverSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    uint64_t span[2] = {};
    if (request->newlen != sizeof span) return EINVAL;
    if (const int error = SYSCTL_IN(request, span, sizeof span)) return error;
    const uint32_t count = __atomic_load_n(&gCount, __ATOMIC_ACQUIRE), kept = count < DriverLocksKept ? count : DriverLocksKept;
    uint32_t old = 0;
    for (uint32_t back = 1; back <= kept && old < DriverLocksEnough; ++back) {      // from the newest; a few are out of order
        const uint32_t due = count - back + 1;
        const DriverLock &from = gRing[(due - 1) & (DriverLocksKept - 1)];
        uint32_t seq = __atomic_load_n(&from.seq, __ATOMIC_ACQUIRE);
        for (unsigned waited = 0; seq != due; ++waited) {                           // being written just now, or already written over
            if ((seq && int32_t(seq - due) > 0) || __atomic_load_n(&gCount, __ATOMIC_ACQUIRE) - (due - 1) > DriverLocksKept) return E2BIG;
            if (waited == 100) return EBUSY;                                        // its writer does not get on: no whole record
            IOSleep(1);
            seq = __atomic_load_n(&from.seq, __ATOMIC_ACQUIRE);
        }
        DriverLock t = {};
        driver_lock_copy(&t, &from);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&from.seq, __ATOMIC_RELAXED) != due) return E2BIG;
        t.seq = due;
        if (!driver_lock_within(&t, span[0], span[1], &old)) continue;
        if (const int error = SYSCTL_OUT(request, &t, sizeof t)) return error;
    }
    return old < DriverLocksEnough && count > DriverLocksKept ? E2BIG : 0;
}
struct sysctl_oid gDriverOid;

}  // namespace

void baldur_driver_lock_told(uint32_t method, uint32_t how, uint64_t slept, uint64_t asked, uint64_t got, uint64_t left)
{
    // Some of the driver's tries for the lock come from the interrupt: the thread is then only the one that was interrupted.
    const bool interrupt = ml_at_interrupt_context();
    uint8_t first = !interrupt && proc_selfpid() > 0 ? 2 : 0;                       // the kernel's own threads: nobody's main one
    if (first && !(how & LockInside) && ml_get_interrupts_enabled() && get_preemption_level() == 0) {
        const thread_t oldest = get_firstthread(current_task());
        first = oldest == current_thread();
        if (oldest) thread_deallocate(oldest);
    }
    if (!first && got - asked < gWaitLeast && left - got < gHoldLeast) return;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(slept, &ns);
    const DriverLock made = {asked, got, left, interrupt ? 0 : thread_tid(current_thread()), interrupt ? 0 : proc_selfpid(), 0, uint8_t(method < 255 ? method : 255), first, uint8_t(how), 0,
                             uint32_t(ns / NSEC_PER_USEC)};
    const uint32_t n = __atomic_fetch_add(&gCount, 1, __ATOMIC_RELAXED);
    DriverLock &t = gRing[n & (DriverLocksKept - 1)];
    __atomic_store_n(&t.seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    driver_lock_copy(&t, &made);
    __atomic_store_n(&t.seq, n + 1, __ATOMIC_RELEASE);
}

// From baldur_lock_times_start, with the same word: the records are read side by side.
void baldur_driver_lock_start(void)
{
    if (gRing) return;
    gRing = static_cast<DriverLock *>(IOMallocZeroData(sizeof(DriverLock) * DriverLocksKept));
    if (!gRing) return;
    nanoseconds_to_absolutetime(uint64_t(DriverWaitLeast) * NSEC_PER_USEC, &gWaitLeast);
    nanoseconds_to_absolutetime(uint64_t(DriverHoldLeast) * NSEC_PER_USEC, &gHoldLeast);
    gDriverOid.oid_parent = &sysctl__debug_children;
    gDriverOid.oid_number = OID_AUTO;
    gDriverOid.oid_kind = int(CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2);     // only in images made for measuring
    gDriverOid.oid_name = "baldur_driver_lock";
    gDriverOid.oid_handler = driverSysctl;
    gDriverOid.oid_fmt = "S,DriverLock";
    gDriverOid.oid_descr = "waits for the graphics driver's own lock in a span of time (package/adreno840/DriverLock.h)";
    gDriverOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gDriverOid);
    __atomic_store_n(&baldur_driver_lock_on, 1, __ATOMIC_RELEASE);
    IOLog("BALDUR DriverLock: every stretch of the driver's lock is recorded\n");
}
