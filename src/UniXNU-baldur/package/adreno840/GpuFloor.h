// SPDX-License-Identifier: BSD-2-Clause-Patent
// The clock the GPU does not go below while pictures move, iceland-gpu-floor=<MHz> (IcelandGpuPower.cpp; docs/performance.md): 902 MHz without the word.
// Only a clock of the table is taken; anything else leaves it at 902 and says so, for a typing error must not be a slower or a hotter tablet.
#pragma once
#include <stdint.h>

namespace baldur_floor {

constexpr uint32_t kUsual = 902;
struct Floor {uint32_t mhz; bool refused;};

// levels: the table, rows 1 to top, khz each.
template <class Level> constexpr Floor choose(bool given, uint32_t mhz, const Level *levels, uint32_t top)
{
    if (!given) return {kUsual, false};
    for (uint32_t row = 1; row <= top; ++row)
        if (levels[row].khz / 1000u == mhz) return {mhz, false};
    return {kUsual, true};
}

}  // namespace baldur_floor
