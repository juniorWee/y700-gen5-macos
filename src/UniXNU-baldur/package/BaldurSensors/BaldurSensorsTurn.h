// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which way round the tablet is held, out of the accelerometer. Integers only, no kernel: tests/logic_host.cpp runs it.
//
// The hub reports in the panel's frame: x to the panel's right edge, y to its top edge, z out of the glass, in m/s2; at rest the edge that is
// up reads +9.8. Measured on this model under Linux by turning it by hand (joonhoekim/tb323fu-linux, 81-tb323fu-sensors.rules): upright +Y,
// then a quarter clockwise each -X, -Y, +X. A quarter clockwise puts the panel's left edge up, so left edge up is x = -9.8.
// PanelTurn.h: with turn = 90 the picture's top edge lies on the panel's left edge, with 270 on its right one. Hence x < 0 is 90, x > 0 is 270.
// MiaM1ku's port of the same tablet has it the other way round; not settled on our tablet yet, hence `flip` (docs/baldur-sensors.md).
//
// `four` (boot argument baldur-portrait=1): upright counts too, top edge up is 360 because 0 is "says nothing", bottom edge up is 180. Then the
// tablet passes a quarter turn's middle on its way, and must not go back and forth there: an edge counts only when it is clearly the upper one,
// less than 35 degrees from straight up.
#pragma once
#include <stdint.h>

namespace baldur_sensors {

class Turn {
    static constexpr int32_t kTilt = 3500;                          // mm/s2 along the panel's short side: about 21 degrees out of flat
    static constexpr int32_t kClear = 7, kThan = 5;                 // the upper edge's share against the other one's: 1.4 times, 35.5 degrees
    static constexpr int32_t kLeast = 6000, kMost = 14000;          // outside of this the tablet is shaken or falls
    static constexpr uint32_t kHoldMs = 500, kSamples = 4, kGapMs = 1000;

    uint32_t candidate_ = 0, count_ = 0;
    uint64_t since_ = 0, last_ = 0;

public:
    bool flip = false, flipUpright = false, four = false;

    // What one sample says: 90, 270, or 0 when it says nothing (flat, moving; upright unless `four`: 180 and 360).
    uint32_t held(int32_t x, int32_t y, int32_t z) const
    {
        const int32_t axes[] = {x, y, z};
        for (const int32_t v : axes) if (v < -kMost || v > kMost) return 0;
        const int32_t length = x * x + y * y + z * z;               // at most 3 * 14000 * 14000: it fits
        const int32_t ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
        if (length < kLeast * kLeast || length > kMost * kMost) return 0;
        if (four && ay >= kTilt && ay * kThan >= ax * kClear) return (y > 0) != flipUpright ? 360 : 180;
        if (ax < kTilt || (four ? ax * kThan < ay * kClear : ax < ay)) return 0;
        return (x < 0) != flip ? 90 : 270;
    }

    // The turn once it has been the same for half a second, else 0. A sample that says nothing starts the half second again.
    uint32_t sample(int32_t x, int32_t y, int32_t z, uint64_t ms)
    {
        const uint32_t now = held(x, y, z);
        if (now != candidate_ || (count_ && ms - last_ > kGapMs)) {
            candidate_ = now;
            count_ = 0;
            since_ = ms;
        }
        last_ = ms;
        if (count_ < kSamples) ++count_;
        return now && count_ >= kSamples && ms - since_ >= kHoldMs ? now : 0;
    }
    void forget() {candidate_ = count_ = 0;}
};

}  // namespace baldur_sensors
