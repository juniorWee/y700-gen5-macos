// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the panel's scan-out needs to decide, without touching anything: which of three buffers may be drawn into, and the clock numbers.
#pragma once
#include <stdint.h>

namespace baldur_panel {

// Three buffers: one is being shown, one may have been handed to the display controller for the next refresh, one is always free. A newer
// frame takes the place of one that has not been shown yet, so nobody ever waits for the panel. "taken" says whether the controller has
// started to show what it was handed last.
struct Rotation {
    static constexpr uint32_t kNone = 3;
    uint32_t shown = 0, next = kNone;
    uint32_t held = kNone;      // the GPU may still write into it: neither drawn into nor shown until it is done
    uint32_t replaced = 0;

    void settle(bool taken)
    {
        if (next != kNone && taken) shown = next, next = kNone;
    }
    bool full() const { return held != kNone && next != kNone && held != shown && held != next; }
    uint32_t spare() const
    {
        const bool avoid = !full();
        for (uint32_t i = 0;; ++i)
            if (i != shown && i != next && (!avoid || i != held)) return i;
    }
    void hand(uint32_t buffer, bool taken)
    {
        settle(taken);
        if (next != kNone) ++replaced;
        next = buffer;
    }
};

// The display controller's core clock: a PLL of L + alpha / 65536 times 19.2 MHz, divided by (field + 1) / 2. In Hz, 0 for a source that is
// not that PLL. Linux dispcc-kaanapali.c.
constexpr uint32_t kReference = 19200000;
inline uint32_t coreClock(uint32_t config, uint32_t l, uint32_t alpha)
{
    if (((config >> 8) & 7) != 1) return 0;
    const uint32_t field = config & 0x1f, half = field ? field + 1 : 2;
    return uint32_t(((uint64_t(l & 0xffff) << 16 | (alpha & 0xffff)) * kReference * 2 / half) >> 16);
}
inline void pllFor(uint32_t hertz, uint32_t config, uint32_t &l, uint32_t &alpha)
{
    const uint32_t field = config & 0x1f, half = field ? field + 1 : 2;
    const uint64_t ratio = ((uint64_t(hertz) * half << 16) / 2 + kReference - 1) / kReference;
    l = uint32_t(ratio >> 16), alpha = uint32_t(ratio & 0xffff);
}

}  // namespace baldur_panel
