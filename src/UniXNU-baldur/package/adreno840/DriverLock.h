// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who waits how long for the graphics driver's own lock, one for all programs, and who holds it meanwhile. With baldur-gpu-calls=1 every stretch of it is
// kept that waited 2 us or held it 20 us, and all of a program's main thread: DriverLock.inc notes them in NativeAdrenoPublish.cpp, DriverLock.cpp keeps them, sysctl debug.baldur_driver_lock
// hands out those of a span of time. Times and numbers only. The lock has one holder at a time, so two holds never overlap.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// asked, got, left: mach_absolute_time. seq: 0 while it is written. method: GpuCalls.h, 0 what the driver does by itself. first: 1 the oldest thread of its program, which is the
// main one, 0 another, 2 not looked at (tid tells). how: LockSlept: before
// that it gave the lock away and slept for `slept` us; `asked` is when it was woken, or with LockUnsure, when nobody saw that, when it fell asleep.
typedef struct {uint64_t asked, got, left, tid; int32_t pid; uint32_t seq; uint8_t method, first, how, none; uint32_t slept;} DriverLock;
_Static_assert(sizeof(DriverLock) == 48, "DriverLock");
enum {DriverLocksKept = 262144, DriverLocksEnough = 1024, DriverWaitLeast = 2, DriverHoldLeast = 20};
enum {LockSlept = 1, LockInside = 2, LockUnsure = 4};       // LockInside: noted before the lock is left, so the recorder takes no other lock

// To and from the record, which may be written over meanwhile: word by word, all but seq.
typedef uint32_t __attribute__((may_alias)) DriverLockWord;
static inline void driver_lock_copy(DriverLock *to, const DriverLock *from)
{
    for (unsigned i = 0; i < sizeof *to / 4; ++i)
        if (i != offsetof(DriverLock, seq) / 4) __atomic_store_n((DriverLockWord *)to + i, __atomic_load_n((const DriverLockWord *)from + i, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
}

// Walks the record from the newest back. True: it belongs to the span. *old counts those that ended before it (GpuCalls.h, gpu_call_within).
static inline bool driver_lock_within(const DriverLock *at, uint64_t from, uint64_t to, uint32_t *old)
{
    if (at->left < from) return ++*old, false;
    *old = 0;
    return at->asked <= to;
}
