// SPDX-License-Identifier: BSD-2-Clause-Patent
// The highest GPU row allowed by a temperature limit, Low Power Mode and debug.y700_gpu_cap. Startup, wake and the DCVS loop all come here.
#pragma once
#include <stdint.h>

namespace baldur_gpu_ceiling {

constexpr uint32_t userRow(uint32_t topMax, uint32_t percent, uint32_t least)
{
    if (percent > 100u) percent = 100u;
    const uint32_t row = uint32_t(uint64_t(topMax) * percent / 100u);
    return row < least ? least : row;
}

constexpr uint32_t top(uint32_t thermalTop, uint32_t topMax, uint32_t percent, uint32_t least,
                       uint32_t lpmTop, bool lpmOn)
{
    uint32_t row = thermalTop < topMax ? thermalTop : topMax;
    if (lpmOn && lpmTop < row) row = lpmTop;
    const uint32_t cap = userRow(topMax, percent, least);
    return cap < row ? cap : row;
}

constexpr uint32_t within(uint32_t level, uint32_t ceiling, uint32_t least)
{
    if (level > ceiling) level = ceiling;
    if (level < least && least <= ceiling) level = least;
    return level;
}

}  // namespace baldur_gpu_ceiling
