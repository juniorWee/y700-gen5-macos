// SPDX-License-Identifier: BSD-2-Clause-Patent
// ImportSteps.h: the memory for the record, the function that ImportSteps.inc tells of each call and its parts, and the sysctl that reads it. Input: two mach_absolute_time
// values, from and to; E2BIG: the record is too short for that span, so something of it is gone.
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <sys/sysctl.h>

#define _Static_assert static_assert
#include "ImportSteps.h"

extern "C" {
uint32_t baldur_import_steps_on;
int proc_selfpid(void);
void baldur_import_steps_told(ImportStep *step);
void baldur_import_steps_start(void);
}

namespace {

ImportStep *gRing;
uint32_t gCount;

int stepsSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    uint64_t span[2] = {};
    if (request->newlen != sizeof span) return EINVAL;
    if (const int error = SYSCTL_IN(request, span, sizeof span)) return error;
    const uint32_t count = __atomic_load_n(&gCount, __ATOMIC_ACQUIRE), kept = count < ImportStepsKept ? count : ImportStepsKept;
    uint32_t old = 0;
    for (uint32_t back = 1; back <= kept && old < ImportStepsEnough; ++back) {      // from the newest; a few are out of order
        const uint32_t due = count - back + 1;
        const ImportStep &from = gRing[(due - 1) & (ImportStepsKept - 1)];
        uint32_t seq = __atomic_load_n(&from.seq, __ATOMIC_ACQUIRE);
        for (unsigned waited = 0; seq != due; ++waited) {                           // being written just now, or already written over
            if ((seq && int32_t(seq - due) > 0) || __atomic_load_n(&gCount, __ATOMIC_ACQUIRE) - (due - 1) > ImportStepsKept) return E2BIG;
            if (waited == 100) return EBUSY;                                        // its writer does not get on: no whole record
            IOSleep(1);
            seq = __atomic_load_n(&from.seq, __ATOMIC_ACQUIRE);
        }
        ImportStep t = {};
        import_step_copy(&t, &from);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&from.seq, __ATOMIC_RELAXED) != due) return E2BIG;
        t.seq = due;
        if (!import_step_within(&t, span[0], span[1], &old)) continue;
        if (const int error = SYSCTL_OUT(request, &t, sizeof t)) return error;
    }
    return old < ImportStepsEnough && count > ImportStepsKept ? E2BIG : 0;
}
struct sysctl_oid gStepsOid;

}  // namespace

void baldur_import_steps_told(ImportStep *step)
{
    step->tid = thread_tid(current_thread()), step->pid = proc_selfpid();
    const uint32_t n = __atomic_fetch_add(&gCount, 1, __ATOMIC_RELAXED);
    ImportStep &t = gRing[n & (ImportStepsKept - 1)];
    __atomic_store_n(&t.seq, 0, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    import_step_copy(&t, step);
    __atomic_store_n(&t.seq, n + 1, __ATOMIC_RELEASE);
}

// From baldur_gpu_calls_start, with baldur-gpu-calls=2: the records are read side by side.
void baldur_import_steps_start(void)
{
    if (gRing) return;
    gRing = static_cast<ImportStep *>(IOMallocZeroData(sizeof(ImportStep) * ImportStepsKept));
    if (!gRing) return;
    gStepsOid.oid_parent = &sysctl__debug_children;
    gStepsOid.oid_number = OID_AUTO;
    gStepsOid.oid_kind = int(CTLTYPE_OPAQUE | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2);      // only in images made for measuring
    gStepsOid.oid_name = "baldur_import_steps";
    gStepsOid.oid_handler = stepsSysctl;
    gStepsOid.oid_fmt = "S,ImportStep";
    gStepsOid.oid_descr = "the parts of the imports and maps in a span of time (package/adreno840/ImportSteps.h)";
    gStepsOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gStepsOid);
    __atomic_store_n(&baldur_import_steps_on, 1, __ATOMIC_RELEASE);
    IOLog("BALDUR ImportSteps: the parts of every import and map are recorded\n");
}
