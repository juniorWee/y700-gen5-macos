// SPDX-License-Identifier: BSD-2-Clause-Patent
// WakeLine.h on power chips made up for it: an interrupt goes to the arbiter only when its latch closes, stays in the arbiter's word until that is cleared too,
// and reaches the core only through a controller that is set for it. scripts/run-host-tests.sh BaldurIdle
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "WakeLine.h"

using namespace baldur_wake;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Chips {
    uint8_t regs[kBlocks][256] = {};
    uint32_t accept[kBlocks] = {}, status[kBlocks] = {};
    uint32_t pin = 0, routes[61] = {}, version = 0x9a030200;
    uint32_t seconds = 1000;
    bool foreign = false, keyDown = false;
    int calls = 0, failFrom = -1, failTo = -1;                          // the power chips do not answer these calls
    int deaf = -1;                                                      // this register does not take what is written, and nobody says so
    int hurry = 0;                                                      // the clock moves on so much with every reading

    bool answers() {const int n = calls++; return !(n >= failFrom && n < failTo);}
    void event(Block block, uint8_t bit)
    {
        uint8_t *r = regs[block];
        const bool closed = r[kLatchedClear] & bit;                     // the latches are kept under the register that clears them
        r[kLatchedClear] |= bit;
        if (!closed && (r[kEnable] & bit) && accept[block] & 1) status[block] |= bit;
    }
    void tick()
    {
        ++seconds;
        uint32_t at;
        std::memcpy(&at, regs[AlarmBlock] + kAlarmAt, 4);
        if (regs[AlarmBlock][kAlarmControl] & kAlarmOn && at == seconds) {
            regs[AlarmBlock][kAlarmControl2] |= kAlarmRang;
            if (regs[AlarmBlock][kEdge] & regs[AlarmBlock][kRising] & kAlarmBit) event(AlarmBlock, kAlarmBit);
        }
    }
    void key(bool down)
    {
        if (down != keyDown && regs[KeyBlock][down ? kRising : kFalling] & kKeyBit) event(KeyBlock, kKeyBit);
        keyDown = down;
    }
    bool line() const
    {
        const bool up = status[KeyBlock] || status[AlarmBlock] || foreign;
        return up && (pin & (kPdcOn | kPdcType)) == (kPdcOn | kPdcHigh) && routes[23] >> 10 & 1;
    }

    bool look(Block block, uint8_t reg, unsigned bytes, uint32_t *value)
    {
        if (!answers()) return false;
        if (block == ClockBlock) return CHECK_clock(reg, bytes), *value = seconds, seconds += uint32_t(hurry), true;
        if (reg == kDisable) reg = kEnable;
        *value = 0;
        std::memcpy(value, regs[block] + reg, bytes);
        return true;
    }
    static void CHECK_clock(uint8_t reg, unsigned bytes) {CHECK(reg == kCounter && bytes == 4);}
    bool write(Block block, uint8_t reg, uint8_t value)
    {
        CHECK(block != ClockBlock);                                     // the clock itself is never set
        if (!answers()) return false;
        uint8_t *r = regs[block];
        if (reg == kLatchedClear) r[kLatchedClear] &= uint8_t(~value);
        else if (reg == kEnable) r[kEnable] |= value;
        else if (reg == kDisable) r[kEnable] &= uint8_t(~value);
        else if (reg != deaf) r[reg] = value;
        return true;
    }
    uint32_t channel(Block block, uint32_t at) {return at == kAccept ? accept[block] : at == kStatus ? status[block] : 0;}
    void channel(Block block, uint32_t at, uint32_t value)
    {
        CHECK(at != kStatus);
        if (at == kAccept) accept[block] = value;
        if (at == kClear) status[block] &= ~value;
    }
    uint32_t pdc(uint32_t at) {CHECK(at == kPdcVersion || at == 0x114); return at == kPdcVersion ? version : pin;}
    void pdc(uint32_t at, uint32_t value) {CHECK(at == 0x114); pin = value;}
    uint32_t route(uint32_t at) {CHECK(at / 4 < 61); return routes[at / 4];}
    void route(uint32_t at, uint32_t value) {CHECK(at / 4 < 61); routes[at / 4] = value;}
};

// As the boot program or Android may have left them: other bits in use, an alarm set for the morning.
static Chips found()
{
    Chips c;
    c.regs[KeyBlock][kEdge] = 0x40, c.regs[KeyBlock][kFalling] = 0xc0, c.regs[KeyBlock][kEnable] = 0x40;
    c.accept[KeyBlock] = 1;
    const uint32_t morning = 90000;
    std::memcpy(c.regs[AlarmBlock] + kAlarmAt, &morning, 4);
    c.regs[AlarmBlock][kAlarmControl] = 0x81, c.regs[AlarmBlock][kEnable] = kAlarmBit, c.regs[AlarmBlock][kRising] = kAlarmBit, c.regs[AlarmBlock][kEdge] = kAlarmBit;
    c.pin = 0xf, c.routes[23] = 0x80000001;
    return c;
}
static bool same(const Chips &a, const Chips &b)
{
    return !std::memcmp(a.regs, b.regs, sizeof a.regs) && !std::memcmp(a.accept, b.accept, sizeof a.accept) && !std::memcmp(a.status, b.status, sizeof a.status) &&
           a.pin == b.pin && !std::memcmp(a.routes, b.routes, sizeof a.routes);
}
static unsigned ringsAfter(Chips &c, unsigned most)
{
    for (unsigned n = 1; n <= most; ++n) if (c.tick(), c.line()) return n;
    return 0;
}

