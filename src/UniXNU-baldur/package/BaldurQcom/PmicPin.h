// SPDX-License-Identifier: BSD-2-Clause-Patent
// A pin of a power chip that is already an output, set high or low. Registers: Linux drivers/pinctrl/qcom/pinctrl-spmi-gpio.c ("LV/MV" kind). Nothing about the
// pin is set up here: one that is not what the boot loader should have left, a pin block, an output, enabled, or that belongs to another processor is refused.
#pragma once
#include "PmicBus.h"

namespace baldur_pmic {

// The channel of a block on the arbiter's first bus. block: chip number << 8 | address >> 8. map(n), owner(n): the arbiter's two lists. -1: none that is ours.
template <class Map, class Owner> int channelOf(uint32_t block, uint32_t channels, Map map, Owner owner)
{
    for (uint32_t n = 0; n < channels; ++n)
        if (const uint32_t entry = map(n); entry && (entry & 0x1fff) == block && !(owner(n) & 7)) return int(n);
    return -1;
}

// The same for a block that is only read: every processor may read every block through its observer channels, whoever may write to it. Ours goes first.
template <class Map, class Owner> int channelToRead(uint32_t block, uint32_t channels, Map map, Owner owner)
{
    const int ours = channelOf(block, channels, map, owner);
    return ours >= 0 ? ours : channelOf(block, channels, map, [](uint32_t) {return 0u;});
}

struct OutputPin {
    static constexpr uint8_t kType = 0x04, kMode = 0x40, kLevel = 0x44, kEnable = 0x46;
    static constexpr uint32_t kIsPin = 0x10, kIsOutput = 1, kHigh = 0x80, kEnabled = 0x80;
    uint32_t type = 0, mode = 0, level = 0, enable = 0;

    template <class Channel> bool look(const Channel &channel)
    {
        const struct {uint8_t at; uint32_t &to;} all[] = {{kType, type}, {kMode, mode}, {kLevel, level}, {kEnable, enable}};
        for (const auto &one : all) {
            const Answer answer = exchange(channel, read(one.at));
            if (!answer.ok()) return false;
            one.to = answer.data & 0xff;
        }
        return type == kIsPin && mode == kIsOutput && (enable & kEnabled);
    }
    template <class Channel> bool set(const Channel &channel, bool high)
    {
        const uint32_t wanted = high ? level | kHigh : level & ~kHigh;
        if (!exchange(channel, write(kLevel), wanted).ok()) return false;
        const Answer answer = exchange(channel, read(kLevel));      // it is there
        return answer.ok() && (answer.data & 0xff) == wanted && ((level = wanted), true);
    }
};

}  // namespace baldur_pmic
