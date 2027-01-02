// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of SleepDaily.h: nights, songs and presses of the key, second by second.
#include <cstdio>
#include <cstdlib>
#include "IdlePolicy.h"
#include "SleepDaily.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_idle;

int main()
{
    {   // off: never, however long it is closed; open or busy: never either
        Daily d;
        for (int s = 0; s < 100000; ++s) CHECK(!d.due(0, true, false) && !d.due(60, false, false) && !d.due(60, true, true));
    }
    {   // a night of eight hours: the first sleep after a minute, then 45 s asleep and two awake
        Daily d;
        uint32_t awake = 0, asleep = 0, first = 0;
        for (uint32_t second = 1; second <= 8 * 3600;) {
            if (!d.due(60, true, false)) { ++second, ++awake; continue; }
            if (!first) first = second;
            d.slept(true);
            CHECK(d.resting());
            second += 45, asleep += 45;
        }
        CHECK(first == 60 && asleep > 95 * (awake - 60) / 10 && asleep * 100 / (awake + asleep) >= 95);
    }
    {   // music: the wait begins anew after each song; opened and closed again, too
        Daily d;
        for (int s = 0; s < 59; ++s) CHECK(!d.due(60, true, false));
        CHECK(!d.due(60, true, true));
        for (int s = 0; s < 59; ++s) CHECK(!d.due(60, true, false));
        CHECK(!d.due(60, false, false));
        for (int s = 0; s < 59; ++s) CHECK(!d.due(60, true, false));
        CHECK(d.due(60, true, false));
        d.slept(true);
        CHECK(!d.due(60, true, false) && d.due(60, true, false));
        d.slept(true);
        CHECK(!d.due(60, true, true) && !d.resting());                      // a sound in the night: the full wait again
        for (int s = 0; s < 59; ++s) CHECK(!d.due(60, true, false));
        CHECK(d.due(60, true, false));
        d.slept(false);                                                     // a core stayed busy, or the key: no breath, the full wait
        CHECK(!d.resting() && !d.due(60, true, false) && !d.due(60, true, false));
    }
    {   // the switch turned off in the middle of a row ends it
        Daily d;
        CHECK(d.due(1, true, false));
        d.slept(true);
        CHECK(!d.due(0, true, false) && !d.resting());
    }
    // The way down to the deepest state in daily use: two alarms first, a press before the alarm takes nothing away, a silent clock takes all
    uint32_t proofs = 0;
    const TestWishes all = {true, true, false};
    uint32_t n = 0;
    CHECK(!nextSleep(n++, all, proofs, false).line);
    CHECK(!nextSleep(n++, all, proofs, false).line);
    CHECK(nextSleep(n, all, proofs, false).line && !nextSleep(n, all, proofs, false).deep);
    ++n, proofs = proven(proofs, true, true, {5, 0, false});
    ++n, proofs = proven(proofs, true, true, {0, 0, false});                // the key after three seconds
    CHECK(proofs == 1 && !nextSleep(n, all, proofs, false).deep);
    ++n, proofs = proven(proofs, true, true, {5, 0, false});
    CHECK(proofs == 2 && nextSleep(n, all, proofs, false).deep);
    CHECK(!proven(9, true, true, {5, 1, false}) && !proven(9, true, true, {5, 0, true}) && !proven(9, true, false, {5, 0, false}) && !proven(9, false, true, {5, 0, false}));
    std::puts("sleep_daily: ok");
    return 0;
}
