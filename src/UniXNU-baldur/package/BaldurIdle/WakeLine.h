// SPDX-License-Identifier: BSD-2-Clause-Patent
// A wake-up that needs no core: line 1 of the wake controller (PDC), the common interrupt of the power chips. The controller stays on when the chip's main
// supply is off, and with that every core's own timer. Two things ring here: the power key, and the alarm of the power chips' clock, which stands in for the
// timer. Everything is put back the way it was found: Android and the boot program use the same alarm.
//   Facts: Linux drivers/irqchip/qcom-pdc.c (version 3.2: one word a line, type and enable together), drivers/spmi/spmi-pmic-arb.c (version 8, the qpnpint
//   registers), drivers/rtc/rtc-pm8xxx.c (pmk8350); this tablet's hwinfo/live.dts; and MiaM1ku/Y700-5th-Gen-macOS, which wakes the same tablet this way.
// Nothing here waits or takes a lock, so it also serves while all other cores stand still. tests/wake_line.cpp has power chips made up for it.
#pragma once
#include <stdint.h>

namespace baldur_wake {

enum Block : uint32_t {KeyBlock, ClockBlock, AlarmBlock, kBlocks};
constexpr uint32_t kPeripheral[kBlocks] = {0x013, 0x061, 0x062};        // chip 0: pon@1300, rtc@6100 "rtc" and "alarm"
constexpr uint8_t kKeyBit = 1 << 7, kAlarmBit = 1 << 1;                 // live.dts: pwrkey <0 0x13 7>, rtc <0 0x62 1>

// Every block's interrupts, on the chip: a bit that is set in kLatchedClear, kEnable or kDisable means that one, the others stay
enum : uint8_t {kEdge = 0x11, kRising = 0x12, kFalling = 0x13, kLatchedClear = 0x14, kEnable = 0x15, kDisable = 0x16};
enum : uint8_t {kCounter = 0x48, kAlarmAt = 0x40, kAlarmControl = 0x46, kAlarmControl2 = 0x48};
constexpr uint8_t kAlarmOn = 0x80, kAlarmRang = 0x01;
// and in its channel at the arbiter
enum : uint32_t {kAccept = 0x100, kStatus = 0x104, kClear = 0x108};

constexpr uint32_t kPin = 1, kIntid = 778;                              // qcom,pdc-ranges <0 745 38>: 745 + 1 + 32
constexpr uint32_t kPdcVersion = 0x1000, kPdcPin = 0x110 + 4 * kPin, kPdcOldest = 0x030200;
constexpr uint32_t kPdcType = 7, kPdcHigh = 4, kPdcOn = 1 << 3;
constexpr uint32_t kRouteWord = (kIntid - 32) / 32 * 4, kRouteBit = 1u << (kIntid - 32) % 32;    // the controller's second window, 0x179600f0: 1 = level

enum Rang : uint32_t {Nothing = 0, Key = 1, Alarm = 2};                 // the line is up and Nothing: somebody else's block holds it, which is left alone

// Board: bool look(Block, reg, bytes, uint32_t *), bool write(Block, reg, uint8_t); uint32_t channel(Block, at), void channel(Block, at, value);
// uint32_t pdc(at), void pdc(at, value); uint32_t route(at), void route(at, value).
template <class Board> class Line {
    Board &b;
    struct Before {uint32_t accept, type[3], enabled;} before[kBlocks] = {};
    uint32_t pinBefore = 0, routeBefore = 0, atBefore = 0, controlBefore = 0;
    bool wantsKey = false;

    static uint8_t bitOf(Block block) {return block == KeyBlock ? kKeyBit : kAlarmBit;}
    bool remember(Block block)
    {
        Before &was = before[block];
        was.accept = b.channel(block, kAccept);
        for (unsigned n = 0; n < 3; ++n) if (!b.look(block, uint8_t(kEdge + n), 1, &was.type[n])) return false;
        return b.look(block, kEnable, 1, &was.enabled);
    }
    // Forgets what is waiting. Both places have to: one that still holds the last ring does not report the next.
    bool forget(Block block)
    {
        b.channel(block, kClear, bitOf(block));
        return b.write(block, kLatchedClear, bitOf(block));
    }
    bool listen(Block block)                                            // to the moment it goes up
    {
        const Before &was = before[block];
        const uint8_t bit = bitOf(block);
        if (!b.write(block, kDisable, bit) || !b.write(block, kEdge, uint8_t(was.type[0] | bit)) || !b.write(block, kRising, uint8_t(was.type[1] | bit)) ||
            !b.write(block, kFalling, uint8_t(was.type[2] & ~bit)) || !forget(block)) return false;
        b.channel(block, kAccept, was.accept | 1);
        return b.write(block, kEnable, bit);
    }
    bool restore(Block block)
    {
        const Before &was = before[block];
        const uint8_t bit = bitOf(block);
        bool good = b.write(block, kDisable, bit);
        for (unsigned n = 0; n < 3; ++n) good = b.write(block, uint8_t(kEdge + n), uint8_t(was.type[n])) && good;
        good = forget(block) && good;
        b.channel(block, kAccept, was.accept);
        return (!(was.enabled & bit) || b.write(block, kEnable, bit)) && good;
    }
    bool alarmAt(uint32_t at)
    {
        for (unsigned n = 0; n < 4; ++n) if (!b.write(AlarmBlock, uint8_t(kAlarmAt + n), uint8_t(at >> 8 * n))) return false;
        return true;
    }
    bool silence()                                                      // the alarm; as Linux's pm8xxx_alarm_trigger
    {
        uint32_t control = 0, second = 0;
        return b.look(AlarmBlock, kAlarmControl, 1, &control) && b.write(AlarmBlock, kAlarmControl, uint8_t(control & ~kAlarmOn)) &&
               b.look(AlarmBlock, kAlarmControl2, 1, &second) && b.write(AlarmBlock, kAlarmControl2, uint8_t(second & ~kAlarmRang)) && forget(AlarmBlock);
    }

public:
    constexpr explicit Line(Board &board) : b(board) {}
    bool armed = false;

    bool clock(uint32_t *seconds)                                       // its four bytes are not latched: two readings must agree
    {
        uint32_t last = 0, now = 0;
        if (!b.look(ClockBlock, kCounter, 4, &last)) return false;
        for (unsigned n = 0; n < 4; ++n, last = now) {
            if (!b.look(ClockBlock, kCounter, 4, &now)) return false;
            if (now - last <= 1) return *seconds = now, true;
        }
        return false;
    }

    // The alarm rings in that many seconds, at least two: one that the clock has just passed would never ring.
    bool next(uint32_t seconds)
    {
        uint32_t now, control = 0, check = 0;
        if (!armed || !silence() || !clock(&now)) return false;
        const uint32_t at = now + (seconds < 2 ? 2 : seconds);
        if (!alarmAt(at) || !b.look(AlarmBlock, kAlarmControl, 1, &control) || !b.write(AlarmBlock, kAlarmControl, uint8_t(control | kAlarmOn))) return false;
        return b.look(AlarmBlock, kAlarmAt, 4, &check) && check == at && b.look(AlarmBlock, kAlarmControl, 1, &control) && (control & kAlarmOn);
    }

    // nullptr: it will ring for the alarm in that many seconds, and for the power key if asked. Else what is wrong, and nothing is changed.
    const char *arm(uint32_t seconds, bool key)
    {
        const uint32_t version = b.pdc(kPdcVersion);
        if (armed) return "it is armed already";
        if (version == UINT32_MAX || (version & 0xffffff) < kPdcOldest) return "not the wake controller that this was written for";
        const bool known = remember(AlarmBlock) && (!key || remember(KeyBlock)) && b.look(AlarmBlock, kAlarmAt, 4, &atBefore) &&
                           b.look(AlarmBlock, kAlarmControl, 1, &controlBefore);
        if (!known) return "the power chips do not answer";
        wantsKey = key;
        pinBefore = b.pdc(kPdcPin), routeBefore = b.route(kRouteWord);
        armed = true;
        b.pdc(kPdcPin, pinBefore & ~kPdcOn);                            // nothing rings before all is set
        const bool good = listen(AlarmBlock) && (!key || listen(KeyBlock)) && next(seconds);
        b.route(kRouteWord, routeBefore | kRouteBit);
        b.pdc(kPdcPin, (pinBefore & ~kPdcType) | kPdcHigh | kPdcOn);
        if (good && (b.pdc(kPdcPin) & (kPdcType | kPdcOn)) == (kPdcHigh | kPdcOn)) return nullptr;
        disarm();
        return good ? "the wake controller does not take it" : "the power chips do not take it";
    }

    // The line is up: who rang? Those are taken back, so that it falls. Can be asked at any time.
    uint32_t came()
    {
        if (!armed) return Nothing;
        uint32_t rang = Nothing;
        if (b.channel(AlarmBlock, kStatus) & kAlarmBit) rang |= Alarm, (void)silence();
        if (wantsKey && (b.channel(KeyBlock, kStatus) & kKeyBit)) rang |= Key, (void)forget(KeyBlock);
        return rang;
    }

    bool disarm()
    {
        if (!armed) return true;
        b.pdc(kPdcPin, pinBefore & ~kPdcOn);
        bool good = silence();
        good = alarmAt(atBefore) && good;
        good = restore(AlarmBlock) && good;
        if (wantsKey) good = restore(KeyBlock) && good;
        if (controlBefore & kAlarmOn) good = b.write(AlarmBlock, kAlarmControl, uint8_t(controlBefore)) && good;
        b.route(kRouteWord, routeBefore);
        b.pdc(kPdcPin, pinBefore);
        armed = false;
        return good;
    }
};

}  // namespace baldur_wake
