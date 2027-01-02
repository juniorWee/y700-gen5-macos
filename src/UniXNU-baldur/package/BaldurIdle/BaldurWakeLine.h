// SPDX-License-Identifier: BSD-2-Clause-Patent
// The wake-up that needs no core (WakeLine.h) on this tablet's registers, and what code needs that runs while everything else stands still.
#pragma once
#include "BaldurPlatform.h"
#include "PmicBus.h"
#include "WakeLine.h"

namespace baldur_wake {

// The kernel's clock is set back after a sleep and may not be read while everything stands still: only the counter.
inline uint64_t counter()
{
    uint64_t now;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(now)::"memory");
    return now;
}
inline uint64_t hertz()
{
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    return hz;
}
// A power chip's block for such code. No core stops with a command of its own under way: interrupts are off until the answer is there (PmicBus.h).
struct StillChannel : BaldurPmicChannel {
    static void microsecond() {for (const uint64_t begin = counter(); counter() - begin < hertz() / 1000000;) {}}
};

// From a thread, before anything else here; again is harmless. nullptr: usable. Else what is missing.
const char *open();
// These from any context, also with all other cores standing still. GIC: the interrupt distributor's window.
const char *arm(uint32_t seconds, bool key);        // Line::arm; nullptr: armed
bool next(uint32_t seconds);
uint32_t came();
bool disarm();
void deliver(const BaldurPlatformWindow &gic, bool on);     // the line ends this core's wait, or nobody's
bool up(const BaldurPlatformWindow &gic);
void publish();                                     // sysctl debug.baldur_wake_line, the test

}  // namespace baldur_wake
