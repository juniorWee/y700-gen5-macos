// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. load_policy.cpp -o /tmp/load_policy && /tmp/load_policy
#include <cstdio>
#include <cstdlib>
#include "../LoadPolicy.h"
using namespace baldur_load;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// A cluster whose busiest core has so many MHz of work to do per second.
struct Life {
    unsigned cluster;
    uint32_t top, level;
    Governor governor;
    uint32_t step(uint32_t work, uint32_t limit, bool lit = true, bool touched = false, bool moving = false)
    {
        const uint32_t mhz = kShape[cluster].mhz(level);
        const uint32_t busy = work >= mhz ? 1000 : work * 1000 / mhz;
        return level = governor.next(kShape[cluster], level, {top, limit, busy, lit, touched, moving});
    }
};

int main()
{
    // the line is not above the measured clocks, and level() undoes mhz()
    const struct { unsigned cluster; uint32_t level, mhz; } seen[] = {{0, 9, 1440}, {0, 21, 2899}, {0, 27, 3628}, {1, 8, 1745}, {1, 16, 3126}, {1, 20, 3853}, {1, 26, 4386}};
    for (const auto &s : seen) CHECK(kShape[s.cluster].mhz(s.level) <= s.mhz);
    for (unsigned c = 0; c < 2; ++c)
        for (uint32_t l = 1; l <= 27; ++l) CHECK(kShape[c].level(kShape[c].mhz(l)) == l);

    CHECK(busyOf(0, 0, 100) == 1000 && busyOf(0, 100, 100) == 0 && busyOf(0, 130, 100) == 0 && busyOf(50, 20, 100) == 1000 && busyOf(0, 25, 100) == 750 && busyOf(0, 1, 0) == 0);

    // nothing to do: down after the patience, to the least level, and not below
    Life a{0, 27, 27, {}};
    for (uint32_t n = 1; n < kPatience; ++n) CHECK(a.step(0, 27) == 27);
    CHECK(a.step(0, 27) == 8);
    for (int n = 0; n < 50; ++n) CHECK(a.step(0, 27) == 8);
    // a lot to do: at the top with the next look, although the first look cannot say how much
    CHECK(a.step(3000, 27) == 27);
    // a steady load settles where it leaves room, and stays there
    for (int n = 0; n < 60; ++n) a.step(1500, 27);
    const uint32_t settled = a.level;
    CHECK(settled > 8 && settled < 20 && 1500 * 1000 / kShape[0].mhz(settled) <= kComfort + 40);
    for (int n = 0; n < 60; ++n) CHECK(a.step(1500, 27) == settled);
    // one quiet look in a busy time changes nothing
    a.step(0, 27);
    CHECK(a.level == settled && a.step(1500, 27) == settled);

    // a finger: high at once and for as long as it counts; pictures that move: in the middle
    Life b{1, 26, 7, {}};
    CHECK(b.step(0, 26, true, true) == 20);
    for (int n = 0; n < 20; ++n) CHECK(b.step(0, 26, true, true) == 20);
    for (int n = 0; n < 20; ++n) b.step(0, 26, true, false, true);
    CHECK(b.level == 15);
    for (int n = 0; n < 20; ++n) b.step(0, 26, false);
    CHECK(b.level == 5);

    // temperature wins over everything, at once
    CHECK(b.step(9000, 26) == 26 && b.step(9000, 11) == 11 && b.step(9000, 11, true, true) == 11 && b.step(9000, 0) == 1);
    // no load, limit or level leaves the range
    for (uint32_t limit = 0; limit <= 27; ++limit)
        for (uint32_t work = 0; work < 5000; work += 97)
            for (int bits = 0; bits < 8; ++bits) {
                Life c{0, 27, 1 + work % 27, {}};
                for (int n = 0; n < 7; ++n) {
                    const uint32_t level = c.step(work, limit, bits & 1, bits & 2, bits & 4);
                    CHECK(level >= 1 && level <= (limit ? limit : 1));
                }
            }
    {   // the floors: 1 keeps less, 2 hardly anything; a busy core is still served
        Look still{27, 27, 50, true, false, false};
        CHECK(baldur_load::least(still) == 27 * 30 / 100);
        still.floors = 1;
        CHECK(baldur_load::least(still) == 27 * 15 / 100);
        still.floors = 2;
        CHECK(baldur_load::least(still) == 1);
        Look moving{27, 27, 50, true, false, true};
        moving.floors = 1;
        CHECK(baldur_load::least(moving) == 27 * 30 / 100);
        Look touched{27, 27, 50, true, true, true};
        touched.floors = 1;
        CHECK(baldur_load::least(touched) == 27 * 50 / 100);
        Governor g;
        Look busy{27, 27, 950, true, false, false};
        busy.floors = 2;
        CHECK(g.next(baldur_load::kShape[0], 1, busy) == 27);
    }
    // the boost: a finger or pictures take the limit at once, nothing else changes
    {
        Life c{1, 26, 5, {}};
        Look l{26, 20, 100, true, true, false, true};
        CHECK(c.governor.next(kShape[1], c.level, l) == 20);
        l.touched = false, l.moving = true;
        CHECK(c.governor.next(kShape[1], 20, l) == 20);
        l.moving = false;
        for (int n = 0; n < 7; ++n) c.level = c.governor.next(kShape[1], c.level, l);
        CHECK(c.level < 20);                 // back down once nothing moves
        l.lit = false, l.touched = true;
        for (int n = 0; n < 7; ++n) c.level = c.governor.next(kShape[1], c.level, l);
        CHECK(c.level <= 26 * 20 / 100 + 1);   // the panel off: no boost
    }
    std::puts("ok");
}
