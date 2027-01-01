/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Included by NativeAdrenoPublish.cpp. All state uses the driver's lock.
 * Admission happens before dispatch assigns a fence or resolves its inputs.
 */
#include "GpuSubmitBudget.h"

namespace {

struct BudgetWaiter {
    BudgetWaiter *next = nullptr;
};

baldur_gpu_budget::Budget gSubmitBudget;
BudgetWaiter *gFirstBudgetWaiter;
BudgetWaiter **gLastBudgetLink = &gFirstBudgetWaiter;

void wakeGpuBudgetWaiter()
{
    if (gFirstBudgetWaiter) IOLockWakeup(g.lock, gFirstBudgetWaiter, true);
}

// Published once, with a system-lifetime g.lock. All mutable policy and
// waiter links are protected by that lock. Never copy user memory under it.
struct sysctl_oid gGpuBudgetOid;
bool gBudgetOnline, gBudgetEnabled;
uint64_t gBudgetGeneration;

void setGpuBudgetLocked(bool enable)
{
    if (enable == gBudgetEnabled) return;
    gBudgetEnabled = enable;
    ++gBudgetGeneration;
    gSubmitBudget = {};
    if (enable) return;

    // End this FIFO as a unit before another generation can enqueue.
    // Each sleep uses a distinct stack address. Old callers own their
    // stack records until they reacquire g.lock and observe cancellation.
    while (gFirstBudgetWaiter) {
        auto *p = gFirstBudgetWaiter;
        gFirstBudgetWaiter = p->next;
        p->next = nullptr;
        IOLockWakeup(g.lock, p, true);
    }
    gLastBudgetLink = &gFirstBudgetWaiter;
}

int gpuBudgetControl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
    if (req->newptr) {
        if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess &&
            IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeConsoleUser) != kIOReturnSuccess)
            return EPERM;
        if (req->newlen != sizeof(int)) return EINVAL;
    }
    IOLockLock(g.lock);
    const bool online = gBudgetOnline;
    int value = gBudgetEnabled;
    IOLockUnlock(g.lock);
    if (!online) return ENXIO;
    const int error = sysctl_io_number(req, value, sizeof value, &value, nullptr);
    if (error || !req->newptr) return error;
    if (value != 0 && value != 1) return EINVAL;
    // Even a write equal to the earlier snapshot can race a different writer.
    IOLockLock(g.lock);
    const bool ready = gBudgetOnline;
    if (ready) setGpuBudgetLocked(value != 0);
    IOLockUnlock(g.lock);
    return ready ? 0 : ENXIO;
}

void publishGpuBudget()
{
    uint32_t initial = 0;
    PE_parse_boot_argn("baldur-gpu-budget", &initial, sizeof initial);
    auto &oid = gGpuBudgetOid;
    oid.oid_parent = &sysctl__debug_children;
    oid.oid_number = OID_AUTO;
    oid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2);
    oid.oid_name = "baldur_gpu_budget";
    oid.oid_handler = gpuBudgetControl;
    oid.oid_fmt = "I";
    oid.oid_descr = "Limit application submissions on the shared GPU ring (0 or 1)";
    oid.oid_version = SYSCTL_OID_VERSION;
    IOLockLock(g.lock);
    gBudgetOnline = true;
    setGpuBudgetLocked(initial == 1);
    IOLockUnlock(g.lock);
    sysctl_register_oid(&oid);
}

void stopGpuBudget()
{
    IOLockLock(g.lock);
    const bool registered = gBudgetOnline;
    gBudgetOnline = false;
    setGpuBudgetLocked(false);
    IOLockUnlock(g.lock);
    // XNU waits for handlers here. They may still need the GPU lock.
    if (registered) sysctl_unregister_oid(&gGpuBudgetOid);
}

bool gpuBudgetHasRoom(uint32_t *lastSubmitted = nullptr)
{
    if (!g.submit || !g.interrupts || !g.wake_by_interrupt || g.submit->preemption()) return true;
    uint32_t submitted, completed, rings[2];
    if (!g.submit->fenceProgress(&submitted, &completed, rings)) return true;
    if (lastSubmitted) *lastSubmitted = submitted;
    return gSubmitBudget.admits(submitted, rings[0]);
}

void waitForGpuBudget(const bool &live, uint64_t *lockClock)
{
    if (!live || !gBudgetEnabled) return;
    if (!gFirstBudgetWaiter && gpuBudgetHasRoom()) return;

    const uint64_t generation = gBudgetGeneration;
    BudgetWaiter waiter;
    *gLastBudgetLink = &waiter;
    gLastBudgetLink = &waiter.next;

    uint64_t deadline;
    clock_interval_to_deadline(baldur_gpu_budget::Budget::kMaxWaitUs, NSEC_PER_USEC, &deadline);
    while (live && gBudgetEnabled && generation == gBudgetGeneration) {
        const bool isHead = gFirstBudgetWaiter == &waiter;
        uint32_t submitted = 0;
        if (isHead && gpuBudgetHasRoom(&submitted)) break;

        const uint64_t before = mach_absolute_time();
        uint64_t sleepDeadline = deadline;
        if (before >= deadline) {
            if (isHead) {
                gSubmitBudget.onTimeout(submitted);
                break;
            }
            // Only the head can leave on a timeout. Give it another chance
            // to run while keeping the lock available to both it and the GPU.
            wakeGpuBudgetWaiter();
            clock_interval_to_deadline(1000, NSEC_PER_USEC, &sleepDeadline);
        }

        if (lockClock) lockClock[LockHeld] += before - lockClock[LockSince];
        IOLockSleepDeadline(g.lock, &waiter, sleepDeadline, THREAD_UNINT);
        if (lockClock) lockClock[LockSince] = mach_absolute_time();
    }

    // Disable already unlinked and woke all members of the old queue.
    if (generation != gBudgetGeneration) return;
    auto **link = &gFirstBudgetWaiter;
    while (*link != &waiter) link = &(*link)->next;
    *link = waiter.next;
    if (!waiter.next) gLastBudgetLink = link;
    wakeGpuBudgetWaiter();
}

} // namespace
