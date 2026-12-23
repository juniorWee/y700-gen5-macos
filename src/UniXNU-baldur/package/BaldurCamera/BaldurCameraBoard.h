// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The TB323FU's cameras. Numbers behind "dt" are lines of the tablet's own device tree (hwinfo/live.dts); sensors as its Android names them.
#include <stdint.h>
#include "BaldurCameraAbi.h"

namespace {

// ---- blocks ---------------------------------------------------------------------------------------------------------------------------
constexpr uint64_t kGccPa = 0x00124000;                             // the global clock controller's camera part (GCC is at 0x100000)
constexpr uint32_t kGccBytes = 0x4000, kGccAhb = 0x2004, kGccHfAxi = 0x2014, kGccSfAxi = 0x2028;
constexpr uint64_t kCamccPa = 0x0956d000;                           // dt 9491
constexpr uint64_t kCsidPa = 0x09253000;                            // CSID 0, dt 28658
constexpr uint64_t kVfePa = 0x09151000;                             // TFE 0, dt 28679
constexpr uint64_t kSmmuPa = 0x15000000;                            // apps SMMU
constexpr uint32_t kSmmuBytes = 0x100000;
constexpr uint32_t kStream = 0x1c00;                                // the camera's only stream, mask 0, dt 27727
constexpr uint64_t kTlmmPa = 0x0f100000;                            // GPIO n at + 0x1000 n
constexpr uint32_t kLineBytes = 16;                                 // the write master's lines start at multiples of this
constexpr uint32_t kWindow = 0x10000000;                            // where the camera sees the frame buffers

// ---- supplies -------------------------------------------------------------------------------------------------------------------------
struct Supply {
    const char *resource;                                           // qcom,resource-name
    uint16_t millivolts;                                            // asked for, if it is off
    uint16_t least, most;                                           // accepted when read back, or when it was on before
    uint16_t peripheral;                                            // PMIC address << 8 | peripheral
    bool shared;                                                    // others hang on it too: once on, never switched off here
};
constexpr Supply kPhy12 = {"L1D_E0", 1200, 1150, 1256, 0x3c1, true};    // both CSIPHYs; storage keeps it on
constexpr Supply kPhy09Front = {"L3D_E0", 880, 850, 920, 0x3c3, true};  // CSIPHY 2; storage keeps it on
constexpr Supply kPhy09Rear = {"L3I_E0", 880, 850, 920, 0x8c3, true};   // CSIPHY 3, also PCIe and USB 3
constexpr Supply kVio = {"L10B_E0", 1800, 1750, 1850, 0x1ca, false};    // both sensors and their I2C pull-ups
constexpr Supply kFrontDigital = {"L18B_E0", 1304, 1280, 1330, 0x1d2, false};
constexpr Supply kFrontAnalog = {"L16B_E0", 2904, 2860, 2950, 0x1d0, false};
constexpr Supply kRearDigital = {"L11B_E0", 1072, 1000, 1120, 0x1cb, true};     // the panel's too
constexpr Supply kRearAnalog = {"L7B_E0", 2848, 2800, 2900, 0x1c7, false};
constexpr Supply kRearLens = {"L6B_E0", 2800, 2750, 2850, 0x1c6, false};
constexpr const char *kMasterClock = "C11A_E0";                     // RPMH_DIV_CLK1, 19.2 MHz, both sensors and nobody else

// ---- cameras --------------------------------------------------------------------------------------------------------------------------
struct Step {uint8_t what; uint16_t value;};                        // of a sensor's power-up: Rail n, Clock, Reset released, Wait ms
enum : uint8_t {StepEnd, StepRail, StepClock, StepRelease, StepWait};

struct Board {
    const char *name;
    uint8_t address;                                                // on its I2C bus, 7 bits
    uint16_t idRegister, id, idSwapped;                             // idSwapped: also right (0: none)
    uint32_t scl, sda;                                              // GPIOs
    uint16_t resetPin, clockPin;                                    // PMIC pins: address << 8 | peripheral
    const Supply *rails[4];
    Step power[10];

