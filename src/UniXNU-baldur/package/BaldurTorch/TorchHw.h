// SPDX-License-Identifier: BSD-2-Clause-Patent
// The flash LED block of the PMH0101, as far as a torch needs it: registers, and what this board has at its four outputs. UPSTREAM says where
// each fact is from. "Output" is what Linux calls a channel; outputs count from 1 as in the device tree's led-sources, bits from 0.
#pragma once
#include <stdint.h>

namespace baldur_torch {

constexpr uint32_t kPeripheral = 0x1ee;         // PMIC address 1, led-controller@ee00 (live.dts 10618), on the arbiter's bus 0
constexpr uint8_t kType = 0x18, kSubtype = 0x07;        // a flash LED block, the one with four outputs. The map below is this one's only
constexpr unsigned kOutputs = 4;
constexpr uint8_t kAll = 0x0f;

enum Reg : uint8_t {
    Revision = 0x00, Type = 0x04, Subtype = 0x05,
    Status1 = 0x06,                             // two bits for each output: 1 short circuit, 2 open
    Status2 = 0x07,                             // the block's, below
    Status3 = 0x09,                             // two bits for each output: 1 the flash's timer ran out
    Live = 0x10,                                // 1 a fault now, 8 all currents are down, 0x10 all are up
    Timer = 0x3e,                               // + output: ends a flash after 1.28 s at most. 0: none, as a torch needs it
    Target = 0x42,                              // + output: the current in steps, minus one
    Module = 0x46,                              // 0x80: the block works
    Step = 0x49,                                // a bit for each output: 1: 5 mA a step, the torch; 0: 12.5 mA, the flash
    Strobe = 0x4a,                              // + output: 4 the camera's pin lights it, 2 at an edge, 1 active high
    Outputs = 0x4e,                             // a bit for each output: on
    Threshold2 = 0x78, Threshold1 = 0x7a,       // of the two temperature warnings; only read
    Clamp = 0xed,                               // no torch goes above this Target, for all outputs
};

// Status2. 0x02 to 0x08 are current limits that the block keeps by itself, with less light: logged, no reason to stop.
constexpr uint8_t kLowSupply = 0x01, kHot = 0x10 | 0x20 | 0x40;
constexpr uint8_t kBySoftware = 0x01;           // Strobe

// This board has one white LED beside the rear camera, on outputs 1 and 4 together ("led-0"). The camera's node (qcom,camera-flash1) also names
// "led-1", outputs 2 and 3, from Qualcomm's reference board; Linux found nothing there on this tablet. baldur-torch-test=1 asks the block itself.
constexpr uint8_t kFitted = 1u << 0 | 1u << 3;
constexpr uint32_t kStepUa = 5000, kLimitUa = 500000;   // led-max-microamp of led-0: both outputs together
// Off, low, middle, high: steps at each of the two outputs. 50, 120 and 250 mA together.
constexpr uint8_t kSteps[] = {0, 5, 12, 25};
constexpr uint32_t kHighest = sizeof kSteps - 1;
constexpr uint32_t milliamps(uint32_t level) {return kSteps[level] * 2 * kStepUa / 1000;}
static_assert(milliamps(kHighest) * 1000 * 2 <= kLimitUa, "never more than half of what the device tree allows for a torch");

}  // namespace baldur_torch
