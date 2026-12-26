// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the bandwidth counter at the memory says (qcom,bwmon-ddr, "BWMON v5"). Nothing here touches hardware (tests/bandwidth_counter.cpp).
// Its byte register held 0x30000300 to 0x3000030f after 48 MiB had been read, in every start: 768 units of 64 KiB, exactly right, below upper bits
// that are something else. Linux's icc-bwmon.c uses 12 bits of the counter's fields and 20 of its window. 12 bits are full at 256 MiB, which is 3 ms
// at the memory's highest clock, so whether the byte register is wider decides how it can be used: three known reads tell.
#pragma once
#include <stdint.h>

namespace baldur_bandwidth {

constexpr uint32_t kUnknown = ~0u;
constexpr uint32_t kNarrowMask = 0xfff, kWideMask = 0x0fffffff;                 // 64 KiB each; bits 28 and 29 were set without a meaning for us
constexpr uint32_t kTimerMask = 0xfffff;
constexpr uint32_t kLongWindow = 0xfffff, kShortWindow = 38400;                 // 54.6 and 2 ms of the counter's 19.2 MHz
constexpr uint32_t kTries[3] = {16, 48, 400};                                   // MiB read at the start; the last does not fit into 12 bits

enum class Field {
    unusable,
    narrow,                                                                     // 12 bits: the highest of the counter's own short windows is taken
    wide,                                                                       // the average since the last look is taken
};

// Did it count what was read? The whole system runs meanwhile, so somewhat more is right as well; a little less too, the system cache may serve some.
constexpr bool fits(uint32_t units, uint32_t mib)
{
    const uint32_t due = mib * 16;
    return units + due / 10 + 6 * 16 >= due && units <= due + due / 4 + 16 * 16;
}

constexpr Field judge(const uint32_t (&raw)[3])
{
    if (fits(raw[0] & kWideMask, kTries[0]) && fits(raw[1] & kWideMask, kTries[1]) && fits(raw[2] & kWideMask, kTries[2])) return Field::wide;
    if (fits(raw[0] & kNarrowMask, kTries[0]) && fits(raw[1] & kNarrowMask, kTries[1])) return Field::narrow;
    return Field::unusable;
}

// MB/s of so many units in so many ticks of 19.2 MHz; kUnknown for less than a tenth of a millisecond.
constexpr uint32_t rate(uint32_t units, uint32_t ticks)
{
    return ticks < 1920 ? kUnknown : uint32_t(uint64_t(units) * 65536 * 192 / (uint64_t(ticks) * 10));
}

// The window starts anew by itself. The count is as old as the last look or, where a window ended since then, as that window.
constexpr uint32_t average(uint32_t raw, uint32_t timer, uint64_t sinceLook)
{
    const uint32_t ticks = timer & kTimerMask;
    return rate(raw & kWideMask, sinceLook < ticks ? uint32_t(sinceLook) : ticks);
}

// Of the counter's four registers with the most that one short window held, one for each of its zones.
constexpr uint32_t highest(const uint32_t (&most)[4])
{
    uint32_t units = 0;
    for (const uint32_t m : most)
        if ((m & kNarrowMask) > units) units = m & kNarrowMask;
    return rate(units, kShortWindow);
}

// The short windows against a read whose speed is known. The fastest window lies above the average, but not at a multiple of it.
constexpr bool agrees(uint32_t highest, uint32_t known) { return highest != kUnknown && highest >= known / 4 * 3 && highest <= known / 2 * 5 + 2000; }

}  // namespace baldur_bandwidth
