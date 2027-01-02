// SPDX-License-Identifier: BSD-2-Clause-Patent
// PCIe 0 of the SM8850P and the WCN7860 "Peach" (17cb:110e) behind it: pins, power domains, clocks, PHY, link, BAR 0, configuration
// space and the root complex's MSI receiver.
//
// From iceland package/wifi/IcelandWifiPower.inc and IcelandWifiPcie.inc (OnePlus Pad 3 Pro, same SoC and chip). Every address, pin,
// clock bit and the PHY table were compared with hwinfo/live.dts and with Linux on this tablet; the differences are in UPSTREAM.
// Order of a start: chip rails, WLAN_EN, PHY rails, power domains, clocks, resets, PHY table, link, then the endpoint. Only registers of
// GCC, TLMM and TCSR are read before the power domains are on; PARF, PHY and the core's own registers answer only afterwards.
#include "BaldurWifiInternal.h"
#include "BaldurPciePhyTable.h"
#include "BaldurWcnPower.h"
#include "ClockVotes.h"
#include "EndpointState.h"
#include "LinkOff.h"
#include "LinkRest.h"
#include <string.h>

extern "C" {
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_mask(uint32_t intid, bool masked);
}

namespace baldur_wifi {

volatile uint32_t gMsiInterrupts, gMsiVectors;

bool mapRegion(uint64_t physical, uint64_t bytes, Region &region, IOOptionBits cache)
{
    if (region.va) return true;
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    if (!memory) return false;
    region.map = memory->map(kIOMapAnywhere | cache);           // kept for the life of the system
    memory->release();
    region.va = region.map ? static_cast<uintptr_t>(region.map->getVirtualAddress()) : 0;
    return region.va != 0;
}

namespace {

// ---- where things are ----
constexpr uint64_t kGccVotes = 0x00152000ull, kGccPcie = 0x0016b000ull, kGccWays = 0x00110000ull;      // gcc@100000 + 0x52000, + 0x6b000, + 0x10000
constexpr uint64_t kTlmm = 0x0f100000ull;                                   // one page for each pin
constexpr uint64_t kTcsrClocks = 0x01fd5000ull;
constexpr uint64_t kManagerRegisters = 0x01d08000ull;                       // pcie@1c00000 "pcie_sm" + 0x1000
constexpr uint64_t kParf = 0x01c00000ull, kPhy = 0x01c06000ull;             // pcie@1c00000 "parf", "phy"
constexpr uint64_t kDbi = 0x400000000ull, kAtu = 0x410000000ull;            // "dm_core", "iatu"
constexpr uint64_t kEndpointConfig = kDbi + 0x100000ull;                    // through outbound window 0
constexpr uint32_t kBarBase = 0x40400000u, kBarWindow = 0x200000u;          // in the 32-bit range 0x40300000 + 0x3d00000
constexpr uint32_t kPeach = 0x110e17cbu;

enum Pin : unsigned {WlanEnable = 16, SwitchControl = 18, WlanSwitch = 19, Perst = 102, ClockRequest = 103, Wake = 104, HostSol = 204, DeviceSol = 205};
struct PinGroup {
    unsigned first, count;
} constexpr kPinGroups[] = {{16, 4}, {102, 3}, {204, 2}};

// More of them, those the way down needs too: LinkOff.h.
using namespace baldur_link;
// Offsets in GCC + 0x6b000.
constexpr uint32_t kPhyReset = 0x101c, kPhyComReset = 0x1020, kPhyCsrReset = 0x1028;
constexpr uint32_t kSlaveClock = 0x020, kMasterClock = 0x030, kConfigClock = 0x040, kAuxClock = 0x044, kPhyAuxClock = 0x054, kPipeClock = 0x064;
constexpr uint32_t kRateClock = 0x074, kRateCommand = 0x078, kRateConfig = 0x07c;

constexpr uint32_t kParfSysCtrl = 0x000, kParfPmCtrl = 0x020, kParfMhiClock = 0x174, kParfWriteHalt = 0x1a8;
constexpr uint32_t kParfInterruptMask = 0x22c, kParfMsiInterrupts = 0x7f800000u;        // bits 23-30: MSI groups 0-7
constexpr uint32_t kParfDbiBase = 0x350, kParfSlaveSpace = 0x358, kParfAtuBase = 0x634, kParfDeviceType = 0x1000, kParfStreams = 0x2000, kParfStreamConfig = 0x2c00;
constexpr uint32_t kPhyStatus = 0x1414;
constexpr uint32_t kMsiAddress = 0x820, kMsiAddressHigh = 0x824, kMsiEnable = 0x828, kMsiMask = 0x82c, kMsiStatus = 0x830;
constexpr uint32_t kMsiInterrupt = 32 + 141;                                            // SPI 141 "msi0", level

Region gVotes, gGcc, gTcsr, gPins[3], gParf, gPhy, gDbi, gAtu, gConfig, gBar, gWays, gManager;
Endpoint gEndpoint;
uint32_t gRootPcie, gEndpointPcie, gEndpointBarFlags, gRootCommand;
bool gChipKept;                                                 // through a sleep, for a test: only its link is reset then
bool gChipOn, gClocksOn, gPerstUsed, gPhyOn, gTraining, gWindows, gMaster, gStopped, gLost;
volatile bool gAsleep;                                          // for a sleep of the tablet: not one of the link's registers may be read
bool there() { return !gStopped && !gLost && !gAsleep; }
uint32_t gRestored;

// ---- pins (TLMM: +0 configuration, +4 bit 0 in, bit 1 out) ----
uintptr_t pinBase(unsigned pin)
{
    for (unsigned i = 0; i < 3; ++i)
        if (pin >= kPinGroups[i].first && pin < kPinGroups[i].first + kPinGroups[i].count && gPins[i].va)
            return gPins[i].va + (pin - kPinGroups[i].first) * 0x1000u;
    return 0;
}
uint32_t pinRead(unsigned pin, uint32_t at)
{
    const uintptr_t base = pinBase(pin);
    return base ? rd32(base, at) : 0xffffffffu;
}
enum Pull : uint32_t {NoPull = 0, PullDown = 1, PullUp = 3};
void pinSet(unsigned pin, uint32_t function, Pull pull, uint32_t milliamperes, bool output)
{
    const uintptr_t base = pinBase(pin);
    if (!base) return;
    uint32_t value = rd32(base, 0) & ~0x3ffu;
    if (value & 1u << 11) value |= 1u << 12;                    // a pin that another subsystem can own (eGPIO): ours now
    wr32(base, 0, value | pull | function << 2 | (milliamperes / 2 - 1) << 6 | (output ? 1u << 9 : 0));
}
void pinWrite(unsigned pin, bool high)
{
    if (const uintptr_t base = pinBase(pin)) wr32(base, 4, high ? 2u : 0u);
}

// ---- clocks ----
void setBits(const Region &region, uint32_t at, uint32_t bits) { wr32(region.va, at, rd32(region.va, at) | bits); }
void clearBits(const Region &region, uint32_t at, uint32_t bits) { wr32(region.va, at, rd32(region.va, at) & ~bits); }

bool vote(uint32_t at, uint32_t bits)
{
    {
        const BaldurClockVotes turn;
        setBits(gVotes, at, bits);
        if ((rd32(gVotes.va, at) & bits) == bits) return true;
    }
    WLOG("clock votes +%#x: %#x of %#x", 0x52000u + at, rd32(gVotes.va, at) & bits, bits);
    return false;
}
bool domainOn(uint32_t at, const char *name)
{
    clearBits(gGcc, at, kOwnSwitch);
    for (unsigned i = 0; i < 1000; ++i) {                       // 100 ms
        if (rd32(gGcc.va, at) & 1u << 31) return true;
        IODelay(100);
    }
    WLOG("power domain of the %s stays off: %#x, votes %#x", name, rd32(gGcc.va, at), rd32(gVotes.va, kDomainVotes));
    return false;
}

// ---- link ----
uint32_t linkStatus() { return gRootPcie ? rd32(gDbi.va, gRootPcie + 0x10) >> 16 : 0; }
bool linkUp()
{
    if (gRootPcie) return baldur_link::standing(linkStatus());                          // data link layer active, and the port itself there
    const uint32_t debug0 = rd32(gDbi.va, 0x728), debug1 = rd32(gDbi.va, 0x72c);
    return (debug1 & 1u << 4) && !(debug1 & 1u << 29) && (debug0 & 0x3fu) == 0x11u;
}
uint32_t findCapability(uintptr_t config, uint8_t wanted)
{
    uint32_t at = rd32(config, 0x34) & 0xfcu;
    for (unsigned n = 0; at >= 0x40u && n < 48; ++n) {
        const uint32_t word = rd32(config, at);
        if (word == 0xffffffffu) return 0;
        if ((word & 0xffu) == wanted) return at;
        at = word >> 8 & 0xfcu;
    }
    return 0;
}
uint32_t findExtended(uintptr_t config, uint16_t wanted)
{
    uint32_t at = 0x100;
    for (unsigned n = 0; at >= 0x100u && at < 0xffcu && n < 48; ++n) {
        const uint32_t header = rd32(config, at);
        if (!header || header == 0xffffffffu) return 0;
        if ((header & 0xffffu) == wanted) return at;
        at = header >> 20 & 0xffcu;
    }
    return 0;
}

// Which SMMU stream a request of bus/device/function belongs to: a hash table in PARF (iommu-map: 0 -> 0x1400, 0x100 -> 0x1401).
uint8_t streamHash(uint16_t requester)
{
    uint8_t crc = 0;
    for (int shift = 8; shift >= 0; shift -= 8) {
        crc ^= static_cast<uint8_t>(requester >> shift);
        for (unsigned bit = 0; bit < 8; ++bit) crc = static_cast<uint8_t>(crc & 0x80u ? crc << 1 ^ 7 : crc << 1);
    }
    return crc;
}
void programStreams()
{
    clearBits(gParf, kParfStreamConfig, 1u);
    for (uint32_t i = 0; i < 256; ++i) wr32(gParf.va, kParfStreams + 4 * i, 0);
    static constexpr uint16_t kRequesters[] = {0x0000, 0x0100};
    for (uint32_t index = 0; index < 2; ++index) {
        uint8_t slot = streamHash(kRequesters[index]);
        for (unsigned n = 0; n < 256; ++n) {                    // a taken slot points to the next one
            const uint32_t value = rd32(gParf.va, kParfStreams + 4u * slot);
            if (!value) break;
            const uint8_t next = static_cast<uint8_t>(slot + 1);
            if (!(value & 0xffu)) wr32(gParf.va, kParfStreams + 4u * slot, value | next);
            slot = next;
        }
        wr32(gParf.va, kParfStreams + 4u * slot, static_cast<uint32_t>(kRequesters[index]) << 16 | index << 8);
    }
}

bool outboundWindow(uint32_t region, uint32_t type, uint64_t base, uint64_t bytes, uint64_t target)
{
    const uint32_t at = region * 0x200;
    const uint64_t last = base + bytes - 1;
    wr32(gAtu.va, at + 0x04, 0);
    wr32(gAtu.va, at + 0x08, static_cast<uint32_t>(base));
    wr32(gAtu.va, at + 0x0c, static_cast<uint32_t>(base >> 32));
    wr32(gAtu.va, at + 0x10, static_cast<uint32_t>(last));
    wr32(gAtu.va, at + 0x20, static_cast<uint32_t>(last >> 32));
    wr32(gAtu.va, at + 0x14, static_cast<uint32_t>(target));
    wr32(gAtu.va, at + 0x18, static_cast<uint32_t>(target >> 32));
    wr32(gAtu.va, at + 0x00, type);
    wr32(gAtu.va, at + 0x04, 1u << 31);
    for (unsigned i = 0; i < 100; ++i) {
        if (rd32(gAtu.va, at + 0x04) & 1u << 31) return true;
        IODelay(10);
    }
    WLOG("address window %u does not open: %#x", region, rd32(gAtu.va, at + 0x04));
    return false;
}

void writeBar()
{
    wr32(gConfig.va, 0x10, kBarBase | gEndpointBarFlags);
    if ((gEndpointBarFlags & 6u) == 4u) wr32(gConfig.va, 0x14, 0);
}

// What Linux' PCI core does with both ends after enumeration: request size, latency reports, common clock, one retraining.
void tuneLink()
{
    const uint32_t root = gRootPcie, end = gEndpointPcie;
    const uint32_t rootControl = rd32(gDbi.va, root + 0x08) & 0xffffu, endControl = rd32(gConfig.va, end + 0x08) & 0xffffu;
    wr32(gDbi.va, root + 0x08, (rootControl & ~0x7000u) | 0x200fu);                     // 512 bytes, errors reported
    wr32(gConfig.va, end + 0x08, (endControl & ~0x7000u) | 0x200fu);
    if ((rd32(gDbi.va, root + 0x24) >> 11 & 1u) && (rd32(gConfig.va, end + 0x24) >> 11 & 1u)) {
        if (const uint32_t latency = findExtended(gConfig.va, 0x18)) wr32(gConfig.va, latency + 4, 0);
        setBits(gDbi, root + 0x28, 1u << 10);
        setBits(gConfig, end + 0x28, 1u << 10);
    }
    const uint32_t endLink = rd32(gConfig.va, end + 0x10) & 0xffffu, rootLink = rd32(gDbi.va, root + 0x10) & 0xffffu;
    wr32(gConfig.va, end + 0x10, (endLink & ~3u) | 1u << 6);                            // common clock; no ASPM
    wr32(gDbi.va, root + 0x10, (rootLink & ~3u) | 1u << 6);
    for (unsigned i = 0; i < 1000 && (linkStatus() & 1u << 11); ++i) IOSleep(1);
    wr32(gDbi.va, root + 0x10, (rootLink & ~3u) | 1u << 6 | 1u << 5);                   // retrain
    unsigned ms = 0;
    uint32_t status = 0;
    do {
        IOSleep(1);
        status = linkStatus();
    } while (++ms < 1000 && ((status & 1u << 11) || !(status & 1u << 13)));
    WLOG("link retrained in %u ms: %#x (gen %u, x%u), endpoint control %#x", ms, status, status & 0xfu, status >> 4 & 0x3fu,
         rd32(gConfig.va, end + 0x08) & 0xffffu);
}

void logClocks(const char *when)
{
    WLOG("clocks %s: votes %08x %08x %08x, domains %08x %08x (%x), off bits cfg %u aux %u phy-aux %u rate %u slave %u master %u pipe %u", when,
         rd32(gVotes.va, kVotesA), rd32(gVotes.va, kVotesB), rd32(gVotes.va, kVotesC), rd32(gGcc.va, kCoreDomain), rd32(gGcc.va, kPhyDomain),
         rd32(gVotes.va, kDomainVotes), rd32(gGcc.va, kConfigClock) >> 31, rd32(gGcc.va, kAuxClock) >> 31, rd32(gGcc.va, kPhyAuxClock) >> 31,
         rd32(gGcc.va, kRateClock) >> 31, rd32(gGcc.va, kSlaveClock) >> 31, rd32(gGcc.va, kMasterClock) >> 31, rd32(gGcc.va, kPipeClock) >> 31);
}
void logPins(const char *when)
{
    WLOG("pins %s (configuration/level): enable %x/%x switch %x/%x %x/%x perst %x/%x clkreq %x/%x wake %x/%x sol %x/%x %x/%x", when,
         pinRead(WlanEnable, 0), pinRead(WlanEnable, 4), pinRead(SwitchControl, 0), pinRead(SwitchControl, 4), pinRead(WlanSwitch, 0),
         pinRead(WlanSwitch, 4), pinRead(Perst, 0), pinRead(Perst, 4), pinRead(ClockRequest, 0), pinRead(ClockRequest, 4), pinRead(Wake, 0),
         pinRead(Wake, 4), pinRead(HostSol, 0), pinRead(HostSol, 4), pinRead(DeviceSol, 0), pinRead(DeviceSol, 4));
}

}  // namespace

bool pcieMap()
{
    bool ok = mapRegion(kGccVotes, 0x1000, gVotes) && mapRegion(kGccPcie, 0x2000, gGcc) && mapRegion(kTcsrClocks, 0x1000, gTcsr) &&
              mapRegion(kGccWays, 0x1000, gWays) && mapRegion(kManagerRegisters, 0x1000, gManager);
    for (unsigned i = 0; ok && i < 3; ++i) ok = mapRegion(kTlmm + kPinGroups[i].first * 0x1000ull, kPinGroups[i].count * 0x1000ull, gPins[i]);
    if (!ok) WLOG("the clock and pin registers cannot be mapped");
    return ok;
}

void pcieLook()
{
    logClocks("as found");
    logPins("as found");
    WLOG("resets %x %x %x %x, pipe source %x, rate clock %x/%x, reference clock %x", rd32(gGcc.va, kCoreReset), rd32(gGcc.va, kPhyReset),
         rd32(gGcc.va, kPhyComReset), rd32(gGcc.va, kPhyCsrReset), rd32(gGcc.va, kPipeSource), rd32(gGcc.va, kRateCommand), rd32(gGcc.va, kRateConfig),
         rd32(gTcsr.va, kReferenceClock));
}

bool pciePowerUp()
{
    step("BT_EN low (PMIC arbiter)");
    if (const int result = baldur_wifi_bluetooth_pin_low_once()) WLOG("BT_EN could not be lowered (%d); the chip is started all the same", result);
    step("rails of the chip (RPMh)");
    if (const int result = iceland_wcn_power_get(ICELAND_WCN_WLAN)) {
        WLOG("rails of the chip: %d", result);
        return false;
    }

    step("pins and WLAN_EN");
    pinSet(ClockRequest, 1, PullUp, 2, false);
    pinSet(Wake, 0, PullUp, 2, false);
    pinWrite(HostSol, false);
    pinSet(HostSol, 0, PullDown, 4, true);
    pinSet(DeviceSol, 0, PullDown, 2, false);
    pinSet(SwitchControl, 1, PullDown, 2, false);
    pinSet(WlanSwitch, 1, PullDown, 2, false);
    pinWrite(Perst, false);                                     // the endpoint stays in reset until its link is trained
    pinSet(Perst, 0, PullDown, 2, true);
    gPerstUsed = true;
    if (!gChipKept) {
        pinWrite(WlanEnable, false);
        pinSet(WlanEnable, 0, PullUp, 16, true);
        IOSleep(10);
    }
    gChipKept = false;
    pinWrite(WlanEnable, true);
    gChipOn = true;
    IOSleep(50);
    logPins("with the chip on");

    step("rails of the PCIe PHY (RPMh)");
    if (const int result = iceland_pcie0_phy_power_get()) {
        WLOG("rails of the PCIe PHY: %d", result);
        return false;
    }
    step("power domains and clocks of PCIe 0");
    {
        const BaldurClockVotes turn;
        clearBits(gVotes, kDomainVotes, kDomainVoteBits);
    }
    if (!domainOn(kCoreDomain, "controller") || !domainOn(kPhyDomain, "PHY")) return false;
    gClocksOn = true;
    setBits(gTcsr, kReferenceClock, 1u);
    if (!vote(kVotesB, kVotesBBits) || !vote(kVotesA, kVotesABits) || !vote(kVotesC, kVotesCBits)) return false;
    IODelay(1000);
    constexpr uint32_t off = 1u << 31;
    for (unsigned i = 0;; ++i) {
        if (!((rd32(gGcc.va, kConfigClock) | rd32(gGcc.va, kAuxClock) | rd32(gGcc.va, kPhyAuxClock) | rd32(gGcc.va, kRateClock)) & off)) break;
        if (i == 400) {                                         // 20 ms
            logClocks("do not start");
            return false;
        }
        IODelay(50);
    }
    logClocks("on");
    return true;
}

bool pcieLinkUp(Endpoint &endpoint)
{
    if (!mapRegion(kParf, 0x3000, gParf) || !mapRegion(kPhy, 0x2000, gPhy) || !mapRegion(kDbi, 0x2000, gDbi) || !mapRegion(kAtu, 0x1000, gAtu) ||
        !mapRegion(kEndpointConfig, 0x1000, gConfig)) {
        WLOG("PCIe 0 cannot be mapped");
        return false;
    }

    step("resets of PCIe 0");
    wr32(gGcc.va, kRateConfig, (rd32(gGcc.va, kRateConfig) & ~0x7ffu) | 0x605u);        // 100 MHz
    setBits(gGcc, kRateCommand, 1u);
    for (unsigned i = 0; rd32(gGcc.va, kRateCommand) & 1u; ++i) {
        if (i == 100) {
            WLOG("the PHY's rate clock does not switch: %#x", rd32(gGcc.va, kRateCommand));
            return false;
        }
        IODelay(100);
    }
    wr32(gGcc.va, kPipeSource, (rd32(gGcc.va, kPipeSource) & ~3u) | 2u);                // the crystal while the PHY is not running
    wr32(gGcc.va, kPhyReset, 1);
    wr32(gGcc.va, kPhyCsrReset, 1);
    IODelay(1000);
    wr32(gGcc.va, kPhyReset, 0);
    wr32(gGcc.va, kCoreReset, 1);
    IODelay(1000);
    wr32(gGcc.va, kCoreReset, 0);
    if (rd32(gGcc.va, kPhyComReset) & 1u) {
        WLOG("the PHY's common reset was set: %#x, released", rd32(gGcc.va, kPhyComReset));
        clearBits(gGcc, kPhyComReset, 1u);
    }
    IODelay(1000);

    step("PARF of PCIe 0");
    const uint32_t foundInterrupts = rd32(gParf.va, kParfInterruptMask);
    wr32(gParf.va, kParfDeviceType, 4);                                                 // root complex
    clearBits(gParf, kParfPhyCtrl, 1u);                                                 // PHY not powered down
    wr32(gParf.va, kParfDbiBase, static_cast<uint32_t>(kDbi));
    wr32(gParf.va, kParfDbiBase + 4, static_cast<uint32_t>(kDbi >> 32));
    wr32(gParf.va, kParfAtuBase, static_cast<uint32_t>(kAtu));
    wr32(gParf.va, kParfAtuBase + 4, static_cast<uint32_t>(kAtu >> 32));
    wr32(gParf.va, kParfSlaveSpace, 0);
    wr32(gParf.va, kParfSlaveSpace + 4, 0x80000000u);
    clearBits(gParf, kParfSysCtrl, 1u << 29);
    setBits(gParf, kParfMhiClock, 1u << 4);
    setBits(gParf, kParfPmCtrl, 1u << 5);                                               // the root port never asks for L1 (upstream: the chip's loader drops out)
    setBits(gParf, kParfWriteHalt, 1u << 31);

    step("PHY of PCIe 0");
    for (const auto &reg : kPcie0PhySeq) {
        wr32(gPhy.va, reg.off, reg.val);
        if (reg.delay_us) IODelay(reg.delay_us);
    }
    gPhyOn = true;
    wr32(gGcc.va, kPipeSource, rd32(gGcc.va, kPipeSource) & ~3u);
    if (!vote(kVotesB, kPipeVote)) return false;
    wr32(gGcc.va, kPhyCsrReset, 0);
    clearBits(gPhy, kPhySoftReset, 1u);
    setBits(gPhy, kPhyStart, 3u);
    IODelay(1000);
    for (unsigned i = 0; rd32(gPhy.va, kPhyStatus) & 0x80u; ++i) {
        if (i == 200) {                                         // 20 ms
            WLOG("the PHY does not start: status %#x, pipe clock %#x", rd32(gPhy.va, kPhyStatus), rd32(gGcc.va, kPipeClock));
            return false;
        }
        IODelay(100);
    }
    if (rd32(gGcc.va, kPipeClock) & 1u << 31) {
        WLOG("the PHY runs (%#x) but its pipe clock is off: %#x", rd32(gPhy.va, kPhyStatus), rd32(gGcc.va, kPipeClock));
        return false;
    }

    step("core of PCIe 0");
    const uint32_t root = rd32(gDbi.va, 0);
    wr32(gDbi.va, 0x18, 0x00ff0100u);                                                   // buses: 0, 1 behind the port
    gRootPcie = findCapability(gDbi.va, 0x10);
    if (root == 0xffffffffu || !gRootPcie) {
        WLOG("root port %#x: no PCIe capability", root);
        return false;
    }
    setBits(gParf, kParfInterruptMask, kParfMsiInterrupts);                             // Linux: some of these SoCs gate the MSI line here
    WLOG("root port %08x, capability %#x, link abilities %08x, PHY status %#x, interrupt mask %08x -> %08x", root, gRootPcie,
         rd32(gDbi.va, gRootPcie + 0x0c), rd32(gPhy.va, kPhyStatus), foundInterrupts, rd32(gParf.va, kParfInterruptMask));

    step("link training");
    IOSleep(100);
    pinWrite(Perst, true);
    IODelay(1000);
    gTraining = true;
    setBits(gParf, kParfLtssm, 1u << 8);
    unsigned ms = 0;
    while (!linkUp() && ms < 1000) {
        IOSleep(1);
        ++ms;
    }
    WLOG("link %s after %u ms: %#x (gen %u, x%u), state %#x, wake %x, clkreq %x, sw_ctrl %x", linkUp() ? "up" : "DOWN", ms, linkStatus(),
         linkStatus() & 0xfu, linkStatus() >> 4 & 0x3fu, rd32(gParf.va, kParfLtssm) & 0x3fu, pinRead(Wake, 4), pinRead(ClockRequest, 4),
         pinRead(SwitchControl, 4));
    if (!linkUp()) return false;
    IOSleep(100);                                               // PCIe 6.6.1: a link faster than 5 GT/s gets so long before the first question
    if (const uint32_t state = rd32(gParf.va, kParfLtssm) & 0x3fu; !linkUp() || state < kStateL0 || state >= kStateL2) {
        WLOG("the link does not stay awake: %#x, state %#x, the port's orders %#x", linkStatus(), state, rd32(gDbi.va, kElbiControl));
        return false;                                           // to read over it now would stop the machine
    }

    programStreams();
    gWindows = true;
    if (!outboundWindow(0, 4, kEndpointConfig, 0x100000, 0x01000000)) return false;     // configuration space of bus 1, device 0
    step("the endpoint's configuration space");
    const uint32_t id = rd32(gConfig.va, 0);
    if (id != kPeach) {
        WLOG("the endpoint is %08x, not %08x", id, kPeach);
        return false;
    }
    gEndpointPcie = findCapability(gConfig.va, 0x10);
    const uint32_t msi = findCapability(gConfig.va, 0x05);
    if (!gEndpointPcie || !msi) {
        WLOG("the endpoint's capabilities are missing: PCIe %#x, MSI %#x", gEndpointPcie, msi);
        return false;
    }
    const uint32_t found = rd32(gConfig.va, 0x10);
    wr32(gConfig.va, 0x10, 0xffffffffu);
    const uint32_t mask = rd32(gConfig.va, 0x10), bytes = ~(mask & ~0xfu) + 1u;
    wr32(gConfig.va, 0x10, found);
    if ((mask & 1u) || !bytes || (bytes & (bytes - 1)) || bytes < 0x100000u || bytes > kBarWindow) {
        WLOG("BAR 0 has an unexpected size: mask %08x", mask);
        return false;
    }
    gEndpointBarFlags = mask & 0xeu;
    writeBar();
    gRootCommand = rd32(gDbi.va, 4) & 0xffffu;
    wr32(gDbi.va, 0x20, ((kBarBase + kBarWindow - 1) & 0xfff00000u) | (kBarBase >> 16 & 0xfff0u));
    wr32(gDbi.va, 0x24, 0x0000fff0u);                                                   // no prefetchable range behind the port
    wr32(gDbi.va, 4, gRootCommand | 2u);
    if (!outboundWindow(1, 0, kBarBase, kBarWindow, kBarBase)) return false;
    wr32(gConfig.va, 4, (rd32(gConfig.va, 4) & 0xfffbu) | 2u | 1u << 10);               // memory on, no bus master yet, no INTx
    tuneLink();
    if (!linkUp() || !mapRegion(kBarBase, bytes, gBar)) {
        WLOG("BAR 0 cannot be used (link %s)", linkUp() ? "up" : "down");
        return false;
    }
    gEndpoint = {gBar.va, bytes, id, msi};
    WLOG("WCN7860 at %08x + %#x: id %08x, revision %02x, subsystem %08x, MSI capability %#x", kBarBase, bytes, id, rd32(gConfig.va, 8) & 0xffu,
         rd32(gConfig.va, 0x2c), msi);
    endpoint = gEndpoint;
    return true;
}

void pcieBusMaster()
{
    gMaster = true;
    wr32(gDbi.va, 4, gRootCommand | 6u);
    wr32(gConfig.va, 4, (rd32(gConfig.va, 4) & 0xffffu) | 6u);
}

namespace {
struct LinkRegisters {
    uint32_t read(baldur_link::End end, uint32_t at) const { return rd32(end == baldur_link::Root ? gDbi.va : gConfig.va, at); }
    void write(baldur_link::End end, uint32_t at, uint32_t value) const { wr32(end == baldur_link::Root ? gDbi.va : gConfig.va, at, value); }
};
}  // namespace

namespace {
struct ConfigSpace {
    uint32_t read(uint32_t at) const { return rd32(gConfig.va, at); }
    void write(uint32_t at, uint32_t value) const { wr32(gConfig.va, at, value); }
};
baldur_link::EndpointState gEndpointState;                      // worker thread; from the last time the firmware ran
volatile uint32_t gByInterrupt;                                 // its messages come by themselves; 0: the receiver is asked
}  // namespace

// On the worker's thread, once the chip's firmware runs: its loader does not stand a sleeping link.
uint32_t pcieRest(uint32_t level)
{
    if (!gMaster || !there() || !linkUp()) return 0;
    LinkRegisters registers;
    const baldur_link::Places root = {gRootPcie, findExtended(gDbi.va, 0x1e), 0};
    const baldur_link::Places point = {gEndpointPcie, findExtended(gConfig.va, 0x1e), findExtended(gConfig.va, 0x18)};
    baldur_link::LinkRest<LinkRegisters> rest(registers, root, point);
    ConfigSpace space;
    gEndpointState.save(space, gEndpointPcie, gEndpoint.msiCapability);
    if (level) clearBits(gParf, kParfPmCtrl, 1u << 5);                                   // the port may agree to L1
    const uint32_t now = rest.allow(level);
    if (!now) setBits(gParf, kParfPmCtrl, 1u << 5);
    WLOG("link may sleep: asked %u, now %u (substates at %#x and %#x, latency at %#x), %#x", level, now, root.substates, point.substates, point.latency, linkStatus());
    return now;
}

// The controller's registers are read here, not the endpoint's: reading over a dead link can stop the machine.
bool pcieAlive()
{
    if (gLost || gStopped) return false;
    if (gAsleep || linkUp()) return true;
    for (unsigned ms = 1; ms <= 200; ++ms) {
        IOSleep(1);
        if (!linkUp()) continue;
        WLOG("link was down for %u ms: %#x", ms, linkStatus());
        return true;
    }
    gLost = true;
    WLOG("link lost: %#x, state %#x", linkStatus(), rd32(gParf.va, kParfLtssm) & 0x3fu);
    return false;
}

bool pcieRestoreAfterReset()
{
    if (!gMaster || !there()) return true;
    const uint32_t id = rd32(gConfig.va, 0);
    if (id != gEndpoint.id) return false;
    const uint32_t bar = rd32(gConfig.va, 0x10), command = rd32(gConfig.va, 4);
    if ((bar & ~0xfu) == kBarBase && (command & 6u) == 6u) return true;
    writeBar();
    if (ConfigSpace space; gEndpointState.known() && !gEndpointState.restore(space)) WLOG("the endpoint does not take the address of its messages back");
    __atomic_store_n(&gByInterrupt, 0u, __ATOMIC_RELEASE);      // looked for until the first one comes by itself again
    wr32(gConfig.va, 4, (command & 0xffffu) | 6u | 1u << 10);
    if (++gRestored <= 4 || !(gRestored & 63)) WLOG("the endpoint had lost BAR 0 (%08x) or its command (%04x): restored (%u)", bar, command & 0xffffu, gRestored);
    return true;
}

void pcieLinkText(char *text, size_t size)
{
    const uint32_t status = gDbi.va && !gStopped && !gAsleep ? linkStatus() : 0;
    snprintf(text, size, "gen %u x%u %04x state %x restored %u", status & 0xfu, status >> 4 & 0x3fu, status,
             gParf.va && !gStopped && !gAsleep ? rd32(gParf.va, kParfLtssm) & 0x3fu : 0, gRestored);
}

// Backwards through what was done. The power domains, the clocks and the rails stay as they are until the next restart: switching them
// off under a controller that may still have a request on the bus is the one step here that can stop the machine, and it saves little.
void pcieStop(const char *why)
{
    if (gStopped) return;
    if (gAsleep) {                                              // everything is off already
        gStopped = true;
        return;
    }
    const bool up = gTraining && linkUp();
    WLOG("radio off (%s): link %s", why, gTraining ? up ? "up" : "down" : "never started");
    gStopped = true;
    if (gWindows) {
        wr32(gDbi.va, kMsiMask, 0xffffffffu);
        wr32(gDbi.va, kMsiEnable, 0);
        if (up && gMaster && rd32(gConfig.va, 0) == kPeach) wr32(gConfig.va, 4, rd32(gConfig.va, 4) & 0xfffbu);
        wr32(gDbi.va, 4, rd32(gDbi.va, 4) & 0xfffbu);
        IOSleep(5);                                             // requests on their way
    }
    smmuUnmap();
    if (gWindows) {
        wr32(gAtu.va, 0x204, 0);
        wr32(gAtu.va, 0x004, 0);
    }
    if (gTraining) clearBits(gParf, kParfLtssm, 1u << 8);
    if (gPerstUsed) pinWrite(Perst, false);
    if (gPhyOn) {
        wr32(gGcc.va, kPipeSource, (rd32(gGcc.va, kPipeSource) & ~3u) | 2u);
        wr32(gPhy.va, kPhyStart, 0);
        setBits(gPhy, kPhySoftReset, 1u);
        wr32(gPhy.va, kPhyPowerDown, 0);
    }
    if (gChipOn) pinWrite(WlanEnable, false);
    WLOG("radio off; its power domain, clocks and rails stay on until the next restart");
}

// ---- configuration space for the core: offsets with bit 31 count from the PCIe capability ----
namespace {
bool configAt(int offset, int size, uint32_t &at)
{
    const uint32_t raw = static_cast<uint32_t>(offset);
    at = raw & 1u << 31 ? gEndpointPcie + (raw & 0x7fffffffu) : raw;
    return gConfig.va && there() && (size == 1 || size == 2 || size == 4) && at < 0x1000u && !(at & (static_cast<uint32_t>(size) - 1));
}
}  // namespace

int pcieConfigRead(int offset, int size, uint32_t *value)
{
    uint32_t at = 0;
    *value = 0xffffffffu;
    if (!configAt(offset, size, at)) return -22;
    const uint32_t word = rd32(gConfig.va, at & ~3u) >> (at & 3u) * 8;
    *value = size == 4 ? word : size == 2 ? word & 0xffffu : word & 0xffu;
    return 0;
}

int pcieConfigWrite(int offset, int size, uint32_t value)
{
    uint32_t at = 0;
    if (!configAt(offset, size, at)) return -22;
    if (size == 4) {
        wr32(gConfig.va, at, value);
        return 0;
    }
    const uint32_t shift = (at & 3u) * 8, mask = (size == 2 ? 0xffffu : 0xffu) << shift;
    uint32_t word = rd32(gConfig.va, at & ~3u);
    if ((at & ~3u) == 4u) word &= 0xffffu;                      // status bits clear when written back
    if ((at & ~3u) == gEndpointPcie + 8u || (at & ~3u) == gEndpointPcie + 0x10u) word &= 0xffffu;
    wr32(gConfig.va, at & ~3u, (word & ~mask) | (value << shift & mask));
    return 0;
}

// ---- message interrupts ----
// The root complex takes a write to the address in MSI_ADDR for itself, sets the bit of the message's number and raises SPI 141. That this
// line reaches us through the hypervisor is not proven on this SoC: until the first interrupt has brought a vector the driver polls.
namespace {
volatile uint32_t gPending, gMsiReady, gMsiMasked;
uint64_t gMsiSince, gLatchedSince;
uint32_t gLatchedAt;
bool gLatched, gToldConfirmed, gToldMissing;

void msiInterrupt(void *)
{
    if (!gMsiReady) return;
    const uint32_t status = rd32(gDbi.va, kMsiStatus);
    if (status) wr32(gDbi.va, kMsiStatus, status);              // write one to clear: the line drops
    __atomic_fetch_add(&gMsiInterrupts, 1u, __ATOMIC_RELAXED);
    static uint32_t empty;
    if (status) {
        empty = 0;
        __atomic_fetch_or(&gMsiVectors, status, __ATOMIC_RELAXED);
        __atomic_fetch_or(&gPending, status, __ATOMIC_RELEASE);
        __atomic_store_n(&gByInterrupt, 1u, __ATOMIC_RELEASE);
    } else if (++empty > 2000) {                                // a line that says nothing and never drops
        gMsiMasked = 1;
        gByInterrupt = 0;
        (void)armcpu_spi_mask(kMsiInterrupt, true);
    }
    baldur_wifi_wake();
}
}  // namespace

namespace {
uint64_t gMsiTarget;
void msiReceiver()
{
    wr32(gDbi.va, kMsiEnable, 0);
    wr32(gDbi.va, kMsiAddress, static_cast<uint32_t>(gMsiTarget));
    wr32(gDbi.va, kMsiAddressHigh, static_cast<uint32_t>(gMsiTarget >> 32));
    wr32(gDbi.va, kMsiStatus, 0xffffffffu);
    wr32(gDbi.va, kMsiMask, 0);
    gMsiReady = 1;
}
}  // namespace

int msiAttach(uint64_t target)
{
    step("message interrupts (SPI 141)");
    gMsiTarget = target;
    msiReceiver();
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t readback = 0;
    uint64_t router = 0;
    const IOReturn result = armcpu_spi_attach(kMsiInterrupt, false, msiInterrupt, nullptr, &readback, &router);
    wr32(gDbi.va, kMsiEnable, 0xffffffffu);
    if (result) gMsiMasked = 1;
    WLOG("message interrupts: target %08x:%08x enable %08x mask %08x status %08x, line %#x (enable %x, route %llx)", rd32(gDbi.va, kMsiAddressHigh),
         rd32(gDbi.va, kMsiAddress), rd32(gDbi.va, kMsiEnable), rd32(gDbi.va, kMsiMask), rd32(gDbi.va, kMsiStatus), result, readback, router);
    return result;
}

bool msiTrusted() { return gByInterrupt && !gMsiMasked; }

uint32_t msiTake()
{
    uint32_t bits = __atomic_exchange_n(&gPending, 0u, __ATOMIC_ACQ_REL);
    if (gMsiReady && !gStopped && !msiTrusted()) {
        const uint32_t status = rd32(gDbi.va, kMsiStatus);
        if (status && (!baldur_link::gone(status) || linkUp())) {   // 32 messages at once are possible, from a port that is there
            wr32(gDbi.va, kMsiStatus, status);
            __atomic_fetch_or(&gMsiVectors, status, __ATOMIC_RELAXED);
            bits |= status;
        }
    }
    return bits;
}

void msiCheck(uint64_t nowMs)
{
    if (!gMsiReady || gStopped) return;
    if (!gMsiSince) gMsiSince = nowMs;
    if (msiTrusted()) {
        if (!gToldConfirmed) {
            gToldConfirmed = true;
            WLOG("message interrupts work: %u so far, vectors %08x", gMsiInterrupts, gMsiVectors);
        }
        // The same vector latched at two looks 50 ms apart and no interrupt in between: the line has gone quiet, poll again.
        const uint32_t count = gMsiInterrupts;
        const bool latched = rd32(gDbi.va, kMsiStatus) != 0;
        if (!latched || !gLatched || count != gLatchedAt) {
            gLatched = latched;
            gLatchedAt = count;
            gLatchedSince = nowMs;
        } else if (nowMs - gLatchedSince >= 50) {
            __atomic_store_n(&gByInterrupt, 0u, __ATOMIC_RELEASE);
            gLatched = false;
            static unsigned told;
            if (told++ < 5) WLOG("message interrupts stopped after %u: polling again", count);
        }
    } else if (!gToldMissing && !gToldConfirmed && nowMs - gMsiSince >= 10000) {
        gToldMissing = true;
        WLOG("no message interrupt in 10 s (%u without a vector%s; vectors seen by polling %08x): polling goes on", gMsiInterrupts,
             gMsiMasked ? ", line off" : "", gMsiVectors);
    }
}

// ---- a sleep of the tablet ----
namespace {
struct Board {
    static const Region &region(Area area)
    {
        const Region *const all[] = {&gVotes, &gGcc, &gTcsr, &gParf, &gPhy, &gDbi, &gAtu, &gWays, &gManager};
        return *all[area];
    }
    uint32_t read(Area area, uint32_t at) const { return rd32(region(area).va, at); }
    void write(Area area, uint32_t at, uint32_t value) const { wr32(region(area).va, at, value); }
    void line(Line line, bool high) const { pinWrite(line == ChipEnable ? WlanEnable : Perst, high); }
    void memoryPath(bool on) const { (void)iceland_pcie0_memory_path(on); }
    void wait(uint32_t microseconds) const { microseconds < 1000 ? IODelay(microseconds) : IOSleep(microseconds / 1000); }
};
}  // namespace

void pcieAside()
{
    static bool done;                                           // it holds until the next restart
    if (done) return;
    done = true;
    Board board;
    const uint32_t power = board.read(Manager, kManagerPower), mask = board.read(Manager, kManagerMask);
    WLOG("the state manager beside the link: %x, mask %x as found; %s", power, mask, managerAside(board) ? "it does not count any more" : "it does NOT take that: the chip will not sleep as a whole");
}

// On the worker, when the core has stopped the firmware. The chip's reset may have taken the link down already. False: nothing was touched.
bool pcieSleep(uint32_t keep)
{
    if (!gMaster || !there()) return false;
    step("the link goes for a sleep");
    pcieAside();
    const bool up = linkUp();
    if (up) (void)pcieRest(0);
    wr32(gDbi.va, kMsiMask, 0xffffffffu);
    wr32(gDbi.va, kMsiEnable, 0);
    gMsiReady = 0;
    (void)armcpu_spi_mask(kMsiInterrupt, true);
    if (up && rd32(gConfig.va, 0) == kPeach) {
        wr32(gConfig.va, 4, rd32(gConfig.va, 4) & 0xfffbu);
        IOSleep(5);                                             // requests on their way
        clearBits(gParf, kParfPmCtrl, 1u << 5);                 // the port agrees to L1, where a function in D3hot takes the link, as in Linux: from there it goes to L2
        if (const uint32_t power = keep & ChipInD0 ? 0 : findCapability(gConfig.va, 0x01)) setBits(gConfig, power + 4, 3u);       // D3hot, as Linux before the link goes
    }
    wr32(gDbi.va, 4, rd32(gDbi.va, 4) & 0xfffbu);
    IOSleep(10);                                                // PCI PM: so long nothing may be asked of a function that changed to D3hot
    gAsleep = true;
    gChipKept = keep & KeepChip;
    __asm__ volatile("dsb sy" ::: "memory");
    Board board;
    LinkOff<Board> down(board);
    (void)down.run(up, keep);
    WLOG("PCIe 0 for a sleep: link %s, L2 %s (state %#x, %#x before, port %#x, %u ms), chip in %s, clocks %s, its memory side %s%s%s%s%s", up ? "up" : "down", down.restedFirst ? "reached" : "NOT reached",
         down.state, down.before, down.port, down.polls, keep & ChipInD0 ? "D0" : "D3hot",
         down.votesGone ? "given back" : "STILL voted for", down.memoryRests ? "stands" : "STILL WORKS",
         keep & KeepPath ? ", way to the memory kept" : "", keep & KeepMemoryClocks ? ", its clocks kept" : "", keep & KeepChip ? ", chip left on" : "",
         keep & DomainsToo ? down.domainsGone ? ", power domains off" : ", power domains STILL on" : "");
    return true;
}

// On the worker: as at the start. False: the radio is lost until the next restart.
bool pcieWake()
{
    if (!gAsleep) return there();
    gMaster = gTraining = gWindows = gPhyOn = gChipOn = false;
    const int way = iceland_pcie0_memory_path(true);
    if (way) WLOG("the way from PCIe 0 to the memory is not there (%d): the radio stays off", way);
    Endpoint endpoint;
    if (way || !pciePowerUp() || !pcieLinkUp(endpoint)) {
        gAsleep = false;
        gLost = true;
        return false;
    }
    gAsleep = false;
    ConfigSpace space;
    const uint32_t messages = endpoint.msiCapability ? space.read(endpoint.msiCapability + 4) : ~0u;
    WLOG("the chip's messages go to %08x, and to %08x from now on", messages, gEndpointState.target());
    if (!gEndpointState.restore(space)) {
        WLOG("the endpoint does not take its settings back (%s): it may not write to the memory", gEndpointState.known() ? "refused" : "none known");
        gLost = true;
        return false;
    }
    if (!smmuMap()) {                                           // it finds its entries as they were, or makes them again
        WLOG("the radio's streams have no way through the SMMU: it may not write to the memory");
        gLost = true;
        return false;
    }
    pcieBusMaster();
    __atomic_store_n(&gPending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gByInterrupt, 0u, __ATOMIC_RELEASE);      // as at the start: looked for until the first one comes by itself
    gLatched = false;
    msiReceiver();
    wr32(gDbi.va, kMsiEnable, 0xffffffffu);
    if (!gMsiMasked) (void)armcpu_spi_mask(kMsiInterrupt, false);
    return true;
}

}  // namespace baldur_wifi
