// SPDX-License-Identifier: BSD-2-Clause-Patent
// Gives the memory of freed graphics buffers back on a thread of its own. WindowServer throws large pictures away while a window changes its size, and
// each time the thread that draws waited until the kernel had unwired and freed every page: 110 to 130 ms in one change to full screen (test 55,
// docs/baldur-gpu-display.md). The buffer is out of the GPU's tables and of the driver's books by then, only its pages are left.
// baldur-gpu-free=0 on the boot line or sysctl debug.baldur_gpu_free=0: as before. sysctl debug.baldur_gpu_memory tells what it did.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>

#include "GpuFree.h"
#include "NativeAdrenoMemory.h"
#include "NativeAdrenoPool.h"

extern "C" {
extern volatile uint64_t native_adreno_vm_phase_us[2][8], native_adreno_vm_kind_us[5][3];   // NativeAdrenoVm.cpp
extern volatile uint32_t native_adreno_freed_outside;                                        // NativeAdrenoPublish.cpp
extern uint64_t (*native_adreno_vm_now_us)(void);
bool baldur_gpu_free_later(NativeAdrenoSystemPages *pages);
void baldur_gpu_free_start(void);
}

namespace {

struct Item {NativeAdrenoSystemPages pages; size_t bytes;};
baldur_free::Queue<Item> gQueue;
IOLock *gLock;
int gOn = 1;
uint32_t gLater, gAtOnce;
uint64_t gLaterUs, gAtOnceUs, gLaterBytes;      // how long the pages took

uint64_t now() { return native_adreno_vm_now_us ? native_adreno_vm_now_us() : 0; }

void worker(void *, wait_result_t)
{
    IOLockLock(gLock);
    for (;;) {
        Item item;
        while (!gQueue.take(item)) IOLockSleep(gLock, &gQueue, THREAD_UNINT);
        IOLockUnlock(gLock);
        const uint64_t began = now();
        NativeAdrenoMemory::discardSystem(&item.pages);
        const uint64_t us = now() - began;
        IOLockLock(gLock);
        gQueue.done(item.bytes), ++gLater, gLaterUs += us, gLaterBytes += item.bytes;
    }
}

int memorySysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[600];
    const auto &p = native_adreno_vm_phase_us;
    const auto &k = native_adreno_vm_kind_us;
    IOLockLock(gLock);
    const uint32_t waiting = gQueue.in - gQueue.out;
    const size_t bytes = gQueue.bytes;
    IOLockUnlock(gLock);
    const int length = snprintf(text, sizeof text,
        "map %llu: us %llu %llu %llu %llu %llu, longest %llu, %llu MB; unmap %llu: us look %llu clean %llu tables %llu erase %llu rest %llu, longest %llu, %llu MB; "
        "by page %llu %llu us, whole space %llu %llu us; outside the lock %u; pages later %u %llu us %llu MB, at once %u %llu us; waiting %u, %zu MB",
        p[0][0], p[0][1], p[0][2], p[0][3], p[0][4], p[0][5], p[0][6], p[0][7] >> 20, p[1][0], p[1][1], p[1][2], p[1][3], p[1][4], p[1][5], p[1][6], p[1][7] >> 20,
        k[3][0], k[3][1], k[4][0], k[4][1], native_adreno_freed_outside, gLater, gLaterUs, gLaterBytes >> 20, gAtOnce, gAtOnceUs, waiting, bytes >> 20);
    return SYSCTL_OUT(request, text, size_t(length) + 1);
}
struct sysctl_oid gMemoryOid, gOnOid;

void add(struct sysctl_oid &oid, const char *name, int kind, void *at, int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *), const char *format, const char *what)
{
    oid.oid_parent = &sysctl__debug_children;
    oid.oid_number = OID_AUTO;
    oid.oid_kind = kind | CTLFLAG_LOCKED | CTLFLAG_OID2;
    oid.oid_arg1 = at;
    oid.oid_name = name;
    oid.oid_handler = handler;
    oid.oid_fmt = format;
    oid.oid_descr = what;
    oid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&oid);
}

}  // namespace

// True: the thread has them, *pages is empty now. An import's pages belong to a program, which may be waiting for them: those are never kept.
bool baldur_gpu_free_later(NativeAdrenoSystemPages *pages)
{
    if (!gLock || pages->imported) return false;
    const size_t bytes = pages->backing_bytes;
    bool taken = false;
    if (__atomic_load_n(&gOn, __ATOMIC_RELAXED)) {
        IOLockLock(gLock);
        taken = gQueue.put({*pages, bytes}, bytes);
        if (taken) IOLockWakeup(gLock, &gQueue, true);
        IOLockUnlock(gLock);
    }
    if (taken) return *pages = NativeAdrenoSystemPages{}, true;
    const uint64_t began = now();
    NativeAdrenoMemory::discardSystem(pages);
    __atomic_fetch_add(&gAtOnceUs, now() - began, __ATOMIC_RELAXED), __atomic_fetch_add(&gAtOnce, 1u, __ATOMIC_RELAXED);
    return true;
}

void baldur_gpu_free_start(void)
{
    (void)PE_parse_boot_argn("baldur-gpu-free", &gOn, sizeof gOn);
    IOLock *lock = IOLockAlloc();
    if (!lock) return;
    gLock = lock;
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(worker, nullptr, &thread) != KERN_SUCCESS) {
        gLock = nullptr;
        IOLockFree(lock);
        return;
    }
    thread_deallocate(thread);
    add(gOnOid, "baldur_gpu_free", CTLTYPE_INT | CTLFLAG_RW, &gOn, sysctl_handle_int, "I", "graphics memory goes back on a thread of its own");
    add(gMemoryOid, "baldur_gpu_memory", CTLTYPE_STRING | CTLFLAG_RD, nullptr, memorySysctl, "A", "what mapping and freeing graphics memory cost (package/adreno840/GpuFree.cpp)");
    IOLog("BALDUR GpuFree: %s\n", gOn ? "pages go back on a thread of their own" : "off");
}
