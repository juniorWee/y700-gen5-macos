// SPDX-License-Identifier: BSD-2-Clause-Patent
// GpuCalls.h: the memory for the record, and the sysctl that reads it. Input: two mach_absolute_time values, from and to.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>

#define _Static_assert static_assert
#include "GpuCalls.h"

extern "C" {
extern void *native_adreno_call_ring;                       // NativeAdrenoPublish.cpp; records nothing while null
extern volatile uint32_t native_adreno_call_count;
void baldur_gpu_calls_start(void);
void baldur_lock_times_start(void);                         // LockTimes.cpp
void baldur_import_steps_start(void);                       // ImportSteps.cpp
}

namespace {

int callsSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    const auto *ring = static_cast<const GpuCall *>(__atomic_load_n(&native_adreno_call_ring, __ATOMIC_ACQUIRE));
    uint64_t span[2] = {};
    if (!ring) return ENOENT;
    if (request->newlen != sizeof span) return EINVAL;
    if (const int error = SYSCTL_IN(request, span, sizeof span)) return error;
    const uint32_t count = __atomic_load_n(&native_adreno_call_count, __ATOMIC_ACQUIRE), kept = count < GpuCallsKept ? count : GpuCallsKept;
    uint32_t old = 0;
    for (uint32_t back = 1; back <= kept && old < GpuCallsEnough; ++back) {
        const GpuCall call = ring[(count - back) & (GpuCallsKept - 1)];
        uint64_t took = 0;
        nanoseconds_to_absolutetime(uint64_t(call.us) * NSEC_PER_USEC, &took);
        if (!gpu_call_within(&call, span[0], span[1], call.entered + took, &old)) continue;
        if (const int error = SYSCTL_OUT(request, &call, sizeof call)) return error;
    }
    return 0;
}
struct sysctl_oid gCallsOid;

}  // namespace

void baldur_gpu_calls_start(void)
{
    uint32_t on = 0;
    (void)PE_parse_boot_argn("baldur-gpu-calls", &on, sizeof on);
    if (!on || native_adreno_call_ring) return;
    void *ring = IOMallocZeroData(sizeof(GpuCall) * GpuCallsKept);
    if (!ring) return;
    __atomic_store_n(&native_adreno_call_ring, ring, __ATOMIC_RELEASE);
    gCallsOid.oid_parent = &sysctl__debug_children;
    gCallsOid.oid_number = OID_AUTO;
    gCallsOid.oid_kind = CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;      // only in images made for measuring
    gCallsOid.oid_name = "baldur_gpu_calls";
    gCallsOid.oid_handler = callsSysctl;
    gCallsOid.oid_fmt = "S,GpuCall";
    gCallsOid.oid_descr = "calls to the graphics driver in a span of time (package/adreno840/GpuCalls.h)";
    gCallsOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gCallsOid);
    IOLog("BALDUR GpuCalls: every call is recorded\n");
    baldur_lock_times_start();
    if (on >= 2) baldur_import_steps_start();
}