    uint64_t phyPa;
    uint32_t phyIndex, phyBranch, timerBranch, timerSource;         // offsets in CAMCC
    const Supply *phy09;
    uint32_t linkHz;                                                // of one lane's clock

    uint16_t width, height, frameLines;                             // frameLines: with the blanking
    uint16_t fps100;                                                // frames in 100 s
    uint8_t bayer;
    uint8_t valueBytes;                                             // of a register
    uint16_t exposureRegister, gainRegister, exposureSpare;         // longest exposure: frameLines - exposureSpare
    uint16_t gainUnit, gainMost;                                    // register values of 1x and of the most
    uint8_t lensAddress;                                            // 0: fixed focus
    uint16_t orientation;                                           // Android's SENSOR_ORIENTATION: degrees clockwise to be upright on the upright panel
};

constexpr uint32_t kRawWhite = 1023, kRawBlack = 64;

constexpr Board kCameras[kBaldurCameraCount] = {
    {"front GC08A8", 0x31, 0x03f0, 0x08a8, 0, 116, 115, 0x893, 0x0bf,                       // cam-sensor1, dt 27675; PMH0110-I 12, PMK8850 8
     {&kFrontAnalog, &kFrontDigital, &kVio, nullptr},
     {{StepRail, 0}, {StepRail, 1}, {StepRail, 2}, {StepClock, 0}, {StepWait, 2}, {StepRelease, 0}, {StepWait, 3}, {StepEnd, 0}},
     0x09527000, 2, 0x20060, 0x2005c, 0x20044, &kPhy09Front, 336000000,                     // CSIPHY 2, dt 27213
     3264, 2448, 2548, 3000, 0, 1, 0x0202, 0x0204, 16, 1024, 16384, 0, 270},
    {"rear S5KJNS", 0x56, 0x0000, 0x38ee, 0xee38, 110, 109, 0x892, 0x0b8,                   // cam-sensor0, dt 27430; PMH0110-I 11, PMK8850 1
     {&kVio, &kRearDigital, &kRearAnalog, &kRearLens},
     {{StepRail, 0}, {StepRail, 1}, {StepRail, 2}, {StepRail, 3}, {StepRelease, 0}, {StepWait, 10}, {StepClock, 0}, {StepWait, 12}, {StepEnd, 0}},
     0x09529000, 3, 0x20080, 0x2007c, 0x20064, &kPhy09Rear, 672000000,                      // CSIPHY 3, dt 27239
     4080, 3072, 3184, 3006, 1, 2, 0x0202, 0x0204, 12, 32, 2048, 0x0c, 90},
};

// Quarter turns clockwise that make a picture upright when the panel's picture is turned by `panel` degrees (baldur_panel_turn: 90 means the
// panel's left edge is up, the tablet is turned clockwise). The front camera looks the other way, so the turn counts the other way for it.
constexpr uint32_t uprightTurn(uint32_t camera, uint32_t panel)
{
    return (camera == kBaldurCameraFront ? kCameras[camera].orientation + 360 - panel % 360 : kCameras[camera].orientation + panel) % 360 / 90;
}
static_assert(uprightTurn(kBaldurCameraFront, 90) == 2 && uprightTurn(kBaldurCameraRear, 90) == 2 && uprightTurn(kBaldurCameraFront, 270) == 0 &&
              uprightTurn(kBaldurCameraRear, 270) == 0);

constexpr uint32_t packedLine(uint32_t width) {return width / 4 * 5;}
constexpr uint32_t paddedLine(uint32_t width) {return (packedLine(width) + kLineBytes - 1) / kLineBytes * kLineBytes;}
constexpr uint32_t frameBytes(const Board &b) {return paddedLine(b.width) * b.height;}
constexpr uint32_t larger(uint32_t a, uint32_t b) {return a > b ? a : b;}
// One buffer: whole 16 KiB pages (macOS maps no less), with room behind the frame.
constexpr uint32_t kSlotBytes = (larger(frameBytes(kCameras[0]), frameBytes(kCameras[1])) + 64 + 0x3fff) & ~0x3fffu;

}  // namespace
