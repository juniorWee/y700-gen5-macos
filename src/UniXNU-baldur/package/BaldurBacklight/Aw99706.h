// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Awinic AW99706 backlight chip of the TB323FU: what may be read, and the two things that may be written: brightness code, on or off.
// No kernel headers: tests/backlight_host.cpp runs this against a model of the chip.
//
// Facts used: register numbers and values from the tablet itself (Android's aw99706a tables and register dump, the values UEFI leaves)
// and from the sister tablet (Y700 Gen 4, same chip and address), see UPSTREAM.
//   0x00 mode   0x02 LED current (0x2e = 28.0 mA, what UEFI leaves and the only value Android uses)   0x04/0x05 brightness, 12 bits
//   0x07 dimming   0x0d bit 7 switches the backlight on   0x10 flags, 0x12 open strings, 0x13 shorted strings   0x11 chip id 0x07
// The fault registers are latched and clear when they are read: UEFI leaves old bits behind, so only a second reading counts.
#ifndef BALDUR_AW99706_H
#define BALDUR_AW99706_H
#include <stdint.h>

namespace baldur_aw99706 {

constexpr uint8_t kAddress = 0x76, kChipId = 0x07;
constexpr uint8_t kRegMode = 0x00, kRegCurrent = 0x02, kRegHigh = 0x04, kRegLow = 0x05, kRegDimming = 0x07, kRegPower = 0x0d, kRegFlags = 0x10,
                  kRegId = 0x11, kRegOpen = 0x12, kRegShort = 0x13;
constexpr uint8_t kPowerOn = 0x80;
constexpr uint32_t kRegisters = 0x0e;                                   // 0x00..0x0d are read for the log

// The limits. kFloor is the hard one: below code 35 the sister tablet's screen was not readable any more.
constexpr uint32_t kFloor = 35, kCeiling = 4095;

enum : int {kDone = 0, kSwitchedOff = 1, kWrongChip = -19, kNotTaken = -5, kRefused = -22};

struct Look {
    uint8_t id;
    uint8_t reg[kRegisters];
    uint8_t first[3], now[3];                                           // flags, open, short: the first and the second reading
    uint32_t code() const {return static_cast<uint32_t>(reg[kRegHigh] & 0x0f) << 8 | reg[kRegLow];}
    bool lit() const {return reg[kRegPower] & kPowerOn;}
    bool faulty() const {return now[0] | now[1] | now[2];}
    // The same configuration as on the tablets whose brightness is known to follow the code.
    bool familiar() const {return (reg[kRegMode] & 3) == 1 && (reg[kRegDimming] & 3) == 1 && (reg[kRegPower] & 0x7f) == 0x78;}
};

// Bus provides int read(uint8_t reg, uint8_t *value) and int write(uint8_t reg, uint8_t value), 0 on success.
template <typename Bus>
int look(Bus &bus, Look *out)
{
    int result = bus.read(kRegId, &out->id);
    if (result) return result;
    if (out->id != kChipId) return kWrongChip;
    for (uint32_t i = 0; i < kRegisters; ++i)
        if ((result = bus.read(static_cast<uint8_t>(i), &out->reg[i]))) return result;
    static constexpr uint8_t faults[3] = {kRegFlags, kRegOpen, kRegShort};
    for (unsigned i = 0; i < 3; ++i) {
        if ((result = bus.read(faults[i], &out->first[i]))) return result;
        if ((result = bus.read(faults[i], &out->now[i]))) return result;
    }
    return kDone;
}

// Writes the brightness code, and nothing else, after the chip has said who it is and that it is switched on. *seen is the code that
// the chip holds afterwards, as far as it could be read. The two halves cannot be written at once: the order is chosen so that the
// code in between is never below both the old and the new one (0x0ff and 0x100 have 0x000 between them the wrong way round).
template <typename Bus>
int setCode(Bus &bus, uint32_t code, uint32_t *seen)
{
    if (code < kFloor || code > kCeiling) return kRefused;
    uint8_t id = 0, power = 0, high = 0, low = 0;
    int result = bus.read(kRegId, &id);
    if (!result && id != kChipId) result = kWrongChip;
    if (!result) result = bus.read(kRegPower, &power);
    if (!result) result = bus.read(kRegHigh, &high);
    if (!result) result = bus.read(kRegLow, &low);
    if (result) return result;
    const uint32_t before = static_cast<uint32_t>(high & 0x0f) << 8 | low;
    *seen = before;
    if (!(power & kPowerOn)) return kSwitchedOff;                       // not by this driver, and not its place to change
    if (before == code) return kDone;

    const uint8_t newHigh = static_cast<uint8_t>((high & 0xf0) | code >> 8), newLow = static_cast<uint8_t>(code);
    if (code < before && newHigh != high) result = bus.write(kRegLow, newLow);
    if (!result && newHigh != high) result = bus.write(kRegHigh, newHigh);
    if (!result) result = bus.write(kRegLow, newLow);                   // last, as Android does it, in case the chip takes over the code here
    if (result) return result;

    result = bus.read(kRegHigh, &high);
    if (!result) result = bus.read(kRegLow, &low);
    if (result) return result;
    *seen = static_cast<uint32_t>(high & 0x0f) << 8 | low;
    return *seen == code ? kDone : kNotTaken;
}

// The backlight on or off, by bit 7 of register 0x0d alone; the brightness code stays in the chip.
template <typename Bus>
int setLit(Bus &bus, bool on)
{
    uint8_t id = 0, power = 0;
    int result = bus.read(kRegId, &id);
    if (!result && id != kChipId) result = kWrongChip;
    if (!result) result = bus.read(kRegPower, &power);
    if (result) return result;
    if (bool(power & kPowerOn) == on) return kDone;
    const uint8_t want = static_cast<uint8_t>(on ? power | kPowerOn : power & ~kPowerOn);
    result = bus.write(kRegPower, want);
    if (!result) result = bus.read(kRegPower, &power);
    return result ? result : power == want ? kDone : kNotTaken;
}

}  // namespace baldur_aw99706
#endif
