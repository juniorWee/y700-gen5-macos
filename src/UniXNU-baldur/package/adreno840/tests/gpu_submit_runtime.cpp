// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cerrno>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {
struct Submit {
    uint32_t issued = 20;
    uint32_t completed = 18;
    bool preempt = false;
    bool preemption() const { return preempt; }
    bool fenceProgress(uint32_t *submitted, uint32_t *retired, uint32_t *rings) {
        *submitted = issued;
        *retired = completed;
        rings[0] = completed;
        rings[1] = 0;
        return true;
    }
} submit;

std::mutex driverLock;
std::condition_variable changed;
struct { Submit *submit; bool interrupts; bool wake_by_interrupt; std::mutex *lock; }
    g{&submit, true, true, &driverLock};
thread_local unsigned caller;
constexpr unsigned NSEC_PER_USEC = 1000;
constexpr unsigned THREAD_UNINT = 0;
enum { LockHeld, LockSince };
uint64_t now;
int bootValue = 0;
std::vector<void *> woken;
thread_local bool sysLocked;
void IOLockLock(std::mutex *m) { m->lock(); sysLocked = true; }
void IOLockUnlock(std::mutex *m) { sysLocked = false; m->unlock(); }
enum { kIOReturnSuccess, kIOClientPrivilegeAdministrator, kIOClientPrivilegeConsoleUser };
int privilege;
int current_task() { return privilege; }
struct IOUserClient {
    static int clientHasPrivilege(int t, int required) {
        assert(!sysLocked);
        return t == required ? kIOReturnSuccess : -1;
    }
};
struct sysctl_req { int *newptr; size_t newlen; int old; };
enum { OID_AUTO, CTLTYPE_INT, CTLFLAG_RW, CTLFLAG_ANYBODY, CTLFLAG_LOCKED, CTLFLAG_OID2, SYSCTL_OID_VERSION };
int sysctl__debug_children;
struct sysctl_oid {
    int *oid_parent, oid_number, oid_kind, oid_version;
    const char *oid_name, *oid_fmt, *oid_descr;
    int (*oid_handler)(sysctl_oid *, void *, int, sysctl_req *);
};
sysctl_oid *node;
void sysctl_register_oid(sysctl_oid *oid) { assert(!sysLocked && !node); node = oid; }
void sysctl_unregister_oid(sysctl_oid *oid) { assert(!sysLocked && node == oid); node = nullptr; }
int sysctl_io_number(sysctl_req *req, int value, size_t size, int *out, int *) {
    assert(!sysLocked && size == sizeof(int));
    req->old = value;
    if (req->newptr) *out = *req->newptr;
    return 0;
}
unsigned sleeps[4], grants[4], releases[4];
void *events[4];
bool live[4] = {false, true, true, true};
std::vector<unsigned> admitted;

uint64_t mach_absolute_time() { return now; }
void PE_parse_boot_argn(const char *word, uint32_t *value, size_t bytes) {
    assert(!std::strcmp(word, "baldur-gpu-budget") && bytes == sizeof(*value));
    *value = bootValue;
}
void clock_interval_to_deadline(unsigned microseconds, unsigned scale, uint64_t *deadline) {
    assert(scale == NSEC_PER_USEC);
    *deadline = now + microseconds;
}
void IOLockWakeup(std::mutex *lock, void *event, bool one) {
    assert(lock == &driverLock && event && one);
    woken.push_back(event);
    changed.notify_all();
}
int IOLockSleepDeadline(std::mutex *lock, void *event, uint64_t deadline, unsigned mode) {
    assert(lock == &driverLock && deadline > now && mode == THREAD_UNINT);
    assert(caller > 0 && caller < 4);
    // The controller chooses when an awakened thread may reacquire the lock.
    std::unique_lock<std::mutex> guard(*lock, std::adopt_lock);
    const unsigned sequence = ++sleeps[caller];
    events[caller] = event;
    changed.notify_all();
    assert(changed.wait_for(guard, std::chrono::seconds(3), [&] { return grants[caller] >= sequence; }));
    guard.release();
    return 0;
}
}

#include "../GpuSubmitBudget.inc"

static void application(unsigned id) {
    caller = id;
    std::unique_lock<std::mutex> lock(driverLock);
    waitForGpuBudget(live[id], nullptr);
    if (live[id]) {
        admitted.push_back(id);
        ++submit.issued;
    }
    ++releases[id];
    changed.notify_all();
}

static int set(int value, size_t bytes = sizeof(int)) {
    sysctl_req request{&value, bytes, -1};
    return node->oid_handler(node, nullptr, 0, &request);
}
static int get() {
    sysctl_req request{nullptr, 0, -1};
    assert(node->oid_handler(node, nullptr, 0, &request) == 0);
    return request.old;
}

