// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power and volume down pressed together: a picture of the screen, as on Android. From yzddmr6/onepluspad-2pro-macos 99d2b9a,
// drivers/soc/input/ErhaiButtons/KeyCombo.h, based on Diagebulandu's PR 940. Here it uses this driver's bits and the debounced keys, before PowerKey.h.
//
// The two go down within kTogetherMs. Pressed first, volume down is held back that long, and a shorter press of it is reported when it ends.
// Pressed first, power is held back by PowerKey anyway. The chord counts when one of the two comes up; held for kLongPressMs it is PowerKey's
// long press. Volume up ends any chord and is never late. No kernel headers: tests/key_combo.cpp runs this.
#pragma once
#include <stdint.h>
#include "PowerKey.h"

namespace baldur_buttons {

constexpr uint8_t kKeyPower = 1u << 0, kKeyVolumeUp = 1u << 1, kKeyVolumeDown = 1u << 2;     // the report's bits
constexpr uint8_t kChord = kKeyPower | kKeyVolumeDown;
constexpr uint32_t kTogetherMs = 150;           // Android's COMBINE_KEY_DELAY_MILLIS

struct ComboStep {
    uint8_t keys;       // what is left for the report and for PowerKey
    bool pulse;         // volume down was down for less than the delay: down and up now
    bool shot;          // and PowerKey forgets the press
};

class KeyCombo {
    enum class State : uint8_t {Idle, VolumeFirst, PowerFirst, Chord, Long, Taken, Passing} state_ = State::Idle;      // the last three until all keys are up
    uint64_t since_ = 0;

public:
    // The debounced keys at a time in ms. lit: in the dark the power key turns the screen on, whatever is down with it.
    ComboStep update(uint8_t down, bool lit, uint64_t now)
    {
        ComboStep out = {down, false, false};
        const bool pair = down == kChord, inTime = now - since_ <= kTogetherMs;
        if (!lit && state_ != State::Taken) {      // a key still down from a picture stays without meaning
            out.pulse = state_ == State::VolumeFirst && !(down & kKeyVolumeDown);
            state_ = State::Passing;
        }
        switch (state_) {
        case State::Idle:
            if (!down) break;
            state_ = pair ? State::Chord : down == kKeyVolumeDown ? State::VolumeFirst : down == kKeyPower ? State::PowerFirst : State::Passing;
            since_ = now;
            break;
        case State::VolumeFirst:
            if (down == kKeyVolumeDown && now - since_ < kTogetherMs) break;
            out.pulse = !(down & kKeyVolumeDown);
            state_ = pair && inTime ? State::Chord : State::Passing;
            since_ = now;       // power's press
            break;
        case State::PowerFirst:
            if (down != kKeyPower) state_ = pair && inTime ? State::Chord : State::Passing;
            break;
        case State::Chord:
            if (down & ~kChord) state_ = State::Passing;
            else if ((down & kKeyPower) && now - since_ >= kLongPressMs) state_ = State::Long;      // also when volume down goes up at this very look
            else if (!pair) state_ = State::Taken, out.shot = true;
            break;
        case State::Long:
        case State::Taken:
        case State::Passing: break;
        }
        if (state_ == State::VolumeFirst || state_ == State::Chord || state_ == State::Long) out.keys &= uint8_t(~kKeyVolumeDown);
        if (state_ == State::Taken) out.keys &= uint8_t(~kChord);
        if (!down) state_ = State::Idle;
        return out;
    }
    bool busy() const {return state_ != State::Idle;}
};

}  // namespace baldur_buttons
