// SPDX-License-Identifier: BSD-2-Clause-Patent
// The landscape display on the upright panel: the boot argument, the threads that turn a frame, the buffer for frames that need drawing
// before they can be turned (scaled, letterboxed or half-float ones). See PanelTurn.h.
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "PanelTurn.h"

extern "C" void flush_dcache64(uint64_t addr, unsigned count, int phys);
extern "C" void *baldur_scan_begin(void);         // PanelScan.cpp: a buffer that is not being shown; nullptr: only the one
extern "C" void baldur_scan_end(bool drawn);
extern "C" const volatile void *baldur_scan_picture(void);
extern "C" void baldur_scan_wait(void);              // until the last buffer handed over is being shown
extern "C" bool baldur_screen_lit(void) __attribute__((weak_import));
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor);

namespace {

constexpr unsigned kHelpers = 3;   // besides the display's own thread

IOLock *gLock;
IOLock *gFrame;             // one picture at a time: a frame of macOS's or the shown one turned over
uint32_t gTurn = 1;         // 1: not read yet
bool gBySensor = true;
uint32_t gSensed;           // how the tablet is held, also while that is not followed
uint64_t gPanelStride, gPanelBytes;     // gFrame: of the last frame
baldur_turn::Job gJob;
baldur_turn::Spin gSpin;
bool gSpins;                // gLock: the bands are gSpin's, not gJob's
bool gStale;                // gLock: the picture was drawn by the GPU, what the caches hold of it is old
uint32_t gRound, gBands;    // gLock
uint64_t gNext;             // round << 32 | next band
uint32_t gDone;
unsigned gThreads;
void *gCanvas;
uint64_t gCanvasBytes;

void finished(uint32_t count)
{
    __asm__ volatile("dsb sy" ::: "memory");   // this processor's panel writes are out before the frame counts as shown
    if (__atomic_add_fetch(&gDone, 1u, __ATOMIC_ACQ_REL) == count) {
        IOLockLock(gLock);
        IOLockWakeup(gLock, &gDone, true);
        IOLockUnlock(gLock);
    }
}

// Draws bands of the given round until none is left. Whoever finishes the last one wakes the display's thread.
void draw(const baldur_turn::Job &job, const baldur_turn::Spin *spin, bool stale, uint32_t round, uint32_t count)
{
    for (;;) {
        uint64_t next = __atomic_load_n(&gNext, __ATOMIC_ACQUIRE);
        if (uint32_t(next >> 32) != round || uint32_t(next) >= count) return;
        if (!__atomic_compare_exchange_n(&gNext, &next, next + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        if (spin) {
            baldur_turn::spinBand(*spin, uint32_t(next));
            finished(count);
            continue;
        }
        const uint32_t size = baldur_turn::bandRows(job), beside = job.large ? baldur_turn::kBeside : 0;
        const uint32_t start = uint32_t(next) * size, y = start > beside ? start - beside : 0;
        const uint32_t end = job.height - start > size + beside ? start + size + beside : job.height;
        if (stale) flush_dcache64(reinterpret_cast<uint64_t>(job.picture + uint64_t(y) * job.pictureStride), unsigned((end - y) * job.pictureStride), 0);
        if (job.large) baldur_turn::largeBand(job, uint32_t(next));
        else baldur_turn::band(job, uint32_t(next));
        finished(count);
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
        const bool stale = gStale, spins = gSpins;
        const baldur_turn::Spin spin = gSpin;
        IOLockUnlock(gLock);
        draw(job, spins ? &spin : nullptr, stale, seen, count);
        IOLockLock(gLock);
    }
}

// One picture by all threads. gFrame is held.
void share(const baldur_turn::Job &job, const baldur_turn::Spin *spin, bool stale, uint32_t count)
{
    IOLockLock(gLock);
    gJob = job;
    gSpins = spin != nullptr;
    if (spin) gSpin = *spin;
    gBands = count;
    gStale = stale;
    const uint32_t round = ++gRound;
    __atomic_store_n(&gDone, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gNext, uint64_t(round) << 32, __ATOMIC_RELEASE);
    if (gThreads) IOLockWakeup(gLock, &gRound, false);
    IOLockUnlock(gLock);
    draw(job, spin, stale, round, count);
    IOLockLock(gLock);
    while (__atomic_load_n(&gDone, __ATOMIC_ACQUIRE) < count) IOLockSleep(gLock, &gDone, THREAD_UNINT);
    IOLockUnlock(gLock);
}

constexpr uint32_t kSpinMs = 420;

// What is shown turns round to the other way up. gFrame is held: macOS's next picture waits for the end. Returns the number of pictures.
uint32_t turnOver(uint32_t &milliseconds)
{
    const auto *shown = static_cast<const volatile uint8_t *>(baldur_scan_picture());
    const uint64_t rows = gPanelStride ? gPanelBytes / gPanelStride : 0, bytes = rows * gPanelStride;
    if (!shown || !bytes || !gThreads) return 0;
    // The panel's memory is slow to read: once into ordinary memory, already the other way up, which is the last picture.
    auto *old = static_cast<uint8_t *>(IOMallocAligned(vm_size_t(bytes), 16384));
    if (!old) return 0;
    baldur_turn::over(const_cast<const uint8_t *>(shown), old, bytes);
    uint32_t pictures = 0;
    uint64_t start = mach_absolute_time(), length, ns = 0;
    nanoseconds_to_absolutetime(uint64_t(kSpinMs) * 1000000, &length);
    const bool moving = !baldur_screen_lit || baldur_screen_lit();
    for (bool last = !moving; ; ) {
        auto *to = static_cast<uint8_t *>(baldur_scan_begin());
        if (!to) break;                                             // only the one buffer: macOS's next picture is the right way up
        const uint64_t gone = mach_absolute_time() - start;
        last = last || gone >= length;
        // old is upside down already, so the way goes from half a turn back to none: 1 - done turns the same way round.
        baldur_turn::Spin spin = baldur_turn::spinAt(old, to, gPanelStride, int32_t(gPanelStride / 4), int32_t(rows), last ? 0 : 1 - float(gone) / float(length));
        share(gJob, &spin, false, baldur_turn::spinBands(spin));
        baldur_scan_end(true);
        ++pictures;
        baldur_scan_wait();
        if (last) break;
    }
    absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
    milliseconds = uint32_t(ns / 1000000);
    IOFreeAligned(old, vm_size_t(bytes));
    return pictures;
}

}  // namespace

// 90 (the default) or 270: a landscape display. 0: as the panel stands.
extern "C" uint32_t baldur_panel_turn(void)
{
    uint32_t value = __atomic_load_n(&gTurn, __ATOMIC_ACQUIRE);
    if (value == 1) {
        value = 90;
        (void)PE_parse_boot_argn("baldur-rotate", &value, sizeof(value));
        if (value != 270 && value != 0) value = 90;
        uint32_t unread = 1;
        if (!__atomic_compare_exchange_n(&gTurn, &unread, value, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) value = unread;
    }
    return value;
}

// The tablet is held the other way round: 90 or 270, 0 for "the other one". What is shown is turned over at once, because macOS draws nothing
// new for it: to macOS nothing has changed. Touches follow (BaldurTouch.cpp). Takes half a second.
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor)
{
    const uint32_t now = baldur_panel_turn();
    if (fromSensor) __atomic_store_n(&gSensed, turn, __ATOMIC_RELEASE);
    if (!now || (fromSensor && !__atomic_load_n(&gBySensor, __ATOMIC_ACQUIRE))) return;
    if (!turn) turn = 360 - now;
    if ((turn != 90 && turn != 270) || !gFrame) return;
    IOLockLock(gFrame);
    if (turn != __atomic_load_n(&gTurn, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&gTurn, turn, __ATOMIC_RELEASE);
        uint32_t milliseconds = 0;
        const uint32_t pictures = turnOver(milliseconds);
        IOLog("BALDUR GopDisplay: turned by %u now, %s, %u pictures in %u ms\n", turn, fromSensor ? "as the tablet is held" : "asked for", pictures, milliseconds);
    }
    IOLockUnlock(gFrame);
}

// Off: the direction is locked. On again: at once as the tablet is held now.
extern "C" void baldur_panel_turn_by_sensor(bool on)
{
    const bool before = __atomic_exchange_n(&gBySensor, on, __ATOMIC_ACQ_REL);
    const uint32_t sensed = __atomic_load_n(&gSensed, __ATOMIC_ACQUIRE);
    if (on && !before && sensed) baldur_panel_turn_request(sensed, true);
}

// 0 (the default): the panel's own pixels, the sharpest there is. baldur-large=1: macOS draws 2280 x 1428 and everything is a third larger on
// the panel, softer.
extern "C" uint32_t baldur_panel_large(void)
{
    static uint32_t large = 2;
    uint32_t value = __atomic_load_n(&large, __ATOMIC_RELAXED);
    if (value == 2) {
        value = 0;
        (void)PE_parse_boot_argn("baldur-large", &value, sizeof(value));
        value = value && baldur_panel_turn();
        __atomic_store_n(&large, value, __ATOMIC_RELAXED);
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

namespace {

bool turnCopy(volatile void *panel, uint64_t panelBytes, uint64_t panelStride, const void *picture, uint64_t pictureBytes, uint64_t pictureStride,
              uint32_t width, uint32_t height, bool stale)
{
    void *spare = baldur_scan_begin();
    const baldur_turn::Job job = {static_cast<const uint8_t *>(picture), pictureStride,
                                  static_cast<uint8_t *>(spare ? spare : const_cast<void *>(panel)), panelStride, width, height, baldur_panel_turn(), baldur_panel_large() != 0};
    if (!baldur_turn::valid(job, pictureBytes, panelBytes)) {
        baldur_scan_end(false);
        return false;
    }
    if (!gLock) {
        gLock = IOLockAlloc();
        if (!gLock) {
            baldur_scan_end(false);
            return false;
        }
        for (unsigned i = 0; i < kHelpers; ++i) {
            thread_t thread = nullptr;
            if (kernel_thread_start(helper, nullptr, &thread) != KERN_SUCCESS) continue;
            thread_deallocate(thread);
            ++gThreads;
        }
        IOLog("BALDUR GopDisplay: landscape %ux%u, turned by %u%s for the panel, %u helper threads\n", width, height, job.turn,
              job.large ? " and enlarged by a third" : "", gThreads);
    }
    gPanelStride = panelStride;
    gPanelBytes = panelStride * baldur_turn::onPanel(width, job.large);
    share(job, nullptr, stale, baldur_turn::bands(job));
    baldur_scan_end(true);
    return true;
}

}  // namespace

// Called on the display's work loop only: one frame at a time.
extern "C" bool baldur_panel_turn_copy(volatile void *panel, uint64_t panelBytes, uint64_t panelStride, const void *picture,
                                       uint64_t pictureBytes, uint64_t pictureStride, uint32_t width, uint32_t height, bool stale)
{
    if (!gFrame) gFrame = IOLockAlloc();
    if (!gFrame) return false;
    IOLockLock(gFrame);
    const bool drawn = turnCopy(panel, panelBytes, panelStride, picture, pictureBytes, pictureStride, width, height, stale);
    IOLockUnlock(gFrame);
    return drawn;
}
