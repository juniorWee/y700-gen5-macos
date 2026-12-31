// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of DriverLock.inc: every stretch of the lock is told once, after it is left, with the call it belongs to; other locks are not; and the real lock sees the same calls
// in the same order whether the record is on or off.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#define __improbable(x) (x)
struct IOLock {int id; bool held;};
typedef uint32_t UInt32;
typedef uint64_t AbsoluteTime;
static uint64_t clockNow = 1000;
static uint64_t mach_absolute_time() { return clockNow; }
static std::string trace;
static unsigned waitFor;                    // how long the next take has to wait
static bool busy;
enum {THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1};
static void retired();                      // what another thread does while one sleeps
static void IOLockLock(IOLock *l) { assert(!l->held); clockNow += waitFor, waitFor = 0, l->held = true, trace += "L" + std::to_string(l->id); }
static bool IOLockTryLock(IOLock *l) { trace += "T" + std::to_string(l->id); if (busy) return false; assert(!l->held); return l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false, trace += "U" + std::to_string(l->id); }
static int IOLockSleep(IOLock *l, void *, UInt32) { assert(l->held); retired(), clockNow += 700; trace += "S" + std::to_string(l->id); return THREAD_AWAKENED; }
static int IOLockSleepDeadline(IOLock *l, void *, AbsoluteTime until, UInt32) { assert(l->held); clockNow = until; trace += "D" + std::to_string(l->id); return THREAD_TIMED_OUT; }
static void IOLockWakeup(IOLock *l, void *, bool) { trace += "W" + std::to_string(l->id); }
static struct {IOLock *lock, *wake_lock; bool retire_in_flight;} g;
static IOLock ours = {1, false}, other = {2, false};
#include "../DriverLock.h"
#include "../DriverLock.inc"
static unsigned wakes = 2;
static void retired() { for (unsigned i = 0; i < wakes; ++i) clockNow += 100, IOLockWakeup(g.lock, &g.retire_in_flight, false); }
struct Told {uint32_t method, how; uint64_t slept, asked, got, left;};
static std::vector<Told> told;
uint32_t baldur_driver_lock_on;
void baldur_driver_lock_told(uint32_t method, uint32_t how, uint64_t slept, uint64_t asked, uint64_t got, uint64_t left)
{
    assert(ours.held == ((how & LockInside) != 0));             // after the lock is left, but for a sleep
    told.push_back({method, how & (LockSlept | LockUnsure), slept, asked, got, left});
}
// As NativeAdrenoPublish.cpp has them after the build's changes.
enum {LockWaited, LockHeld, LockSince, LockMethod, LockClockWords};
static void lockTimed(uint64_t *clock)
{
    if (!clock) { IOLockLock(g.lock); return; }
    const uint64_t asked = baldurLockAsk();
    if (!IOLockTryLock(g.lock)) clockNow += 50, IOLockLock(g.lock), baldurLockAsked(asked);
    clock[LockSince] = mach_absolute_time();
    baldurLockMethod(clock[LockMethod]);
}
static void work()
{
    uint64_t free[LockClockWords] = {0, 0, 0, 4}, import[LockClockWords] = {0, 0, 0, 15};
    lockTimed(free), clockNow += 40;
    assert(IOLockSleep(g.lock, &g.retire_in_flight, 0) == THREAD_AWAKENED);
    clockNow += 60, IOLockUnlock(g.lock);
    clockNow += 1000, busy = true, waitFor = 300;
    lockTimed(import);
    busy = false, clockNow += 20;
    IOLockLock(g.wake_lock), clockNow += 5, IOLockUnlock(g.wake_lock);
    assert(IOLockSleepDeadline(g.lock, &g.retire_in_flight, clockNow + 10, 0) == THREAD_TIMED_OUT);
    IOLockUnlock(g.lock);
    waitFor = 7, lockTimed(nullptr), clockNow += 9, IOLockUnlock(g.lock);
    busy = true;
    assert(!IOLockTryLock(g.lock));
    busy = false;
    assert(IOLockTryLock(g.lock));
    clockNow += 3, IOLockUnlock(g.lock);
    assert(!ours.held && !other.held);
}
int main()
{
    g.lock = &ours, g.wake_lock = &other;
    work();
    const std::string off = trace;
    assert(told.empty() && !baldurHold.got);
    IOLockLock(g.lock);                                         // it goes on while somebody holds the lock: that stretch is not told
    baldur_driver_lock_on = 1;
    IOLockUnlock(g.lock);
    assert(told.empty());
    trace.clear(), clockNow = 10000;
    work();
    assert(trace == off);
    const Told want[] = {{4, 0, 0, 10000, 10000, 10040}, {4, 1, 100, 10140, 10940, 11000}, {15, 0, 0, 12000, 12350, 12375}, {15, 1, 10, 12385, 12385, 12385}, {0, 0, 0, 12385, 12392, 12401},
                         {0, 0, 0, 12401, 12401, 12404}};
    assert(told.size() == sizeof want / sizeof want[0]);
    for (size_t i = 0; i < told.size(); ++i)
        assert(told[i].method == want[i].method && told[i].how == want[i].how && told[i].slept == want[i].slept && told[i].asked == want[i].asked && told[i].got == want[i].got && told[i].left == want[i].left);
    for (unsigned many : {0u, 16u}) {                           // nobody seen to wake it, or more wakes than are kept: unsure from when on it asked
        told.clear(), wakes = many;
        IOLockLock(g.lock);
        const uint64_t slept = clockNow;
        IOLockSleep(g.lock, &g.retire_in_flight, 0), IOLockUnlock(g.lock);
        assert(told.size() == 2 && told[1].how == (LockSlept | LockUnsure) && told[1].asked == slept && !told[1].slept);
    }
    IOLockWakeup(g.wake_lock, &g, false);
    const DriverLock whole = {1, 2, 3, 4, 5, 6, 7, 1, 2, 0, 9};
    DriverLock copy = {};
    driver_lock_copy(&copy, &whole);
    assert(!copy.seq && copy.asked == 1 && copy.left == 3 && copy.tid == 4 && copy.pid == 5 && copy.method == 7 && copy.how == 2 && copy.slept == 9);
    uint32_t old = 0, seen = 0;
    for (uint64_t end = 50000; end > 0 && old < DriverLocksEnough; end -= 10) {
        const DriverLock at = {end - 5, end - 5, end, 0, 0, 0, 0, 0, 0, 0, 0};
        seen += driver_lock_within(&at, 30000, 31000, &old);
    }
    assert(seen == 101 && old == DriverLocksEnough);
    puts("driver lock: all right");
}
