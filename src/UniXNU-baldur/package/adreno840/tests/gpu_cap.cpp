// SPDX-License-Identifier: BSD-2-Clause-Patent
// debug.y700_gpu_cap against the real clock table: startup, sleep/wake and normal DCVS share one effective ceiling.
#include "../GpuCeiling.h"
#include "../IcelandHfi.c"
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do {if (!(x)) {std::printf("gpu_cap.cpp:%d: %s\n", __LINE__, #x); std::exit(1);}} while (0)

namespace {

uint32_t rowAtMost(uint32_t mhz, uint32_t top)
{
    uint32_t row = 1;
    while (row < top && ihf_gpu_levels[row + 1].khz <= mhz * 1000u) ++row;
    return row;
}

}  // namespace

int main()
{
    using namespace baldur_gpu_ceiling;
    constexpr uint32_t topMax = IHF_GPU_LEVELS - 1;
    constexpr uint32_t least = 5;
    const uint32_t standby = rowAtMost(342u, topMax);
    const uint32_t uiFloor = rowAtMost(646u, topMax);
    const uint32_t dragFloor = rowAtMost(902u, topMax);
    CHECK(topMax == 18 && standby == 5 && uiFloor == 11 && dragFloor == 14);
    CHECK(ihf_gpu_levels[uiFloor].khz / 1000u == 646u && ihf_gpu_levels[9].khz / 1000u == 500u);

    const auto ceiling = [&](uint32_t thermal, uint32_t percent, bool lpm = false) {
        return top(thermal, topMax, percent, least, uiFloor, lpm);
    };

    CHECK(userRow(topMax, 100, least) == 18 && userRow(topMax, 50, least) == 9);
    CHECK(userRow(topMax, 120, least) == 18 && userRow(topMax, 50, 12) == 12);
    CHECK(ceiling(18, 100) == 18 && ceiling(18, 50) == 9);
    CHECK(ceiling(7, 50) == 7 && ceiling(18, 80, true) == 11 && ceiling(7, 80, true) == 7);

    // The cap is lowered while the GPU is parked at the lowest row. Wake may raise it only to the capped row, not to the 646 MHz UI floor.
    uint32_t percent = 50, thermal = 18;
    const uint32_t wakeCeiling = ceiling(thermal, percent);
    const uint32_t wakeLevel = within(uiFloor, wakeCeiling, least);
    CHECK(wakeLevel == 9 && ihf_gpu_levels[wakeLevel].khz / 1000u == 500u);
    CHECK(wakeLevel < uiFloor && ihf_gpu_levels[uiFloor].khz / 1000u == 646u);

    // A lower thermal limit still wins after wake, in both the idle floor and the normal DCVS calculation.
    thermal = 7;
    const uint32_t hotCeiling = ceiling(thermal, percent);
    CHECK(hotCeiling == 7);
    CHECK(within(dragFloor, hotCeiling, least) == 7);
    CHECK(within(18, hotCeiling, least) == 7);

    // Startup is capped too, including a lowered table top where the 342 MHz standby row would otherwise sit above a 50% cap.
    CHECK(within(standby, ceiling(18, 100), least) == standby);
    constexpr uint32_t shortTop = 9;                       // 500 MHz: 50% is row 4 / 282 MHz, below the 342 MHz standby row 5
    const uint32_t shortStandby = rowAtMost(342u, shortTop);
    const uint32_t shortCeiling = top(shortTop, shortTop, 50, 1, rowAtMost(646u, shortTop), false);
    CHECK(shortStandby == 5 && shortCeiling == 4 && within(shortStandby, shortCeiling, 1) == 4);
    CHECK(top(18, 18, 50, least, uiFloor, false) == 9);
    std::puts("gpu_cap: all passed");
}
