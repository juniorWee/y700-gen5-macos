// SPDX-License-Identifier: BSD-2-Clause-Patent
// The refreshes macOS is told of (BaldurDpClock.h) against a monitor with a rate of its own. tests/run.sh builds and runs it.
#include "../BaldurDpClock.h"
#include <cstdio>
#include <cstdlib>
#include <random>

using namespace baldur_dp_clock;
#define CHECK(x) do {if (!(x)) {std::printf("clock.cpp:%d: %s\n", __LINE__, #x); std::exit(1);}} while (0)

namespace {

// real: the monitor's period; interval: what its mode says; phase: where its refreshes lie; jitter: how late a timer may come; known: the counter works.
struct Seen {uint64_t worst, told, doubled, skipped;};
Seen run(double real, uint64_t interval, double phase, uint64_t jitter, bool known, unsigned seconds)
{
    std::mt19937_64 random(7);
    uint64_t now = 1000000000, before = 0;
    const uint64_t end = now + seconds * 1000000000ull, settled = now + 100000000;
    const auto since = [&](uint64_t t) {const double at = (double(t) - phase) / real; return uint64_t((at - uint64_t(at)) * real);};
    uint64_t wake = first(now, interval, known, uint64_t(real) - since(now));
    Seen s = {};
    while (wake < end) {
        CHECK(wake > now);
        now = wake + (jitter ? random() % jitter : 0);
        const uint64_t past = since(now);
        const Next n = next(now, wake, interval, known, past, uint64_t(real) - past, before);
        const uint64_t at = since(n.told), off = at < uint64_t(real) / 2 ? at : uint64_t(real) - at;
        if (now > settled) {
            if (off > s.worst) s.worst = off;
            ++s.told;
            if (n.told < before + interval / 2) ++s.doubled;
            if (n.told > before + interval * 3 / 2) ++s.skipped;
        }
        before = n.told, wake = n.wake;
    }
    return s;
}

}

int main()
{
    // a monitor at 59.94 Hz whose mode says 60, one that says what it does, one at 120; wherever its refreshes lie
    for (double real : {16683350.0, 16666667.0, 16650000.0, 8333333.0})
        for (double phase = 0; phase < real; phase += real / 7) {
            const uint64_t interval = real > 10e6 ? 16666667 : 8333333;
            const Seen s = run(real, interval, phase, 400000, true, 60);
            CHECK(s.worst < 60000);                                 // under 0.06 ms from the monitor's own refresh, always
            CHECK(!s.doubled && !s.skipped);
            CHECK(s.told > 59.8e9 / real && s.told < 60.1e9 / real);
        }
    // without the counter as before: the timer keeps its own time and wanders through the whole refresh
    const Seen old = run(16683350.0, 16666667, 5e6, 400000, false, 60);
    CHECK(old.worst > 8000000 && !old.doubled && old.told > 3580);
    // late by several refreshes: the last one is told, the next wake lies ahead
    Next n = next(100000000, 60000000, 16666667, true, 3000000, 13666667, 43000000);
    CHECK(n.told == 97000000 && n.wake == 113666667 && n.off == 3000000);
    n = next(100000000, 60000000, 16666667, false, 0, 0, 43000000);
    CHECK(n.told == 100000000 && n.wake > 100000000);
    // early: the refresh that comes, once
    n = next(100000000, 100000000, 16666667, true, 16600000, 66667, 83400000);
    CHECK(n.told == 100066667 && n.wake == 116733334);
    // a counter that makes no sense changes nothing
    for (uint64_t strange : {0ull, 100000000000ull}) {
        n = next(100000000, 99900000, 16666667, true, strange, strange, 83000000);
        CHECK(n.told == 100000000 && n.wake == 116566667);
    }
    CHECK(first(1000, 16666667, true, 500) == 1500 && first(1000, 16666667, true, 0) == 16667667 && first(1000, 16666667, false, 500) == 16667667);
    std::puts("clock: all passed");
}
