/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The few pieces of IOKit and Mach that BaldurSensors.cpp uses, for whole_host.cpp: real threads, real time, no hardware. run.sh makes
 * kernel headers that only lead here. A physical address is the address in this program. */
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef uint64_t AbsoluteTime, IOByteCount;
typedef uint32_t UInt32, IOOptionBits;
typedef int IOReturn, kern_return_t, wait_result_t;
typedef void *thread_t;
#define KERN_SUCCESS 0
enum {THREAD_UNINT = 0, kMillisecondScale = 1000000};
enum {kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10};
enum {kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100, kIOMemoryMapperNone = 0x800};
static int kernel_task;
static int gIODTPlaneValue, *gIODTPlane = &gIODTPlaneValue;

inline uint64_t mach_absolute_time() {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
inline void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *at) {*at = mach_absolute_time() + uint64_t(n) * scale;}

struct IOLock {pthread_mutex_t m; pthread_cond_t c;};
inline IOLock *IOLockAlloc() {IOLock *l = new IOLock; pthread_mutex_init(&l->m, nullptr); pthread_cond_init(&l->c, nullptr); return l;}
inline void IOLockLock(IOLock *l) {pthread_mutex_lock(&l->m);}
inline void IOLockUnlock(IOLock *l) {pthread_mutex_unlock(&l->m);}
inline void IOLockWakeup(IOLock *l, void *, bool) {pthread_cond_broadcast(&l->c);}
inline int IOLockSleepDeadline(IOLock *l, void *, AbsoluteTime until, UInt32)
{
    const uint64_t t = mach_absolute_time(), left = until > t ? until - t : 0;
    const timespec wait = {time_t(left / 1000000000), long(left % 1000000000)};
    return pthread_cond_timedwait_relative_np(&l->c, &l->m, &wait);
}
inline void *IOMallocZero(size_t n) {return calloc(1, n);}
inline void *IOMallocZeroData(size_t n) {return calloc(1, n);}
inline void *IOMallocData(size_t n) {return malloc(n);}
inline void IOSleep(unsigned ms) {usleep(ms * 1000);}
inline void IODelay(unsigned us) {usleep(us);}
void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool PE_parse_boot_argn(const char *name, void *value, int bytes);

typedef void (*thread_continue_t)(void *, wait_result_t);
inline kern_return_t kernel_thread_start(thread_continue_t f, void *p, thread_t *)
{
    struct Start {thread_continue_t f; void *p;};
    pthread_t t;
    return pthread_create(&t, nullptr, [](void *v) -> void * {Start s = *static_cast<Start *>(v); delete static_cast<Start *>(v); s.f(s.p, 0); return nullptr;},
                          new Start{f, p});
}
inline void thread_deallocate(thread_t) {}
inline thread_t current_thread() {return nullptr;}
inline void thread_set_thread_name(thread_t, const char *) {}
inline kern_return_t thread_terminate(thread_t) {pthread_exit(nullptr);}

void *sim_physical(uint64_t pa, uint64_t bytes);
struct IOMemoryMap {void *at; uintptr_t getVirtualAddress() {return uintptr_t(at);}};
struct IODeviceMemory {
    void *at;
    static IODeviceMemory *withRange(uint64_t pa, uint64_t bytes) {return new IODeviceMemory{sim_physical(pa, bytes)};}
    IOMemoryMap *map(IOOptionBits) {return at ? new IOMemoryMap{at} : nullptr;}
    void release() {delete this;}
};
struct IOBufferMemoryDescriptor {
    uint8_t *at;
    uint64_t size;
    static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(int, IOOptionBits, uint64_t bytes, uint64_t)
    {
        void *p = nullptr;
        posix_memalign(&p, 0x4000, bytes);
        return new IOBufferMemoryDescriptor{static_cast<uint8_t *>(p), bytes};
    }
    IOReturn prepare() {return 0;}
    void *getBytesNoCopy() {return at;}
    uint64_t getPhysicalSegment(uint64_t offset, IOByteCount *left, int) {if (left) *left = size - offset; return uint64_t(at) + offset;}
};
struct IORegistryEntry {
    static IORegistryEntry *fromPath(const char *, int *) {static IORegistryEntry chosen; return &chosen;}
    bool setProperty(const char *name, const char *text);
    void release() {}
};
