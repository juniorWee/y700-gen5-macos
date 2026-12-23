// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The card slot of the TB323FU. Numbers from hwinfo/live.dts (lines in docs/baldur-sd.md); register layouts from the files named in UPSTREAM.
#include <stdint.h>

namespace {

constexpr uint64_t kHostPa = 0x08804000;                // sdhci@8804000, "hc"
constexpr uint32_t kHostBytes = 0x1000;

// clock-controller@100000. Only the slot's own registers and the shared vote register of the PLLs (bits only set) are written.
constexpr uint64_t kGccSlotPa = 0x00114000, kGccVotePa = 0x00152000, kGccPllPa = 0x00109000;
enum : uint32_t {
    SlotReset = 0x00, ClkCard = 0x04, ClkBus = 0x14, CardSource = 0x1c,     // from kGccSlotPa: BCR, APPS branch, AHB branch, APPS source
    PllVotes = 0x20,                                                        // from kGccVotePa: bit 0 GPLL0, bit 9 GPLL9
};

// tlmm@f000000: its registers start at 0x0f100000; what lies below hangs the machine.
constexpr uint64_t kDetectPinPa = 0x0f100000 + 0x1000 * 55, kPadsPa = 0x0f1dd000;   // cd-gpios = <&tlmm 55 0>: high = a card is there
constexpr uint32_t kDetectPin = 3;                      // GPIO, input, pull-up, 2 mA: sdc2_on, "cd"
constexpr uint32_t kPadBits = 3u << 14 | 7u << 6 | 3u << 11 | 7u << 3 | 3u << 9 | 7u;      // clock, command and data: pull and strength
constexpr uint32_t kPadsOn = 0u << 14 | 2u << 6 | 3u << 11 | 2u << 3 | 3u << 9 | 2u;       // 6 mA; pull-ups on command and data
constexpr uint32_t kPadsOff = 0u << 14 | 0u << 6 | 3u << 11 | 0u << 3 | 3u << 9 | 0u;      // 2 mA

// rsc@18900000 drv-2, command database, and the request slot. There are three: audio has 1, Wi-Fi 2. This one the USB driver uses once at its
// start, the video decoder and the cameras at any time; those take turns through one word (BaldurVideo.cpp), and so does this driver.
constexpr uint64_t kRscPa = 0x18920000, kDatabasePa = 0x81c60000;
constexpr uint32_t kRscBytes = 0x10000, kRscBlock = 0xd00, kDatabaseBytes = 0x20000;
constexpr unsigned kRequestSlot = 0;
constexpr const char *kCardRail = "L9B_E0", *kSignalRail = "L8B_E0", *kBus = "SN3";
constexpr uint16_t kCardMillivolts = 2960, kSignalHigh = 2960, kSignalLow = 1800;

// apps-smmu@15000000, iommus = <&apps_smmu 0x540 0>. The window is Android's (qcom,iommu-geometry), 256 MiB at 0x40000000.
constexpr uint64_t kSmmuPa = 0x15000000;
constexpr uint32_t kSmmuBytes = 0x100000, kStream = 0x540;
constexpr uint32_t kDmaBase = 0x40000000;

// qcom,dll-hsr-list
constexpr uint32_t kDllConfig = 0x7442c, kDllConfig3 = 0x10, kDllUserControl = 0x294106c0, kDdrConfig = 0x80040868;

struct Rate {uint32_t hz, config, m, n;};               // the clock source's table; no other divider exists between it and the card
constexpr Rate kRates[] = {
    {400000, 23u | 0u << 8 | 2u << 12, 1, 4},           // 19.2 MHz / 12 / 4
    {25000000, 23u | 6u << 8, 0, 0},                    // 300 MHz (GPLL0 even) / 12
    {37500000, 15u | 6u << 8, 0, 0},                    // / 8
    {50000000, 11u | 6u << 8, 0, 0},                    // / 6
    {75000000, 7u | 6u << 8, 0, 0},                     // / 4
    {100000000, 5u | 6u << 8, 0, 0},                    // / 3
    {202000000, 7u | 2u << 8, 0, 0},                    // 808 MHz (GPLL9) / 4
};
constexpr unsigned kRateCount = sizeof kRates / sizeof kRates[0];

}  // namespace
