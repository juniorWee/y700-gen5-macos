// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// When macOS is told of a refresh of the monitor. Until kernel 146 that was a timer that started at some moment and then went by itself: never at the
// monitor's own refresh, and slowly wandering against it. macOS starts a picture when it is told and wants it finished before the next; told at the wrong
// moment, a finished picture misses a refresh by a little, again and again, and a moving window jerks although nothing was too slow.
// Now the timer is set anew each time from the controller's line counter (BaldurDpScan.h's place()), as PanelScan.cpp does it for the panel.
//
// Logic only, tests/clock.cpp has a clock of its own. Every time is in the same unit; the callers use mach ticks.
#include <stdint.h>

namespace baldur_dp_clock {

struct Next {
    uint64_t told;                                                  // the refresh macOS hears of now
    uint64_t wake;                                                  // when to wake up for the one after it
    uint64_t off;                                                   // how far from the monitor's refresh the timer came
};

// The timer went off at now, wanted for planned. since and left: from the monitor's last refresh and to its next one; known: the counter can be used.
// A timer that is up to half a refresh early means the refresh that comes, else the one that was. No refresh is told twice: before is the last one told.
inline Next next(uint64_t now, uint64_t planned, uint64_t interval, bool known, uint64_t since, uint64_t left, uint64_t before)
{
    Next n = {now, planned + interval, 0};
    if (known && since <= now && since + left >= interval / 2 && since + left <= 2 * interval) {
        const bool early = left < since && left < interval / 2;
        n.told = early ? now + left : now - since;
        n.off = early ? left : since;
        if (before && n.told < before + interval / 2) n.told = before + interval;   // the same one again: the counter and the clock differ by a few lines
        n.wake = (early ? now + left : now - since) + interval;
    }
    if (n.wake <= now) n.wake = now + interval;                     // the work loop was busy for longer than a refresh
    return n;
}
// The first one: the monitor's next refresh.
inline uint64_t first(uint64_t now, uint64_t interval, bool known, uint64_t left)
{
    return known && left && left <= interval ? now + left : now + interval;
}

}  // namespace baldur_dp_clock
