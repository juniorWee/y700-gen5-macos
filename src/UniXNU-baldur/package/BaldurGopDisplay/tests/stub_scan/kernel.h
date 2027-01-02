// SPDX-License-Identifier: BSD-2-Clause-Patent
// Just enough of the kernel for tests/panel_scan.cpp to run PanelScan.cpp on a Mac, in real time.
#pragma once
#define thread_t mach_thread_t                                      // the kernel's is another one
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#undef thread_t
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <map>
#include <mutex>
#include <string>
typedef unsigned long vm_size_t, vm_offset_t;
typedef int wait_result_t;
typedef pthread_t thread_t;
typedef void *thread_call_param_t;
typedef int IOInterruptState;
enum {THREAD_UNINT = 0, THREAD_CALL_PRIORITY_KERNEL = 1, THREAD_CALL_PRIORITY_KERNEL_HIGH = 2, THREAD_CALL_OPTIONS_ONCE = 1, THREAD_CALL_DELAY_USER_CRITICAL = 1};
#define NSEC_PER_MSEC 1000000ull
#define THREAD_CONTINUE_NULL nullptr

#define mach_absolute_time testAbsolute
extern uint64_t testSkew;                                           // time that has passed without anybody waiting for it
inline uint64_t testNow() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
inline uint64_t testAbsolute() { return testNow() + __atomic_load_n(&testSkew, __ATOMIC_RELAXED); }
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
// The Mac did not let a thread run in time, which the tablet's kernel would have: what fails then says nothing.
inline volatile bool testDisturbed;
inline void testDue(uint64_t at) { if (testNow() > at + 2500000) testDisturbed = true; }
inline void testUrgent()                                            // the calling thread comes before everything else on this Mac
{
    mach_timebase_info_data_t b;
    mach_timebase_info(&b);
    const auto ticks = [&](uint64_t us) { return uint32_t(us * 1000 * b.denom / b.numer); };
    thread_time_constraint_policy_data_t p = {ticks(5000), ticks(2000), ticks(4000), 1};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&p), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}
inline void IOSleep(unsigned ms) { const uint64_t end = testNow() + ms * 1000000ull; const timespec t = {ms / 1000, long(ms % 1000) * 1000000}; nanosleep(&t, nullptr); testDue(end); }
extern void (*testWhileWaiting)();                                  // the hardware goes on while the driver waits for it
inline void IODelay(unsigned us) { if (testWhileWaiting) testWhileWaiting(); for (const uint64_t end = testNow() + us * 1000ull; testNow() < end;) ; }
extern "C" void testLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define IOLog testLog
extern "C" int PE_parse_boot_argn(const char *name, void *out, int bytes);
inline void *IOMallocData(vm_size_t n) { return malloc(n); }
inline void IOFreeData(void *p, vm_size_t) { free(p); }

struct IOSimpleLock {pthread_mutex_t m;};
struct IOLock {pthread_mutex_t m;};
inline IOSimpleLock *IOSimpleLockAlloc() { auto *l = new IOSimpleLock; pthread_mutex_init(&l->m, nullptr); return l; }
inline IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { pthread_mutex_lock(&l->m); return 0; }
inline void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, IOInterruptState) { pthread_mutex_unlock(&l->m); }
inline IOLock *IOLockAlloc() { auto *l = new IOLock; pthread_mutex_init(&l->m, nullptr); return l; }
inline void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); }
inline void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->m); }

inline int kernel_thread_start(void (*f)(void *, wait_result_t), void *arg, thread_t *out)
{
    struct Start {void (*f)(void *, wait_result_t); void *arg;};
    return pthread_create(out, nullptr, [](void *p) -> void * { const Start s = *static_cast<Start *>(p); delete static_cast<Start *>(p); testUrgent(); s.f(s.arg, 0); return nullptr; }, new Start{f, arg});
}
inline void thread_deallocate(thread_t t) { pthread_detach(t); }

// One thread waits, for one event at a time; a wakeup without a waiter is lost, as in the kernel.
inline pthread_mutex_t testWaitLock = PTHREAD_MUTEX_INITIALIZER;
inline pthread_cond_t testWait = PTHREAD_COND_INITIALIZER;
inline const void *testEvent;
inline uint64_t testUntil;
inline void assert_wait_timeout(const void *event, int, uint32_t n, uint64_t scale)
{
    pthread_mutex_lock(&testWaitLock);
    testEvent = event, testUntil = testNow() + n * scale;
    pthread_mutex_unlock(&testWaitLock);
}
inline int thread_block(void *)
{
    pthread_mutex_lock(&testWaitLock);
    while (testEvent && testNow() < testUntil) {
        const uint64_t left = testUntil - testNow();
        const timespec t = {time_t(left / 1000000000), long(left % 1000000000)};
        pthread_cond_timedwait_relative_np(&testWait, &testWaitLock, &t);
    }
    testEvent = nullptr;
    pthread_mutex_unlock(&testWaitLock);
    return 0;
}
inline void thread_wakeup(const void *event)
{
    pthread_mutex_lock(&testWaitLock);
    if (testEvent == event) testEvent = nullptr, pthread_cond_broadcast(&testWait);
    pthread_mutex_unlock(&testWaitLock);
}

struct ThreadCall {
    void (*f)(thread_call_param_t, thread_call_param_t);
    pthread_mutex_t m;
    pthread_cond_t c;
    uint64_t at;                                                    // 0: nothing due
};
typedef ThreadCall *thread_call_t;
inline void *testCall(void *p)
{
    auto *c = static_cast<ThreadCall *>(p);
    testUrgent();
    pthread_mutex_lock(&c->m);
    for (;;) {
        const uint64_t now = testNow();
        if (!c->at) pthread_cond_wait(&c->c, &c->m);
        else if (now + 300000 < c->at) {
            const uint64_t left = c->at - now - 300000;
            const timespec t = {time_t(left / 1000000000), long(left % 1000000000)};
            pthread_cond_timedwait_relative_np(&c->c, &c->m, &t);
        } else {
            while (testNow() < c->at) ;                             // the kernel's timers are exact, a Mac's threads are not
            testDue(c->at);
            c->at = 0;
            pthread_mutex_unlock(&c->m);
            c->f(nullptr, nullptr);
            pthread_mutex_lock(&c->m);
        }
    }
}
inline thread_call_t thread_call_allocate_with_priority(void (*f)(thread_call_param_t, thread_call_param_t), void *, int)
{
    auto *c = new ThreadCall{f, {}, {}, 0};
    pthread_mutex_init(&c->m, nullptr);
    pthread_cond_init(&c->c, nullptr);
    pthread_t t;
    pthread_create(&t, nullptr, testCall, c);
    pthread_detach(t);
    return c;
}
inline thread_call_t thread_call_allocate_with_options(void (*f)(thread_call_param_t, thread_call_param_t), void *p, int priority, int) { return thread_call_allocate_with_priority(f, p, priority); }
inline bool thread_call_enter_delayed_with_leeway(thread_call_t c, void *, uint64_t at, uint64_t, int)
{
    pthread_mutex_lock(&c->m);
    c->at = at - __atomic_load_n(&testSkew, __ATOMIC_RELAXED);
    pthread_cond_signal(&c->c);
    pthread_mutex_unlock(&c->m);
    return false;
}
inline bool thread_call_enter(thread_call_t c) { return thread_call_enter_delayed_with_leeway(c, nullptr, mach_absolute_time(), 0, 0); }

class IOService {
public:
    std::mutex lock;
    std::map<std::string, std::string> properties;
    bool setProperty(const char *key, const char *value) { const std::lock_guard guard(lock); properties[key] = value; return true; }
};
