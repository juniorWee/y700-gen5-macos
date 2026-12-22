// SPDX-License-Identifier: BSD-2-Clause-Patent
// The landscape display on the upright panel: the boot argument, the threads that turn a frame, the buffer for frames that need drawing
// before they can be turned (scaled, letterboxed or half-float ones). See PanelTurn.h.
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "PanelTurn.h"

extern "C" void flush_dcache64(uint64_t addr, unsigned count, int phys);

namespace {

constexpr unsigned kHelpers = 3;   // besides the display's own thread

IOLock *gLock;
baldur_turn::Job gJob;
bool gStale;                // gLock: the picture was drawn by the GPU, what the caches hold of it is old
uint32_t gRound, gBands;    // gLock
uint64_t gNext;             // round << 32 | next band
uint32_t gDone;
unsigned gThreads;
void *gCanvas;
uint64_t gCanvasBytes;

// Draws bands of the given round until none is left. Whoever finishes the last one wakes the display's thread.
void draw(const baldur_turn::Job &job, bool stale, uint32_t round, uint32_t count)
{
    for (;;) {
        uint64_t next = __atomic_load_n(&gNext, __ATOMIC_ACQUIRE);
        if (uint32_t(next >> 32) != round || uint32_t(next) >= count) return;
        if (!__atomic_compare_exchange_n(&gNext, &next, next + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        const uint32_t y = uint32_t(next) * baldur_turn::kTile, rows = job.height - y < baldur_turn::kTile ? job.height - y : baldur_turn::kTile;
        if (stale) flush_dcache64(reinterpret_cast<uint64_t>(job.picture + uint64_t(y) * job.pictureStride), unsigned(rows * job.pictureStride), 0);
        baldur_turn::band(job, uint32_t(next));
        __asm__ volatile("dsb sy" ::: "memory");   // this processor's panel writes are out before the frame counts as shown
        if (__atomic_add_fetch(&gDone, 1u, __ATOMIC_ACQ_REL) == count) {
            IOLockLock(gLock);
            IOLockWakeup(gLock, &gDone, true);
            IOLockUnlock(gLock);
        }
    }
}

void helper(void *, wait_result_t)
{
    uint32_t seen = 0;
    IOLockLock(gLock);
    for (;;) {
        while (gRound == seen) IOLockSleep(gLock, &gRound, THREAD_UNINT);
        seen = gRound;
        const baldur_turn::Job job = gJob;
        const uint32_t count = gBands;
        const bool stale = gStale;
        IOLockUnlock(gLock);
        draw(job, stale, seen, count);
        IOLockLock(gLock);
    }
}

}  // namespace

// 90 (the default) or 270: a landscape display. 0: as the panel stands.
extern "C" uint32_t baldur_panel_turn(void)
{
    static uint32_t turn = 1;
    uint32_t value = __atomic_load_n(&turn, __ATOMIC_RELAXED);
    if (value == 1) {
        value = 90;
        (void)PE_parse_boot_argn("baldur-rotate", &value, sizeof(value));
        if (value != 270 && value != 0) value = 90;
        __atomic_store_n(&turn, value, __ATOMIC_RELAXED);
    }
    return value;
}

// Called on the display's work loop only.
extern "C" void *baldur_panel_canvas(uint64_t bytes)
{
    if (!bytes || bytes > (128ull << 20)) return nullptr;
    if (gCanvas && gCanvasBytes < bytes) {
        IOFreeAligned(gCanvas, vm_size_t(gCanvasBytes));
        gCanvas = nullptr;
    }
    if (!gCanvas) {
        gCanvas = IOMallocAligned(vm_size_t(bytes), 16384);
        gCanvasBytes = gCanvas ? bytes : 0;
    }
    return gCanvas;
}

// Called on the display's work loop only: one frame at a time.
extern "C" bool baldur_panel_turn_copy(volatile void *panel, uint64_t panelBytes, uint64_t panelStride, const void *picture,
                                       uint64_t pictureBytes, uint64_t pictureStride, uint32_t width, uint32_t height, bool stale)
{
    const baldur_turn::Job job = {static_cast<const uint8_t *>(picture), pictureStride,
                                  static_cast<uint8_t *>(const_cast<void *>(panel)), panelStride, width, height, baldur_panel_turn()};
    if (!baldur_turn::valid(job, pictureBytes, panelBytes)) return false;
    if (!gLock) {
        gLock = IOLockAlloc();
        if (!gLock) return false;
        for (unsigned i = 0; i < kHelpers; ++i) {
            thread_t thread = nullptr;
            if (kernel_thread_start(helper, nullptr, &thread) != KERN_SUCCESS) continue;
            thread_deallocate(thread);
            ++gThreads;
        }
        IOLog("BALDUR GopDisplay: landscape %ux%u, turned by %u for the panel, %u helper threads\n", width, height, job.turn, gThreads);
    }
    const uint32_t count = baldur_turn::bands(job);
    IOLockLock(gLock);
    gJob = job;
    gBands = count;
    gStale = stale;
    const uint32_t round = ++gRound;
    __atomic_store_n(&gDone, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gNext, uint64_t(round) << 32, __ATOMIC_RELEASE);
    if (gThreads) IOLockWakeup(gLock, &gRound, false);
    IOLockUnlock(gLock);
    draw(job, stale, round, count);
    IOLockLock(gLock);
    while (__atomic_load_n(&gDone, __ATOMIC_ACQUIRE) < count) IOLockSleep(gLock, &gDone, THREAD_UNINT);
    IOLockUnlock(gLock);
    return true;
}
