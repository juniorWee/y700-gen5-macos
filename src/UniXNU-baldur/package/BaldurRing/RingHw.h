// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light ring around the rear camera: nine RGB LEDs behind an Awinic AW22127. Its registers as far as this driver needs them, the currents,
// and which register may ever get which value. UPSTREAM says where each fact is from.
//
// The chip has a processor of its own whose program sits in the chip's flash since the factory. That program draws; the host leaves it a command
// in the mailbox, byte by byte. The flash is written through other register pages: this driver knows only page 0 and refuses every other one.
#pragma once
#include <stdint.h>

namespace baldur_ring {

constexpr uint8_t kAddress = 0x6a, kChipId = 0x27;      // live.dts: aw22xxx_led@6a on i2c@a94000
constexpr unsigned kLeds = 9;

enum Reg : uint8_t {
    Id = 0x00,
    SoftReset = 0x01,
    Enable = 0x02,                              // bit 0: the chip works
    Processor = 0x04,                           // 1 stopped, 3 runs, 7 runs and there is something in the mailbox
    Task = 0x05,                                // 1 before a command, 0x80: carry it out, 0 nothing
    Mailbox = 0x06,
    InterruptOn = 0x09,
    Current = 0x0b,                             // the most that flows through one colour of one LED; a write counts only while the chip works
    Pst = 0x0c,                                 // Linux clears it before each command; what it says is not known here, so it is only logged
    Page = 0xff,
};

// Currents the chip can be set to, in ascending order.
struct CurrentStep {uint8_t milliamps, code;};
constexpr CurrentStep kCurrents[] = {{2, 0x08}, {3, 0x00}, {4, 0x09}, {6, 0x01}, {9, 0x02}, {10, 0x0b}, {15, 0x03}, {20, 0x0c}, {30, 0x04}};
constexpr unsigned kMostEver = 30;              // Lenovo's own software goes no higher on this tablet
constexpr unsigned kCap = 10;                   // ours
static_assert(kCap <= kMostEver && kCap >= kCurrents[0].milliamps);

// The largest step that is neither above the wish nor above the cap; at least the smallest step.
constexpr CurrentStep currentFor(unsigned milliamps)
{
    CurrentStep best = kCurrents[0];
    for (const CurrentStep &step : kCurrents)
        if (step.milliamps <= milliamps && step.milliamps <= kCap) best = step;
    return best;
}
static_assert(currentFor(1000).milliamps == kCap && currentFor(0).milliamps == 2 && currentFor(5).milliamps == 4);

// The only door to the chip: a register or value that is not named here is not sent, whatever asks for it.
constexpr bool allowed(uint8_t reg, uint8_t value)
{
    switch (reg) {
    case SoftReset: return value == 0x55;
    case Enable: return value <= 1;
    case Processor: return value == 1 || value == 3 || value == 7;
    case Task: return value <= 1 || value == 0x80;
    case Mailbox: return true;
    case InterruptOn: return value == 1;
    case Current:
        for (const CurrentStep &step : kCurrents)
            if (step.code == value) return step.milliamps <= kCap;
        return false;
    case Pst: return value == 0;
    case Page: return value == 0;
    default: return false;
    }
}

// The reset pin, high while the chip works: GPIO 11 of the PMH0110 with address 3 (live.dts: pinctrl@8800, led_reset_ctrl_default).
constexpr uint32_t kResetPin = 3u << 8 | (0x88 + 11 - 1);
static_assert(kResetPin == 0x392);
enum PinReg : uint8_t {
    PinType = 0x04,
    PinSubtype = 0x05,
    PinStatus = 0x10,                           // bit 0: the level, while the pin's input is on
    PinMode = 0x40,                             // 0 input, 1 output, 2 both, 3 analogue
    PinSupply = 0x41,                           // which of the block's two supplies
    PinPull = 0x42,                             // 0 to 3 up, 4 down, 5 none
    PinOut = 0x44,                              // bit 7: the level; bits 0 to 3: whose signal it is, 0 this register's
    PinStrength = 0x45,                         // bits 0 and 1: 1 low, 2 medium, 3 high; bits 4 and 5: 0 push-pull
    PinEnable = 0x46,                           // bit 7; only read here: a pin that is not on is left alone
};
constexpr uint8_t kPinType = 0x10, kPinSubtype = 0x12, kPinHigh = 0x80, kPinOn = 0x80;      // the subtype: low voltage, two supplies

// led_reset_ctrl_default in this pin's registers: function "normal" and output-high, power-source 1, bias-disable, qcom,drive-strength 2 (medium).
constexpr int pinWanted(uint8_t reg)
{
    switch (reg) {
    case PinMode: return 1;
    case PinSupply: return 1;
    case PinPull: return 5;
    case PinOut: return kPinHigh;
    case PinStrength: return 2;
    default: return -1;
    }
}

struct Pin {
    uint8_t type = 0, subtype = 0, status = 0, mode = 0, supply = 0, pull = 0, out = 0, strength = 0, enable = 0;

    // With the pin as a plain output (mode 1) its input is off and the status says 0 whatever the pin does (seen at the repeater's reset pin,
    // package/BaldurUsb/BaldurUsbRails.h), so there the output register counts.
    bool high() const {return (enable & kPinOn) && (mode == 1 ? out & kPinHigh : status & 1);}
    // The two states out of which the pin is raised: an input whose output says 0 (what macOS finds on this tablet), and a working output of this
    // pin's own register that says "low".
    bool holdsReset() const
    {
        if (type != kPinType || subtype != kPinSubtype || !(enable & kPinOn) || high()) return false;
        return mode == 0 ? !out : (mode == 1 || mode == 2) && !(out & 0x8f);
    }
    int at(uint8_t reg) const
    {
        switch (reg) {
        case PinMode: return mode;
        case PinSupply: return supply;
        case PinPull: return pull;
        case PinOut: return out;
        case PinStrength: return strength;
        default: return -1;
        }
    }
    bool sameSettings(const Pin &o) const
    {
        return type == o.type && subtype == o.subtype && mode == o.mode && supply == o.supply && pull == o.pull && out == o.out && strength == o.strength && enable == o.enable;
    }
};

}  // namespace baldur_ring
