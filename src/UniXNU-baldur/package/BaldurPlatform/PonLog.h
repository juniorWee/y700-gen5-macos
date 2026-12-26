// SPDX-License-Identifier: BSD-2-Clause-Patent
// The PMK8850's own log of starts, resets and faults ("PON log"): the last 58 entries, kept by the power chip over a restart, in its SDAM at 0x7400 and
// 0x7500 (hwinfo/live.dts: qcom,pmic-pon-log). Android prints the same in /sys/kernel/debug/ipc_logging/pmic_pon/log, macOS could not see it.
// This file only takes apart what was read; BaldurPowerOff.cpp reads. Nothing is ever written there.
//
// Two banks of 117 bytes make one ring of 234, an entry has 4 bytes: state, event, data high, data low. The boot loader decides from the same ring whether
// a start is one for charging only (docs/baldur-restart.md): after a cold start with a cable in, unless the newest "reset type" says hard reset.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_pon {

constexpr unsigned kBanks = 2, kFirst = 0x4b, kBankBytes = 117, kBytes = kBanks * kBankBytes, kEntries = kBytes / 4;
constexpr uint8_t kBanksReg = 0x45, kNextReg = 0x46, kBankReg = 0x47;       // in the first bank: number of banks - 1, where the next byte goes, its bank

enum Event : uint8_t {kTrigger = 1, kResetTrigger = 6, kResetType = 7, kFault = 9, kFault3 = 10, kStarted = 14, kFirstSid = 0x10, kLastSid = 0x1c};
enum Type : uint8_t {kWarm = 1, kShutdown = 4, kHard = 7};
constexpr uint16_t kSmpl = 0x0640;                                          // started again by itself after the supply was gone for a moment
constexpr uint8_t kUvlo = 1u << 6;                                          // of a fault's low byte: the supply was too low

struct Entry {
    uint8_t state, event, hi, lo;
    uint16_t data() const { return uint16_t(hi << 8 | lo); }
    bool unused() const { return !(state | event | hi | lo); }
};

// Where the next byte would go, 0 to 233; -1: these three registers are not what this file knows.
constexpr int next(uint8_t banks, uint8_t reg, uint8_t bank)
{
    return banks != kBanks - 1 || reg < kFirst || reg >= kFirst + kBankBytes || bank >= kBanks ? -1 : int(bank * kBankBytes + reg - kFirst);
}

// back = 0: the newest entry, kEntries - 1: the oldest.
inline Entry entry(const uint8_t (&ring)[kBytes], unsigned next, unsigned back)
{
    uint8_t b[4];
    for (unsigned i = 0; i < 4; ++i) b[i] = ring[(next + 2 * kBytes - 4 * (back + 1) + i) % kBytes];
    return {b[0], b[1], b[2], b[3]};
}

struct Summary {
    unsigned used, starts, supplyLost;      // entries in use; starts that reached the system; starts by SMPL since the last reset that was asked for
    uint8_t resetType;                      // the newest one, 0: none left in the ring
    uint16_t trigger;                       // what began the newest start, 0: none left
};

inline Summary summary(const uint8_t (&ring)[kBytes], unsigned next)
{
    Summary s = {};
    for (unsigned back = 0; back < kEntries; ++back) {
        const Entry e = entry(ring, next, back);
        s.used += !e.unused();
        s.starts += e.event == kStarted;
        if (e.event == kResetType && !s.resetType) s.resetType = e.lo;
        if (e.event == kTrigger && !s.trigger) s.trigger = e.data();
        if (e.event == kTrigger && e.data() == kSmpl && !s.resetType) ++s.supplyLost;
    }
    return s;
}

inline const char *type(uint8_t t) { return t == kHard ? "hard" : t == kWarm ? "warm" : t == kShutdown ? "off" : "unknown"; }

inline const char *trigger(uint16_t data, bool reset)
{
    switch (data) {
    case 0x0084: return "ps-hold";
    case 0x0085: return reset ? "software" : "hard-reset";
    case 0x0087: return "power-key";
    case 0x0621: return "clock";
    case kSmpl: return "supply-back";
    case 0x18c0: return "cable";
    case 0x71c2: case 0x81c2: return "charger";
    default: return nullptr;
    }
}

// One entry as a word; empty for the ones that every start has and that say nothing.
template <typename Print> void word(const Entry &e, char *out, size_t size, Print print)
{
    const char *name = nullptr;
    out[0] = 0;
    if (e.event == kTrigger || e.event == kResetTrigger) {
        name = trigger(e.data(), e.event == kResetTrigger);
        if (name) print(out, size, "%s:%s", e.event == kTrigger ? "start" : "reset", name);
        else print(out, size, "%s:%04x", e.event == kTrigger ? "start" : "reset", e.data());
    } else if (e.event == kResetType) {
        print(out, size, "type:%s", type(e.lo));
    } else if (e.event == kFault || (e.event >= kFirstSid && e.event <= kLastSid)) {
        const unsigned sid = e.event == kFault ? 0 : e.event - kFirstSid + 1u;
        if (e.data()) print(out, size, "fault%u:%04x%s", sid, e.data(), e.lo & kUvlo ? "(low-supply)" : "");
    } else if (e.event == kStarted) {
        print(out, size, "up");
    }
}

}  // namespace baldur_pon
