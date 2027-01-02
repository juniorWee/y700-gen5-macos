// SPDX-License-Identifier: BSD-2-Clause-Patent
// PmicPin.h against a made-up arbiter: the right channel among several, only a pin that is an enabled output is used, only its level changes, and a write that
// does not arrive is noticed.
#include "PmicPin.h"
#include <map>
#include <stdio.h>
using namespace baldur_pmic;
volatile uint32_t baldur_pmic_busy, baldur_pmic_waits;
static int bad;
#define CHECK(what) do { if (!(what)) printf("FAILED line %d: %s\n", __LINE__, #what), ++bad; } while (0)

struct Block {
    std::map<uint32_t, uint32_t> word{{0x04, 0x10}, {0x05, 0x11}, {0x40, 1}, {0x41, 1}, {0x44, 0x80}, {0x45, 3}, {0x46, 0x80}};
    uint32_t status = 0, data = 0, value = 0;
    int writes = 0, refuse = 0, lose = 0;
};
struct Channel {
    Block &block;
    uint32_t get(uint32_t at) const { return at == Status ? block.status : block.data; }
    void put(uint32_t at, uint32_t value) const
    {
        if (at == WriteData) {block.value = value; return;}
        const uint32_t reg = value >> 4 & 0xff;
        block.status = Done;
        if (value & 1u << 27) block.data = block.word[reg];
        else if (block.refuse) --block.refuse, block.status |= Denied;
        else if (++block.writes; block.lose) --block.lose;
        else block.word[reg] = block.value;
    }
    static void microsecond() {}
};

int main()
{
    const uint32_t map[] = {0, 0x590, 0x591, 0x4591, 0x2591, 0x691}, owner[] = {0, 0, 3, 0, 0, 0};
    const auto entry = [&](uint32_t n) { return map[n]; };
    const auto who = [&](uint32_t n) { return owner[n]; };
    CHECK(channelOf(0x591, 6, entry, who) == 3 && channelOf(0x590, 6, entry, who) == 1 && channelOf(0x592, 6, entry, who) == -1);
    CHECK(channelOf(0x591, 3, entry, who) == -1);                   // only another processor's
    CHECK(channelToRead(0x591, 6, entry, who) == 3 && channelToRead(0x591, 3, entry, who) == 2 && channelToRead(0x592, 6, entry, who) == -1);   // but it can be read
    {
        Block b;
        OutputPin pin;
        const auto before = b.word;
        CHECK(pin.look(Channel{b}) && (pin.level & pin.kHigh) && !b.writes);
        CHECK(pin.set(Channel{b}, false) && b.word[0x44] == 0 && pin.set(Channel{b}, true) && b.word == before && b.writes == 2);
        b.lose = 1;
        CHECK(!pin.set(Channel{b}, false) && b.word == before);     // said to be done, but it is not there
        b.refuse = 1;
        CHECK(!pin.set(Channel{b}, false) && b.word == before && pin.set(Channel{b}, false) && !b.word[0x44]);
    }
    for (const auto &[at, value] : {std::pair{0x04, 0x02}, {0x40, 0}, {0x40, 2}, {0x46, 0}}) {     // no pin, an input, both ways, switched off
        Block b;
        OutputPin pin;
        b.word[at] = value;
        CHECK(!pin.look(Channel{b}) && !b.writes);
    }
    if (!bad) puts("a power chip's pin: all good");
    return bad != 0;
}
