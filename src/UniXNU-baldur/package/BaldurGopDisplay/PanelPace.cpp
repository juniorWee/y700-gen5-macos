// SPDX-License-Identifier: BSD-2-Clause-Patent
// How evenly the pictures reach the panel, for a program that measures it (package/BaldurDesktop/pace/baldur-smooth.m). Only with baldur-pace=1.
// /dev/baldurpace, root only. Reading gives a line for each picture since the last read, "microseconds waited apart": when it was handed to the panel,
// how long after macOS had handed it over, whether a thread of its own turned it (baldur-turn-async); it ends when there are no more and never waits.
// "lost N" stands for pictures nobody read in time. Writing "tap X Y MS" puts a finger there (pixels of the glass: of macOS's picture unless that is
// lifted, PanelLift.h), "drag X Y X2 Y2 MS" moves it from the one place to the other and back until the time is over: BaldurTouch.cpp.
// Times only: neither what the pictures show nor where a real finger is.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/uio.h>
#include "PanelPace.h"

extern "C" bool baldur_touch_test(uint32_t x, uint32_t y, uint32_t toX, uint32_t toY, uint32_t ms) __attribute__((weak_import));
extern "C" void baldur_cpu_moved(void) __attribute__((weak_import));     // BaldurCpuFreq: the first picture after a pause

namespace {

uint32_t gWanted = ~0u;             // not read yet
baldur_pace::Ring *gRing;
IOLock *gReader;

uint64_t microseconds(uint64_t ticks)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns / 1000;
}

int paceRead(dev_t, struct uio *uio, int)
{
    int error = 0;
    IOLockLock(gReader);
    while (!error && uio_resid(uio) >= 128) {                       // two lines at most
        baldur_pace::Picture p;
        uint64_t lost = 0;
        const bool more = gRing->next(p, lost);
        char line[64];
        int length = lost ? snprintf(line, sizeof line, "lost %llu\n", lost) : 0;
        if (length) error = uiomove(line, length, uio);
        if (!more || error) break;
        length = snprintf(line, sizeof line, "%llu %u %u\n", p.us, p.waited, p.apart);
        error = uiomove(line, length, uio);
    }
    IOLockUnlock(gReader);
    return error;
}

int paceWrite(dev_t, struct uio *uio, int)
{
    char text[48];
    const user_ssize_t length = uio_resid(uio);
    uint32_t n[5];
    if (length <= 0 || length > user_ssize_t(sizeof text)) return EINVAL;
    if (const int error = uiomove(text, int(length), uio)) return error;
    if (!baldur_touch_test) return ENODEV;
    if (baldur_pace::command(text, uint32_t(length), "tap", n, 3)) return baldur_touch_test(n[0], n[1], n[0], n[1], n[2]) ? 0 : EBUSY;
    if (baldur_pace::command(text, uint32_t(length), "drag", n, 5)) return baldur_touch_test(n[0], n[1], n[2], n[3], n[4]) ? 0 : EBUSY;
    return EINVAL;
}

int paceOpen(dev_t, int, int, struct proc *) { return 0; }
int paceClose(dev_t, int, int, struct proc *) { return 0; }

const struct cdevsw kDevice = {
    .d_open = paceOpen, .d_close = paceClose, .d_read = paceRead, .d_write = paceWrite, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
    .d_reset = eno_reset, .d_ttys = nullptr, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat,
    .d_reserved_1 = nullptr, .d_reserved_2 = nullptr, .d_type = 0};

void publish(void *, wait_result_t)
{
    const int major = cdevsw_add(-1, &kDevice);
    void *node = major >= 0 ? devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "baldurpace") : nullptr;
    IOLog("BALDUR Pace: /dev/baldurpace %s\n", node ? "ready" : "failed");
    (void)thread_terminate(current_thread());
}

}  // namespace

// One caller at a time: PanelTurn.cpp's lock.
static volatile uint32_t gCount;
static uint64_t gLastShown;
extern "C" uint32_t baldur_pace_count(void) { return __atomic_load_n(&gCount, __ATOMIC_RELAXED); }

extern "C" void baldur_pace_picture(uint64_t swapped, uint64_t shown, bool apart)
{
    (void)__atomic_add_fetch(&gCount, 1, __ATOMIC_RELAXED);
    if (baldur_cpu_moved && shown > gLastShown && microseconds(shown - gLastShown) >= 100000) baldur_cpu_moved();   // an animation begins
    gLastShown = shown;
    if (gWanted == ~0u) {
        uint32_t value = 0;
        (void)PE_parse_boot_argn("baldur-pace", &value, sizeof(value));
        gWanted = value == 1;
        if (gWanted) {
            gReader = IOLockAlloc();
            gRing = static_cast<baldur_pace::Ring *>(IOMallocAligned(sizeof(baldur_pace::Ring), 64));
            thread_t thread = nullptr;
            if (gRing) __builtin_memset(gRing, 0, sizeof(*gRing));
            if (gReader && gRing && kernel_thread_start(publish, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
            else gWanted = 0;
        }
    }
    if (!gWanted) return;
    const uint64_t waited = swapped && shown > swapped ? microseconds(shown - swapped) : 0;
    gRing->add({microseconds(shown), waited > 0xffffffff ? 0xffffffff : uint32_t(waited), apart});
}
