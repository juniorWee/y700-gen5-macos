// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// How the monitor's copy thread waits, with baldur-dp-wait=2: asleep, until the GPU's interrupt and until the monitor's next refresh. Without the word
// (or =1) it asks: every 50 us for 2 ms and then every millisecond for the GPU; for the refresh every 100 us and then every 500 us, both with
// IODelay, that is with a processor going round in circles for up to a whole refresh, each picture.
//
// The GPU raises an interrupt with every fence it writes; gpuIrq (package/adreno840/IcelandGpuPower.cpp) wakes everybody who waits for one.
// The display controller's interrupt is not connected to anything on this tablet, for the panel neither: PanelScan.cpp takes the time of a refresh from the
// line counter, and so does this. The counter says how far the picture under way is, a timer does the rest.
//
// Logic only: Io is BaldurDpDisplay.cpp's, or tests/wait.cpp's with a clock of its own. Times are nanoseconds.
#include <stdint.h>

namespace baldur_dp_wait {

constexpr uint64_t kUs = 1000, kMs = 1000000;
constexpr uint64_t kGpuMost = 400 * kMs, kRefreshMost = 42 * kMs;   // then the picture goes on without: as long as the loops of baldur-dp-wait=1
constexpr uint64_t kGpuLook = 2 * kMs;                              // should an interrupt get lost
constexpr uint64_t kNap = 250 * kUs;                                // where the line counter is of no use
constexpr uint64_t kFresh = 2 * kMs;                                // so soon after a refresh the controller may still be about to take the picture
constexpr uint64_t kAfter = 100 * kUs;                              // past the refresh: the controller has taken it by then

struct Counts {                                                     // since the last line in the log; no initial values, see BaldurDpDisplay
    uint32_t gpuSleeps, gpuMissed;                                  // gpuMissed: the picture was finished, but the clock ended the sleep, not an interrupt
    uint32_t naps, pictures, second, lateMost;                      // second: not shown at the first refresh after it was handed over
    uint64_t lateSum;                                               // us from the refresh to the thread being awake
    bool counterStands;                                             // the line counter was caught not moving: only naps from then on
};

enum Gpu {kDone, kLate, kNoInterrupts};

// Io: now(); done() the fences are passed; expect(until) from here on an interrupt or that time ends the next sleep(), false: there are none;
// cancel() no sleep() follows expect(); sleep() true: an interrupt ended it.
template <class Io> Gpu forGpu(Io &io, Counts &n)
{
    if (io.done()) return kDone;
    const uint64_t end = io.now() + kGpuMost;
    for (bool clock = false;;) {
        const uint64_t now = io.now();
        if (now >= end) return kLate;
        if (!io.expect(end - now < kGpuLook ? end : now + kGpuLook)) return kNoInterrupts;
        if (io.done()) {                                            // after expect(), or an interrupt between the look and the sleep would be lost
            io.cancel();
            n.gpuMissed += clock;
            return kDone;
        }
        ++n.gpuSleeps;
        clock = !io.sleep();
    }
}

// Io: now(); shown() the controller has taken the picture, or there is no monitor any more; place(&since, &left) from the last refresh and to the next,
// false: not known; nap(until).
template <class Io> bool forRefresh(Io &io, Counts &n)
{
    const uint64_t end = io.now() + kRefreshMost;
    unsigned refreshes = 0;
    uint64_t before = 0;                                            // where the picture under way was when the last long sleep began; 0: it was none
    for (;;) {
        const bool shown = io.shown();
        const uint64_t now = io.now();
        uint64_t since = 0, left = 0;
        const bool known = !n.counterStands && io.place(&since, &left);
        if (shown) {
            ++n.pictures;
            n.second += refreshes > 1;
            if (known && refreshes) {
                const uint32_t us = uint32_t(since / kUs);
                n.lateSum += us;
                if (us > n.lateMost) n.lateMost = us;
            }
            return true;
        }
        if (now >= end) return false;
        if (known && before && since >= before) n.counterStands = true;     // slept past a refresh, and the counter says there was none
        const bool wait = known && !n.counterStands && since >= kFresh;
        const uint64_t until = now + (wait ? left + kAfter : kNap);
        before = wait ? since : 0;
        refreshes += wait;
        ++n.naps;
        io.nap(until < end ? until : end);
    }
}

}  // namespace baldur_dp_wait
