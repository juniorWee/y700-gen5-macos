// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// TB323FU (SM8850P): what the bottom USB-C connector's DisplayPort needs. Addresses: the tablet's own live device tree (hwinfo/live.dts: sde_dp,
// usb3-dp phy@88e8000, fsa4480@43, dispcc). Register names: Linux drm/msm dp_reg.h, phy-qcom-qmp-*.h, dispcc-kaanapali.c, fsa4480.c.
#include <stdint.h>

namespace {

// ---- DisplayPort controller 0 (sde_dp) -----------------------------------------------------------------------------------------------
constexpr uint64_t kAhb = 0x9ad2000, kLink = 0x9ad3000, kPixel = 0x9ad4000;
enum : uint32_t {
    kSwReset = 0x10, kPhyControl = 0x14, kInterrupts = 0x20, kInterrupts2 = 0x24,
    kAuxControl = 0x230, kAuxData = 0x234, kAuxTransfer = 0x238, kAuxTimeout = 0x23c, kAuxLimits = 0x240, kAuxPhyClear = 0x24c, kAuxPhyStatus = 0x2bc,
    // link block
    kMainLink = 0x00, kState = 0x04, kConfig = 0x08, kMvid = 0x10, kNvid = 0x18, kTotal = 0x1c, kStart = 0x20, kSync = 0x24, kActive = 0x28,
    kMisc = 0x2c, kBoundary = 0x30, kBoundary2 = 0x34, kLaneMap = 0x38, kReadyBits = 0x40, kUnit = 0x4c,
    // pixel block of stream 0
    kBist = 0x00, kTimingOn = 0x10, kBusWidth = 0x14, kPattern = 0x60, kPatternConfig = 0x64, kDither = 0x7c,
};
constexpr uint32_t kEverySignal = 1u << 3 | 1u << 6 | 1u << 9 | 1u << 12 | 1u << 15 | 1u << 18 | 1u << 21 | 1u << 24 | 1u << 27;

// ---- combo PHY (USB 3 and DisplayPort) -----------------------------------------------------------------------------------------------
constexpr uint64_t kPhy = 0x88e8000;
enum : uint32_t {
    kComMode = 0x00, kComReset = 0x04, kComPower = 0x08, kComSwi = 0x0c, kComTypeC = 0x10, kComOverride = 0x1c,
    kSerdes = 0x3000, kBias = kSerdes + 0xdc, kResetSm = kSerdes + 0x118, kCmnStatus = kSerdes + 0x2c8, kClockReady = kSerdes + 0x2f0,
    kTxA = 0x3400, kTxB = 0x3800, kTxEmphasis = 0x0c, kTxDrive = 0x14, kTxBias = 0x54, kTxHighZ = 0x58, kTxPolarity = 0x5c,
    kDpPhy = 0x3c00, kPhyConfig = kDpPhy + 0x10, kPhyConfig1 = kDpPhy + 0x14, kPhyPower = kDpPhy + 0x18, kPhyMode = kDpPhy + 0x1c, kPhyAux = kDpPhy + 0x20,
    kPhyAuxMask = kDpPhy + 0x54, kPhyDivider = kDpPhy + 0x70, kPhyLane01 = kDpPhy + 0x78, kPhyLane23 = kDpPhy + 0x9c, kPhyStatus = kDpPhy + 0xe4,
};
struct Setting {uint16_t at; uint8_t value;};
// Serializer, transmitters and their levels (8850's PHY is the "v8" one with v6's DisplayPort part).
const Setting kSerdesAll[] = {
    {0x17c, 0x15}, {0x110, 0x3b}, {0x0e4, 0x02}, {0x0e0, 0x0c}, {0x0e8, 0x06}, {0x164, 0x30}, {0x0f4, 0x07}, {0x078, 0x36}, {0x074, 0x16}, {0x070, 0x06}, {0x088, 0x34},
    {0x090, 0x00}, {0x094, 0xc0}, {0x174, 0x12}, {0x0a0, 0x3f}, {0x0a4, 0x00}, {0x140, 0x00}, {0x0bc, 0x0a}, {0x07c, 0x14}, {0x13c, 0x00}, {0x0dc, 0x17}, {0x170, 0x0f},
};
constexpr uint16_t kSerdesRateAt[9] = {0x3c, 0x88, 0x94, 0x98, 0x80, 0x84, 0x120, 0x58, 0x5c};
constexpr uint8_t kSerdesRate[4][9] = {
    {0x05, 0x34, 0xc0, 0x0b, 0x37, 0x04, 0x04, 0x71, 0x0c}, {0x03, 0x34, 0xc0, 0x0b, 0x07, 0x07, 0x08, 0x71, 0x0c},
    {0x01, 0x46, 0x00, 0x05, 0x0f, 0x0e, 0x08, 0x97, 0x10}, {0x00, 0x34, 0xc0, 0x0b, 0x17, 0x15, 0x08, 0x71, 0x0c},
};
const Setting kTransmit[] = {{0xc8, 0x40}, {0x20, 0x30}, {0x2c, 0x3b}, {0x08, 0x0f}, {0x1c, 0x03}, {0xc0, 0x0f}, {0x60, 0x00}, {0xc4, 0x00}, {0x3c, 0x0c}, {0x40, 0x0c}, {0x24, 0x04}};
constexpr uint8_t kPhyDivide[4] = {1, 1, 2, 0};
constexpr uint32_t kPixelSourceKhz[4] = {810000, 1350000, 1350000, 1350000};
// [HBR2 and up][voltage][pre-emphasis]; 0xff: not allowed together. The device tree's tables are the same.
constexpr uint8_t kSwing[2][4][4] = {
    {{0x27, 0x2f, 0x36, 0x3f}, {0x31, 0x3e, 0x3f, 0xff}, {0x36, 0x3f, 0xff, 0xff}, {0x3f, 0xff, 0xff, 0xff}},
    {{0x22, 0x32, 0x36, 0x3a}, {0x29, 0x39, 0x3f, 0xff}, {0x30, 0x3f, 0xff, 0xff}, {0x3f, 0xff, 0xff, 0xff}},
};
constexpr uint8_t kEmphasis[2][4][4] = {
    {{0x20, 0x2d, 0x34, 0x3a}, {0x20, 0x2e, 0x35, 0xff}, {0x20, 0x2e, 0xff, 0xff}, {0x22, 0xff, 0xff, 0xff}},
    {{0x20, 0x2c, 0x35, 0x3b}, {0x22, 0x2e, 0x36, 0xff}, {0x22, 0x31, 0xff, 0xff}, {0x24, 0xff, 0xff, 0xff}},
};
constexpr uint8_t kAuxSetting[10] = {0x00, 0x13, 0xa4, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xb7, 0x03};

// ---- clocks --------------------------------------------------------------------------------------------------------------------------
constexpr uint64_t kDispCc = 0x9ba2000, kGccUsb = 0x150000, kGccUsbAux = 0x139000, kGccDisp = 0x127000, kTcsr = 0x1fd5000;
enum : uint32_t {
    kCcDomain = 0x9000, kCcMdp = 0x8010, kCcAhb = 0x80c4, kCcAux = 0x8074, kCcAuxRoot = 0x8248, kCcLink = 0x805c, kCcLinkRoot = 0x81fc, kCcLinkIntf = 0x8064,
    kCcPixel = 0x806c, kCcPixelRoot = 0x8218,
    kUsbResetA = 0x00, kUsbResetB = 0x08, kUsbDomain = 0x18,            // GCC, the PHY's: resets and power domain
    kUsbAux = 0x68, kUsbComAux = 0x6c, kDispAhb = 0x04, kReference = 0x4c,
};
constexpr uint32_t kBranchOff = 1u << 31, kDomainOn = 1u << 31;

// ---- the switch of the two side-band pins: FSA4480 at I2C address 0x43, i2c@a94000 (GPIO 52 data, 53 clock) --------------------------------
constexpr uint64_t kPins = 0x0f100000ull, kPinStride = 0x1000;      // one page for each pin; lower addresses belong to the secure world
constexpr unsigned kSwitchData = 52, kSwitchClock = 53, kUpsideDown = 60;
constexpr uint8_t kSwitchAddress = 0x43, kSwitchId = 0x00, kSwitchEnable = 0x04, kSwitchSelect = 0x05, kSwitchStatus = 0x07;
constexpr uint8_t kSwitchSideband = 0x60;                           // both side-band switches
constexpr uint8_t kSwitchDp = 0xf8, kSwitchUsb = 0x98, kSelectNormal = 0x18, kSelectReversed = 0x78;

// ---- display controller (DPU 13.0), offsets from its registers' start -----------------------------------------------------------------
constexpr uint64_t kMdp = 0x9801000;
constexpr uint32_t kMdpBytes = 0x190000;

// ---- memory for the frames: low DDR that the boot loader's memory map leaves free and nobody of ours uses -------------------------------
constexpr uint64_t kFrame[2] = {0xbe000000, 0xc0000000};

}  // namespace
