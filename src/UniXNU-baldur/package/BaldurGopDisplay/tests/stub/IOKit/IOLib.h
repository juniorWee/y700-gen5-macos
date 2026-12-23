// SPDX-License-Identifier: BSD-2-Clause-Patent
// Just enough of the kernel for tests/panel_turn_ways.cpp to run PanelTurn.cpp on a Mac.
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
typedef unsigned long vm_size_t;
typedef int wait_result_t;
typedef pthread_t thread_t;
enum {THREAD_UNINT = 0, KERN_SUCCESS = 0};
struct IOLock {pthread_mutex_t m; pthread_cond_t c;};
inline IOLock *IOLockAlloc() { auto *l = new IOLock; pthread_mutex_init(&l->m, nullptr); pthread_cond_init(&l->c, nullptr); return l; }
inline void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); }
inline void IOLockUnlock(IOLock *l) { pthread_mutex_unlock(&l->m); }
inline int IOLockSleep(IOLock *l, const volatile void *, int) { return pthread_cond_wait(&l->c, &l->m); }      // wakes for other events too: more than the kernel does
inline void IOLockWakeup(IOLock *l, const volatile void *, bool) { pthread_cond_broadcast(&l->c); }
inline void *IOMallocAligned(vm_size_t n, vm_size_t a) { void *p = nullptr; return posix_memalign(&p, a < 16 ? 16 : a, n) ? nullptr : p; }
inline void IOFreeAligned(void *p, vm_size_t) { free(p); }
inline void IOSleep(unsigned ms) { const timespec t = {ms / 1000, long(ms % 1000) * 1000000}; nanosleep(&t, nullptr); }
inline uint64_t mach_absolute_time() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
inline void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns; }
extern "C" void testLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define IOLog testLog
inline int kernel_thread_start(void (*f)(void *, wait_result_t), void *arg, thread_t *out)
{
    struct Start {void (*f)(void *, wait_result_t); void *arg;};
    return pthread_create(out, nullptr, [](void *p) -> void * { const Start s = *static_cast<Start *>(p); delete static_cast<Start *>(p); s.f(s.arg, 0); return nullptr; }, new Start{f, arg});
}
inline void thread_deallocate(thread_t t) { pthread_detach(t); }