int main() {
    publishGpuBudget();
    assert(get() == 0 && !std::strcmp(node->oid_name, "baldur_gpu_budget"));
    assert(set(1) == EPERM && !get());
    privilege = kIOClientPrivilegeAdministrator;
    assert(set(1) == 0 && get() == 1);
    privilege = kIOClientPrivilegeConsoleUser;
    assert(set(-1) == EINVAL && set(2) == EINVAL && set(0, 1) == EINVAL && get() == 1);
    auto gen = gBudgetGeneration;
    assert(set(1) == 0 && gen == gBudgetGeneration);
    submit.preempt = true;
    assert(gpuBudgetHasRoom());
    submit.preempt = false;
    g.interrupts = false;
    assert(gpuBudgetHasRoom());
    g.interrupts = true;
    std::puts("PASS default off, root, console, denial, invalid size/value, preemption, interrupts");
    std::thread first(application, 1);
    std::unique_lock<std::mutex> lock(driverLock);
    auto until = [&](auto predicate) {
        assert(changed.wait_for(lock, std::chrono::seconds(3), predicate));
    };
    until([] { return sleeps[1] == 1; });
    now = 1;
    std::thread second(application, 2);
    until([] { return sleeps[2] == 1; });
    now = 9000;
    grants[2] = 1;
    changed.notify_all();
    until([] { return sleeps[2] == 2 || releases[2]; });
    assert(admitted.empty() && events[1] == gFirstBudgetWaiter);
    grants[1] = 1;
    changed.notify_all();
    until([] { return releases[1] == 1; });
    assert(admitted == std::vector<unsigned>({1}));
    grants[2] = 2;
    changed.notify_all();
    until([] { return releases[2] == 1; });
    assert(admitted == std::vector<unsigned>({1, 2}));
    assert(!gFirstBudgetWaiter && gLastBudgetLink == &gFirstBudgetWaiter);
    submit.completed = 20;
    assert(submit.issued == 22 && !gpuBudgetHasRoom());
    std::puts("FIFO survives a later waiter reacquiring first after expiry.");
    std::puts("Bypass resets once the timed-out work retires even with two newer fences pending.");

    std::thread closing(application, 3);
    until([] { return sleeps[3] == 1; });
    live[3] = false;
    grants[3] = 1;
    changed.notify_all();
    until([] { return releases[3] == 1; });
    assert(admitted.size() == 2 && !gFirstBudgetWaiter && gLastBudgetLink == &gFirstBudgetWaiter);
    assert(!gpuBudgetHasRoom());
    std::puts("Close removes a sleeping caller without submission or bypass.");
    lock.unlock();
    first.join();
    second.join();
    closing.join();

    // Two waiters, with a deadline already past. Hold both outside the
    // lock until a new-generation waiter has entered its own queue.
    live[3] = true;
    std::thread a(application, 1);
    lock.lock();
    until([] { return sleeps[1] == 2; });
    std::thread b(application, 2);
    until([] { return sleeps[2] == 3; });
    woken.clear();
    now += 9000;
    lock.unlock();
    assert(!set(1) && woken.empty() && gBudgetGeneration == gen);
    assert(!set(0) && !get());
    assert(woken == std::vector<void *>({events[1],events[2]}));
    assert(!gFirstBudgetWaiter && gLastBudgetLink == &gFirstBudgetWaiter);
    assert(!set(1) && get() == 1);
    lock.lock();
    std::thread c(application, 3);
    until([] { return sleeps[3] == 2; });
    live[2] = false;
    grants[1] = 2;
    grants[2] = 3;
    changed.notify_all();
    until([] { return releases[1] == 2 && releases[2] == 2; });
    assert(admitted == std::vector<unsigned>({1,2,1}));
    assert(events[3] == gFirstBudgetWaiter && !gpuBudgetHasRoom());
    assert(sleeps[1] == 2 && sleeps[2] == 3);
    woken.clear();
    lock.unlock();
    stopGpuBudget();
    assert(!node && !gFirstBudgetWaiter && gLastBudgetLink == &gFirstBudgetWaiter);
    assert(woken == std::vector<void *>({events[3]}));
    lock.lock();
    grants[3] = 2;
    changed.notify_all();
    lock.unlock();
    a.join(); b.join(); c.join();
    assert(!gBudgetEnabled && !gBudgetOnline);
    sysctl_req stale{nullptr,0,0};
    assert(gpuBudgetControl(nullptr,nullptr,0,&stale) == ENXIO);
    stopGpuBudget();
    bootValue = 1;
    publishGpuBudget();
    assert(get() == 1);
    gSubmitBudget.onTimeout(submit.issued);
    assert(gpuBudgetHasRoom() && !set(1) && gpuBudgetHasRoom());
    assert(!set(0) && !set(1) && !gpuBudgetHasRoom());
    stopGpuBudget();
    std::puts("PASS disable wakes every waiter, stale generation isolation, close, stop, boot override, bypass reset");
}
