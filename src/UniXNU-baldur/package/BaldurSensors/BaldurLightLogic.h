// SPDX-License-Identifier: BSD-2-Clause-Patent
// When macOS hears a light value (level 2), and the loop that sets the brightness itself (level 3). No kernel: tests/logic_host.cpp.
#pragma once
#include <stdint.h>

namespace baldur_light {

constexpr uint32_t kMostLux = 200000;                               // more is no light but a mistake

// The sensor hub speaks when something changes. macOS is used to a sensor that repeats itself.
class Teller {
    static constexpr uint32_t kSoonest = 100, kRepeat = 2000;
    uint32_t told_ = 0;
    uint64_t at_ = 0;
    bool any_ = false;

public:
    void forget() {any_ = false;}
    bool due(uint32_t lux, uint64_t ms)
    {
        const uint64_t passed = ms > at_ ? ms - at_ : 0;
        if (any_ && passed < (lux == told_ ? kRepeat : kSoonest)) return false;
        told_ = lux;
        at_ = ms;
        any_ = true;
        return true;
    }
};

// Level 2. macOS answers every value that is a tenth or so away from the last one with a fade of up to five seconds, and in a fade WindowServer
// hands over a picture at every refresh: with the hub's own small ups and downs that was up to 80 % of all pictures of a day at the desk, four
// processors turning 165 of them a second (docs/baldur-light.md). So a value is kept until the light has clearly been another one for a while. A
// hand that reaches for the screen darkens the sensor first: while there are fingers on the glass nothing changes, or every tap would fade.
class Calm {
    static constexpr uint32_t kBrighterMs = 1500, kDarkerMs = 3000, kTouchedMost = 20000;
    uint32_t lux_ = 0;
    uint64_t since_ = 0, first_ = 0;
    bool any_ = false, brighter_ = false;

public:
    void forget() {any_ = false;}
    // percent: how far the light may move before that is told; 0: tell everything. touched: a finger was there since the last call.
    uint32_t step(uint32_t lux, uint64_t ms, uint32_t percent, bool touched)
    {
        if (!any_ || !percent) {
            any_ = true;
            since_ = first_ = 0;
            return lux_ = lux;
        }
        const uint32_t room = static_cast<uint32_t>(uint64_t(lux_) * percent / 100) + 3;
        const bool brighter = lux > lux_;
        if ((brighter ? lux - lux_ : lux_ - lux) <= room) {
            since_ = first_ = 0;
        } else {
            if (!first_) first_ = ms ? ms : 1;
            if (!since_ || brighter != brighter_ || (touched && ms - first_ < kTouchedMost)) {
                since_ = ms ? ms : 1;
                brighter_ = brighter;
            } else if (ms - since_ >= (brighter ? kBrighterMs : kDarkerMs)) {
                lux_ = lux;
                since_ = first_ = 0;
            }
        }
        return lux_;
    }
};

// Lux and nits of Android's own automatic brightness on this tablet, up to what the panel gives without its outdoor mode.
constexpr uint32_t kCurve[][2] = {{0, 8}, {5, 8}, {15, 30}, {40, 70}, {100, 100}, {180, 120}, {400, 150}, {550, 180}, {1000, 210}, {1500, 270},
                                  {2000, 340}, {2500, 420}, {3000, 480}, {4000, 550}, {5000, 552}};
constexpr uint32_t kDarkest = 8000, kBrightest = 552000;            // millinits; BaldurBacklight's own limits

constexpr uint32_t curve(uint32_t lux)                              // millinits
{
    constexpr unsigned kPoints = sizeof kCurve / sizeof kCurve[0];
    for (unsigned i = 1; i < kPoints; ++i) {
        if (lux >= kCurve[i][0]) continue;
        const uint32_t from = kCurve[i - 1][1] * 1000, rise = kCurve[i][1] * 1000 - from;
        return from + static_cast<uint32_t>(uint64_t(rise) * (lux - kCurve[i - 1][0]) / (kCurve[i][0] - kCurve[i - 1][0]));
    }
    return kCurve[kPoints - 1][1] * 1000;
}

// Follows the light slowly. Whoever moves the slider is right: that brightness stays, and the curve is bent through it from then on.
class Loop {
    static constexpr uint32_t kBrighterMs = 2000, kDarkerMs = 3000, kStepMs = 30;
    static constexpr uint32_t kOne = 1024;                          // bend_: 1.0
    uint32_t bend_ = kOne, lux_ = 0, now_ = 0, target_ = 0, seen_ = 0;
    uint64_t since_ = 0, steppedAt_ = 0;
    bool started_ = false, brighter_ = false;

    static uint32_t limit(uint64_t v) {return v < kDarkest ? kDarkest : v > kBrightest ? kBrightest : static_cast<uint32_t>(v);}
    void aim() {target_ = limit(uint64_t(curve(lux_)) * bend_ / kOne);}

public:
    uint32_t wishes = 0;                                            // of the user
    uint32_t bend() const {return bend_;}
    bool moving() const {return started_ && now_ != target_;}
    // The screen was dark or the loop off: what it shows now is not a wish.
    void pause() {started_ = false;}

    // shown: millinits the screen has. Returns what it should have now, or 0.
    uint32_t step(uint32_t lux, uint32_t shown, uint64_t ms)
    {
        if (!started_) {
            started_ = true;
            lux_ = lux;
            now_ = seen_ = shown;
            since_ = 0;
            steppedAt_ = ms;
            aim();
        } else if (shown != seen_) {
            const uint64_t bend = uint64_t(shown) * kOne / curve(lux);
            bend_ = bend < kOne / 8 ? kOne / 8 : bend > kOne * 8 ? kOne * 8 : static_cast<uint32_t>(bend);
            ++wishes;
            lux_ = lux;
            now_ = target_ = seen_ = shown;
            since_ = 0;
            return 0;
        }
        const uint32_t room = lux_ / 5 + 3;                         // a fifth and a little: no flicker, no passing hand
        if (lux + room >= lux_ && lux <= lux_ + room) {
            since_ = 0;
        } else if (!since_ || brighter_ != (lux > lux_)) {
            since_ = ms ? ms : 1;
            brighter_ = lux > lux_;
        } else if (ms > since_ && ms - since_ >= (brighter_ ? kBrighterMs : kDarkerMs)) {
            lux_ = lux;
            since_ = 0;
            aim();
        }
        if (now_ == target_ || ms < steppedAt_ + kStepMs) return 0;
        steppedAt_ = ms;
        const uint32_t part = now_ / 50 + 300, left = target_ > now_ ? target_ - now_ : now_ - target_;     // 2 %: twice as bright in a second
        const uint32_t by = part < left ? part : left;
        now_ = target_ > now_ ? now_ + by : now_ - by;
        return now_;
    }
    // After the value of step() was set: what the backlight says it has, rounded its way.
    void set(uint32_t shown) {seen_ = shown;}
};

}  // namespace baldur_light
