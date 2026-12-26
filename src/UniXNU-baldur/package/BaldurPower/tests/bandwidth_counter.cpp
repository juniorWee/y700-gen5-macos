// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: scripts/run-host-tests.sh bandwidth_counter
#include <cstdio>
#include <cstdlib>
#include "../BandwidthCounter.h"
#include "../MemoryPolicy.h"
using namespace baldur_bandwidth;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// A counter of so many bits with something else above them, as the tablet's register looked: 0x30000300 after 48 MiB.
static uint32_t shown(uint32_t mib, unsigned bits, bool stops, uint32_t others = 0)
{
    const uint32_t units = mib * 16 + others, full = (1u << bits) - 1;
    return 0x30000000u | (stops && units > full ? full : units & full);
}
static Field with(unsigned bits, bool stops, uint32_t others = 0)
{
    const uint32_t raw[3] = {shown(16, bits, stops, others), shown(48, bits, stops, others), shown(400, bits, stops, others)};
    return judge(raw);
}

int main()
{
    static_assert(kUnknown == baldur_memory::kUnknown);
    // the 18 logs: every value the register can have had, and what the old arithmetic made of it
    for (uint32_t raw = 0x30000300; raw <= 0x3000030f; ++raw) {
        CHECK(raw / 16 == 50331696);
        CHECK(fits(raw & kNarrowMask, 48) && fits(raw & kWideMask, 48));
        CHECK(!fits(raw, 48));
    }
    CHECK(rate(0x30000300 & kNarrowMask, 30533) == 31649);      // 48 MiB in 1590 us, by its own timer

    // how wide it is
    for (unsigned bits = 13; bits <= 28; ++bits) CHECK(with(bits, false) == Field::wide && with(bits, false, 40) == Field::wide);
    CHECK(with(12, false) == Field::narrow && with(12, true) == Field::narrow && with(12, false, 200) == Field::narrow && with(12, true, 200) == Field::narrow);
    CHECK(with(11, false) == Field::narrow);                    // 16 and 48 MiB fit, 400 do not: never taken for wide
    CHECK(with(9, false) == Field::unusable && with(9, true) == Field::unusable);
    const uint32_t still[3] = {0, 0, 0}, ones[3] = {~0u, ~0u, ~0u}, same[3] = {0x30000300, 0x30000300, 0x30000300};
    CHECK(judge(still) == Field::unusable && judge(ones) == Field::unusable && judge(same) == Field::unusable);     // it does not follow what is read
    const uint32_t cached[3] = {11 * 16, 43 * 16, 360 * 16};    // the system cache answers some of it
    CHECK(judge(cached) == Field::wide);
    CHECK(!fits(kNarrowMask, 400) && fits(400 * 16, 400));      // a full narrow register is not 400 MiB

    // the average between two looks
    const uint32_t ms = 19200;
    CHECK(average(0x30000000 | 1600, 20 * ms, 20 * ms) == 5242);                // 100 MiB in 20 ms
    CHECK(average(1600, 20 * ms, 25 * ms) == 5242);             // a window ended 20 ms ago: the count is no older than that
    CHECK(average(1600, 40 * ms, 20 * ms) == 5242);             // clearing it does not turn back the timer
    CHECK(average(1600, 0xabc00000 | 20 * ms, 20 * ms) == 5242);                // whatever stands above the timer's 20 bits
    CHECK(average(1, 1000, 20 * ms) == kUnknown && average(1, 20 * ms, 0) == kUnknown);
    CHECK(average(0, 20 * ms, 20 * ms) == 0);
    CHECK(average(kWideMask, 1920, 1920) != kUnknown);
    CHECK(average(54 * 85 * 16, 54 * ms, 54 * ms) == 89128);    // 85 MiB a millisecond for a whole long window: nothing overflows

    // the counter's own windows, when it only has 12 bits: they hold more than the memory can carry
    CHECK(kShortWindow == 2 * ms && rate(kNarrowMask, kShortWindow) > 5333 * 16);
    const uint32_t most[4] = {0, 0x30000010, 0, 0x30000400};
    CHECK(highest(most) == rate(0x400, kShortWindow) && highest(most) == 33554);
    const uint32_t none[4] = {};
    CHECK(highest(none) == 0);
    CHECK(agrees(33554, 31649) && agrees(31649, 31649) && !agrees(0, 31649) && !agrees(kUnknown, 31649) && !agrees(15000, 31649) && !agrees(134000, 31649));

    // what it is for: several cores at full load ask for the top rung as soon as the traffic is known (mode 2 stood at 46.6 GB/s against 69.1)
    baldur_memory::Look load = {{3628, 1000}, {1000, 100}, kUnknown, true, false, false, false};
    baldur_memory::Governor blind, seeing;
    CHECK(blind.next(load) == 6);
    load.bandwidth = average(46 * 20 * 16, 20 * ms, 20 * ms);
    CHECK(load.bandwidth > 40000 && load.bandwidth < 50000 && seeing.next(load) == baldur_memory::kTop);
    std::puts("bandwidth_counter: ok");
}