int main()
{
    CHECK(kRouteWord == 23 * 4 && kRouteBit == 1u << 10);               // 746 = 23 * 32 + 10
    {
        Chips c = found();
        Line<Chips> line(c);
        CHECK(!line.arm(8, true) && line.armed && !c.line() && line.arm(8, true));      // a second time: refused, and the first one still stands
        CHECK(ringsAfter(c, 20) == 8 && line.came() == Alarm && !c.line() && line.came() == Nothing);
        CHECK(!ringsAfter(c, 20));                                      // once only
        for (uint32_t s : {5u, 1u, 0u, 60u}) {
            CHECK(line.next(s) && ringsAfter(c, 100) == (s < 2 ? 2 : s) && line.came() == Alarm && !c.line());
        }
        for (int n = 0; n < 3; ++n) {                                   // every press, at once; letting go is nothing
            CHECK(line.next(30));
            c.key(true);
            CHECK(c.line() && line.came() == Key && !c.line());
            c.key(false);
            CHECK(!c.line());
        }
        CHECK(line.next(2) && ringsAfter(c, 2) == 2);
        c.key(true);
        CHECK(line.came() == (Key | Alarm) && !c.line());
        c.key(false);
        CHECK(line.next(9));
        c.foreign = true;                                               // somebody else's: not ours to answer
        CHECK(c.line() && line.came() == Nothing && c.line());
        c.foreign = false;
        CHECK(line.disarm() && !line.armed && same(c, found()));
        c.key(true), c.key(false);
        CHECK(!ringsAfter(c, 100) && line.came() == Nothing && !line.next(5) && line.disarm());
        c.seconds = 89999;
        c.pin = kPdcHigh | kPdcOn, c.routes[23] |= kRouteBit, c.accept[AlarmBlock] = 1;
        CHECK(ringsAfter(c, 5) == 1);                                   // the morning's alarm still works
    }
    {
        Chips c = found();                                              // without the key: its block is not touched at all
        Line<Chips> line(c);
        CHECK(!line.arm(4, false) && !std::memcmp(c.regs[KeyBlock], found().regs[KeyBlock], 256));
        c.key(true);
        CHECK(!c.line() && ringsAfter(c, 9) == 4 && line.came() == Alarm);
        c.status[KeyBlock] = kKeyBit;                                   // another driver's ring
        CHECK(c.line() && line.came() == Nothing && c.status[KeyBlock] == kKeyBit && line.disarm());
    }
    for (int reg : {kAlarmAt + 0, kAlarmAt + 1, int(kAlarmControl)}) {
        Chips c = found();
        c.regs[AlarmBlock][kAlarmControl] = 0, c.deaf = reg;
        Line<Chips> line(c);
        CHECK(line.arm(8, true) && !line.armed);
    }
    {
        Chips c = found();
        c.seconds = UINT32_MAX - 3;                                     // the clock passes zero
        Line<Chips> line(c);
        CHECK(!line.arm(8, true) && ringsAfter(c, 20) == 8 && line.came() == Alarm);
        c.hurry = 1;
        CHECK(line.next(8));
        c.hurry = 2;                                                    // no two readings agree
        CHECK(!line.next(8));
    }
    for (uint32_t version : {0xffffffffu, 0u, 0x00020700u, 0x00030000u}) {
        Chips c = found();
        c.version = version;
        Line<Chips> line(c);
        CHECK(line.arm(8, true) && !line.armed && same(c, found()) && !c.calls);
    }
    int all;
    {
        Chips c = found();
        Line<Chips> line(c);
        CHECK(!line.arm(8, true));
        all = c.calls;
    }
    for (int from = 0; from < all; ++from) {                            // one command is lost on the way: refused, and all is as it was
        Chips c = found();
        c.failFrom = from, c.failTo = from + 1;
        Line<Chips> line(c);
        CHECK(line.arm(8, true) && !line.armed && same(c, found()));
        CHECK(!line.arm(8, true) && ringsAfter(c, 20) == 8 && line.came() == Alarm && line.disarm() && same(c, found()));
    }
    for (int from = 0; from < all; ++from) {                            // the chips never answer again: the controller at least lets nothing through
        Chips c = found();
        c.failFrom = from, c.failTo = 1 << 30;
        Line<Chips> line(c);
        CHECK(line.arm(8, true) && !line.armed && c.pin == found().pin);
        c.key(true);
        CHECK(!c.line() && !ringsAfter(c, 100));
    }
    std::printf("wake line: ok (%d commands to arm it)\n", all);
}
