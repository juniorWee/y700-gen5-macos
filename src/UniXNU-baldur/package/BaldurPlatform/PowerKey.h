// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a press of the power key means. Short: the screen (BaldurScreen.cpp), macOS hears nothing. Long: macOS's own power key, which opens
// its window with Restart, Sleep and Shut Down. No kernel headers: tests/power_key.cpp runs this.
//
// What loginwindow does with it depends on its preference PowerButtonSleepsSystem, which it reads at every press (package/BaldurDesktop/tune.sh
// sets it to no). No: the window comes when its key has been down for 0.35 s, 1.25 s after the finger, whether it is released afterwards or
// not. Yes, as on Apple's laptops: only after 1.5 s, 2.4 s after the finger, and released before that it puts the machine to sleep. So a longer
// report (boot argument baldur-power-report) makes sure of the window in both cases.
#pragma once
#include <stdint.h>

namespace baldur_buttons {

constexpr uint32_t kLongPressMs = 900;      // from here on it is a long press
constexpr uint32_t kReportMs = 420;         // loginwindow ignores a shorter press of a Mac's power key
constexpr uint32_t kReportMost = 3000;
constexpr uint32_t kTapMs = 60;             // short enough to be ignored, but the display wakes from it

class PowerKey {
    enum : uint8_t {Up, Held, Long, Tap} state_ = Up;
    uint64_t since_ = 0;

public:
    enum class Act : uint8_t {None, Short, Long};
    uint32_t reportMs = kReportMs;          // macOS sees a long press for at least so long

    // The debounced key at a time in ms.
    Act update(bool down, uint64_t now)
    {
        switch (state_) {
        case Up:
            if (down) state_ = Held, since_ = now;
            break;
        case Held:
            if (!down) {
                state_ = Up;
                return Act::Short;
            }
            if (now - since_ >= kLongPressMs) {
                state_ = Long, since_ = now;
                return Act::Long;
            }
            break;
        case Long:
            if (!down && now - since_ >= reportMs) state_ = Up;
            break;
        case Tap:
            if (now - since_ >= kTapMs) state_ = Up;      // a press that began meanwhile starts now
            break;
        }
        return Act::None;
    }
    void tap(uint64_t now) {if (state_ == Up) state_ = Tap, since_ = now;}
    void forget() {if (state_ == Held) state_ = Up;}                    // the press was something else's (KeyCombo.h)
    bool reported() const {return state_ == Long || state_ == Tap;}     // the key as macOS sees it
    bool busy() const {return state_ != Up;}
};

}  // namespace baldur_buttons
