// SPDX-License-Identifier: BSD-2-Clause-Patent
// Brightness code <-> luminance of the TB323FU's panel, in nits as signed 16.16 numbers, the unit macOS uses.
//
// The points are the ones Android's display service uses on this tablet (dumpsys display, mRawBacklight and mRawNits; code =
// backlight * 4095, the value the aw99706a driver writes). They hold for an LED current of 28.0 mA in register 0x02, which is what UEFI
// leaves. Android's list goes on to 800 nits at 4095, but only for a limited time and with its own temperature control.
#ifndef BALDUR_PANEL_CURVE_H
#define BALDUR_PANEL_CURVE_H
#include <stdint.h>

namespace baldur_panel {

struct Point {uint16_t code, nits;};
constexpr Point kPoints[] = {
    {48, 8}, {145, 30}, {339, 70}, {500, 100}, {597, 120}, {758, 150}, {903, 180},
    {1064, 210}, {1370, 270}, {1725, 340}, {2144, 420}, {2451, 480}, {2805, 550}, {3063, 600}, {4095, 800},
};
constexpr unsigned kPointCount = sizeof kPoints / sizeof kPoints[0];

// Lowest: the darkest point of Android's table, 8 nits, dim but readable; it is the bottom of the slider, and what "off" becomes.
// Highest: Android goes up to 3063 (600 nits) and falls back to 2858 when the tablet is hot. The same here, by the battery's temperature: 0x0bff
// (601 nits) and 0x0aff (552). Both have all lower bits set, so that not even a code of which only one half has been written is above them.
constexpr uint32_t kMinCode = 48, kMaxCode = 0x0bff, kWarmCode = 0x0aff;
static_assert((kMaxCode & 0xff) == 0xff && kMaxCode <= 3063 + 8 && (kWarmCode & 0xff) == 0xff && kWarmCode <= 2858, "the upper limits");
constexpr int kWarm = 400, kCoolAgain = 385;                        // 0.1 C
constexpr bool isWarm(bool before, int temperature)                 // no believable temperature counts as warm
{
    return temperature < -200 || temperature > 900 || temperature >= (before ? kCoolAgain : kWarm);
}

constexpr int32_t nitsForCode(uint32_t code)
{
    if (code <= kPoints[0].code) return static_cast<int32_t>(kPoints[0].nits) << 16;
    for (unsigned i = 1; i < kPointCount; ++i) {
        const Point &a = kPoints[i - 1], &b = kPoints[i];
        if (code <= b.code)
            return static_cast<int32_t>((static_cast<uint64_t>(a.nits) << 16) +
                                        ((static_cast<uint64_t>(b.nits - a.nits) << 16) * (code - a.code) + (b.code - a.code) / 2) / (b.code - a.code));
    }
    return static_cast<int32_t>(kPoints[kPointCount - 1].nits) << 16;
}

constexpr uint32_t clampCode(uint32_t code) {return code < kMinCode ? kMinCode : code > kMaxCode ? kMaxCode : code;}

// Dark and lit again by degrees: the next code on the way. Each step is the same share of what is there, which is how the eye counts:
// from the brightest to the darkest in 16 steps.
constexpr uint32_t fadeStep(uint32_t now, uint32_t to)
{
    if (now > to) {
        const uint32_t next = now * 199 / 256;
        return next < to ? to : next;
    }
    const uint32_t next = now * 330 / 256 + 1;
    return next > to ? to : next;
}

// Zero and negative requests ("display off") give the lowest code as well: this driver never makes the screen dark.
constexpr uint32_t codeForNits(int32_t nits)
{
    if (nits <= nitsForCode(kMinCode)) return kMinCode;
    if (nits >= nitsForCode(kMaxCode)) return kMaxCode;
    uint32_t low = kMinCode, high = kMaxCode;                           // nits(low) <= nits < nits(high)
    while (high - low > 1) {
        const uint32_t middle = (low + high) / 2;
        (nitsForCode(middle) <= nits ? low : high) = middle;
    }
    return nits - nitsForCode(low) <= nitsForCode(high) - nits ? low : high;
}

constexpr uint32_t milliNits(int32_t nits) {return static_cast<uint32_t>((static_cast<uint64_t>(static_cast<uint32_t>(nits)) * 1000 + 32768) >> 16);}

// The slider: seventeen equally spaced positions, luminance rising with the power 2.2 of the position (65536 * (i / 16) ^ 2.2).
constexpr unsigned kSteps = 17;
constexpr uint32_t kRise[kSteps] = {0, 147, 676, 1648, 3104, 5072, 7574, 10632, 14263,
                                    18482, 23303, 28740, 34803, 41504, 48854, 56861, 65536};
struct Table {int32_t nits[kSteps];};
constexpr Table sliderTable()
{
    Table t = {};
    const uint64_t low = static_cast<uint64_t>(nitsForCode(kMinCode)), high = static_cast<uint64_t>(nitsForCode(kMaxCode));
    for (unsigned i = 0; i < kSteps; ++i) t.nits[i] = static_cast<int32_t>(low + (((high - low) * kRise[i]) >> 16));
    return t;
}

}  // namespace baldur_panel
#endif
