// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tells macOS how busy the GPU is and for whom, where Activity Monitor and the like look on every Mac: PerformanceStatistics on the accelerator, AppUsage on
// each connection (the names and units as on a MacBook with an Apple GPU, read with ioreg). The driver has every finished job's time already.
// Told a second after the first job and then once a second while there are any; without jobs nothing runs. baldur-gpu-use=0: not told.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>

#include "GpuUse.h"

extern "C" {
void baldur_gpu_use_open(IOService *connection, uint64_t queue);
void baldur_gpu_use_close(IOService *connection);
void baldur_gpu_use_job(uint64_t queue, uint64_t us, uint64_t age);
void baldur_gpu_use_start(IOService *accelerator);
}

namespace {

baldur_use::Books gBooks;                       // under gLock, a leaf: nothing is allocated, released or told with it held
IOLock *gLock;
thread_call_t gCall;
IOService *gAccelerator;                        // stays: there is one
bool gWaiting;                                  // gCall is on its way
uint64_t gTold;                                 // when, mach time

void number(OSDictionary *to, const char *key, uint64_t value)
{
    if (OSNumber *n = OSNumber::withNumber(value, 64)) {
        to->setObject(key, n);
        n->release();
    }
}
uint64_t ago(uint64_t now, uint64_t us)
{
    uint64_t ticks = 0;
    nanoseconds_to_absolutetime(us * 1000, &ticks);
    return now > ticks ? now - ticks : 0;
}
void later()
{
    uint64_t when;
    clock_interval_to_deadline(1000, NSEC_PER_MSEC, &when);
    thread_call_enter_delayed(gCall, when);
}
void tellConnection(IOService *who, uint64_t us, uint64_t last)
{
    OSDictionary *use = OSDictionary::withCapacity(3);
    OSString *api = OSString::withCString("Metal");
    if (use && api) {
        use->setObject("API", api);
        number(use, "accumulatedGPUTime", us * 1000);
        number(use, "lastSubmittedTime", last);
        const OSObject *one[] = {use};
        if (OSArray *all = OSArray::withObjects(one, 1)) {
            who->setProperty("AppUsage", all);
            all->release();
        }
    }
    OSSafeReleaseNULL(api);
    OSSafeReleaseNULL(use);
}
void tell(thread_call_param_t, thread_call_param_t)
{
    const uint64_t now = mach_absolute_time();
    uint64_t ns = 0;
    bool any = false;
    IOLockLock(gLock);
    absolutetime_to_nanoseconds(now - gTold, &ns);
    gTold = now;
    const uint32_t part = gBooks.window(ns / 1000);
    IOLockUnlock(gLock);
    for (uint32_t i = 0; i < baldur_use::kRows; ++i) {
        IOLockLock(gLock);
        baldur_use::Row &row = gBooks.row[i];
        IOService *const who = row.who && row.changed ? static_cast<IOService *>(row.who) : nullptr;
        const uint64_t us = row.us, last = row.last;
        if (who) row.changed = false, who->retain();        // open until close() has been here
        IOLockUnlock(gLock);
        if (!who) continue;
        any = true;
        tellConnection(who, us, last);
        who->release();
    }
    if (OSDictionary *use = OSDictionary::withCapacity(3)) {
        static const char *const keys[] = {"Device Utilization %", "Renderer Utilization %", "Tiler Utilization %"};
        for (const char *key : keys) number(use, key, part);
        gAccelerator->setProperty("PerformanceStatistics", use);
        use->release();
    }
    IOLockLock(gLock);
    gWaiting = any || part || gBooks.jobs;                  // the last one says 0
    if (gWaiting) later();
    IOLockUnlock(gLock);
}

}  // namespace

void baldur_gpu_use_open(IOService *connection, uint64_t queue)
{
    if (!gLock) return;
    IOLockLock(gLock);
    (void)gBooks.open(connection, uint32_t(queue >> 32));
    IOLockUnlock(gLock);
}

void baldur_gpu_use_close(IOService *connection)
{
    if (!gLock) return;
    IOLockLock(gLock);
    (void)gBooks.close(connection);
    IOLockUnlock(gLock);
}

// A finished job: how long it had the GPU, and how long ago it was given. The driver's lock is held.
void baldur_gpu_use_job(uint64_t queue, uint64_t us, uint64_t age)
{
    if (!gLock) return;
    const uint64_t now = mach_absolute_time();
    IOLockLock(gLock);
    gBooks.job(uint32_t(queue >> 32), us, ago(now, age));
    if (!gWaiting) gWaiting = true, gTold = ago(now, us), later();
    IOLockUnlock(gLock);
}

void baldur_gpu_use_start(IOService *accelerator)
{
    uint32_t on = 1;
    (void)PE_parse_boot_argn("baldur-gpu-use", &on, sizeof on);
    if (!on || gLock) return;
    IOLock *const lock = IOLockAlloc();
    gCall = thread_call_allocate_with_priority(tell, nullptr, THREAD_CALL_PRIORITY_KERNEL);
    if (lock && gCall) {
        accelerator->retain();
        gAccelerator = accelerator;
        gLock = lock;
        return;
    }
    if (lock) IOLockFree(lock);
    if (gCall) thread_call_free(gCall);
}
