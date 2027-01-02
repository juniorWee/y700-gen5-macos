// SPDX-License-Identifier: BSD-2-Clause-Patent
// Daily use: a tablet that was closed, by its power key or a cover, sleeps by itself after a while, as a Mac with its lid closed. Pure (tests/sleep_daily.cpp).
// Its drivers do not know about it (level 1), and one of them must not stand still for a minute (kUnserved in BaldurSleep.cpp), so the rest is a row
// of sleeps with a breath between them.
#pragma once
#include <stdint.h>

namespace baldur_idle {

class Daily {
    uint32_t seconds = 0;
    bool row = false;

public:
    static constexpr uint32_t kBreath = 2;      // awake between two sleeps: what waited is served, a program's sound or a press of the key is seen

    // Asked once a second. AFTER: how long it has to be closed before the first sleep, 0: it never sleeps. BUSY: something goes on that a sleep would
    // break, and the wait begins anew after it: between two songs nobody wants the sound to stop.
    bool due(uint32_t after, bool closed, bool busy)
    {
        if (!after || !closed || busy) return ended();
        return ++seconds >= (row ? kBreath : after);
    }
    // THROUGH: it ended by its limit, so the next one comes after a breath. Not so after the key, or when a core did not follow.
    void slept(bool through) { seconds = 0, row = through; }
    bool resting() const { return row; }

private:
    bool ended() { return seconds = 0, row = false; }
};

// How many sleeps in a row have shown that the power chips' clock wakes the boot core: what Step::deep below asks for. One that somebody ended by the key
// before the clock was to ring shows nothing.
struct Rang { uint32_t alarms, reserve; bool wrong; };
inline uint32_t proven(uint32_t proofs, bool line, bool slept, const Rang &rang)
{
    if (!line || !slept || rang.wrong || rang.reserve) return 0;
    return rang.alarms ? proofs + 1 : proofs;
}

}  // namespace baldur_idle
