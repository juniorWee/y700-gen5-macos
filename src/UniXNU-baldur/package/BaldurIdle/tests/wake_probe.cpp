// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of WakeProbe.h: a restart only where it was asked for, and only after a real sleep.
#include <cstdio>
#include <cstdlib>
#include "WakeProbe.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_probe;

int main()
{
    constexpr uint64_t hz = 19200000;
    for (uint32_t asked = None; asked <= Points; ++asked) {
        Probe probe;
        probe.asked = asked;
        for (uint32_t p = None; p <= Points; ++p) CHECK(!probe.at(Point(p)));                               // not before a sleep
        CHECK(!probe.returned(0, hz) && !probe.returned(4 * hz - 1, hz));                                   // too short
        for (uint32_t p = None; p <= Points; ++p) CHECK(!probe.at(Point(p)));
        CHECK(probe.returned(8 * hz, hz) == (asked == Returned));
        for (uint32_t p = None; p <= Points; ++p) CHECK(probe.at(Point(p)) == (asked != None && asked == p));
        CHECK(!probe.returned(hz / 1000, hz));                                                              // a short one after it takes it back
        for (uint32_t p = None; p <= Points; ++p) CHECK(!probe.at(Point(p)));
    }
    std::puts("wake probe: good");
}
