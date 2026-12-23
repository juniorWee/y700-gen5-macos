// SPDX-License-Identifier: BSD-2-Clause-Patent
// What every program asks of the graphics driver and how long each call takes. NativeAdrenoPublish.cpp keeps such a record once somebody gives it
// memory; with baldur-gpu-calls=1 GpuCalls.cpp does, and sysctl debug.baldur_gpu_calls hands the records of a span of time out. Times, sizes and
// process numbers only, no contents.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// NativeAdrenoCallRec: `entered` in mach_absolute_time; us in all, lock_us of them waiting for the driver's lock, held16 * 16 us holding it.
typedef struct {uint64_t entered; uint32_t us, lock_us; uint16_t method, held16; int32_t pid; uint32_t status, kib;} GpuCall;
_Static_assert(sizeof(GpuCall) == 32, "NativeAdrenoCallRec");
enum {GpuCallsKept = 262144, GpuCallKinds = 22};

// NativeAdrenoABI.h's methods
static inline const char *gpu_call_name(unsigned method)
{
    static const char *const names[GpuCallKinds] = {"?", "query", "alloc", "map", "free", "submit", "wait", "time", "status", "note", "note", "queue", "queue", "cpu map",
        "cpu unmap", "info", "import", "priority", "note", "submit", "surface", "submit"};
    return method < GpuCallKinds ? names[method] : "?";
}

// Walks the ring from the newest record back. True: `at` belongs to the span. *old counts records that ended before it; records are written when a
// call ends, by several processors at once, so a few may be out of order: only `Enough` old ones in a row end the walk.
enum {GpuCallsEnough = 64};
static inline bool gpu_call_within(const GpuCall *at, uint64_t from, uint64_t to, uint64_t ended, uint32_t *old)
{
    if (ended < from) return ++*old, false;
    *old = 0;
    return at->entered <= to;
}
