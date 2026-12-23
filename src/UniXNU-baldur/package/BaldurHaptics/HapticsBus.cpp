// SPDX-License-Identifier: BSD-2-Clause-Patent
// Order as in BaldurAudioI2c.cpp (the speaker amplifiers sit on engine 4 of the same wrapper): pins, clock votes, every branch reports "on",
// clock source, engine. Touching an engine without its clocks hangs the machine, so the vote is looked at again before every transfer.
//
// GCC's vote register 0x52008 is shared: Wi-Fi's PCIe port (bits 0 to 6), the amplifiers' engine (26) and the wrapper's own clocks (18 to 21,
// which BaldurAudio sets as well). There is no lock for it between our drivers. Bits are only ever added here, with interrupts off, then read
// back and added again if somebody else's write swallowed them.
#include "HapticsBus.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <machine/machine_routines.h>
extern "C" {
#include "GeniI2c.h"
}

using baldur_haptics::HapticsBus;
#define BH_LOG(format, ...) IOLog("BALDUR Haptics: " format "\n", ##__VA_ARGS__)

namespace {

// live.dts: i2c@a98000, clocks <gcc 0x5d>; offsets from Linux gcc-kaanapali.c (gcc_qupv3_wrap1_s6_clk and _src, gcc_qupv3_wrap1_core*_clk).
constexpr uint64_t kEnginePa = 0xa98000, kGccPa = 0x100000, kPinsPa = 0x0f100000;
constexpr uint32_t kVotePage = 0x52000, kVoteAt = 0x8, kVotes = 1u << 18 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 28;
constexpr uint32_t kSharedPage = 0x23000, kEnginePage = 0x18000, kShared[4] = {0x15c, 0x148, 0x140, 0x144};     // core 2x, core, m_axi, s_ahb
constexpr uint32_t kBranch = 0x644, kSource = 0x654, kOff = 1u << 31;
// live.dts: qupv3_se6_i2c_sda_active / _scl_active (56, 57: function 1, 2 mA, pull-up, strong I2C pull-up), vib_reset_l / _r (216, 215).
constexpr unsigned kData = 56, kClock = 57, kResetPin[HapticsBus::Motors] = {216, 215};
constexpr uint32_t kPull = 3u, kFunction = 0xfu << 2, kDrive = 7u << 6, kOutput = 1u << 9, kIsland = 1u << 11, kFromIsland = 1u << 12,
                   kI2cPull = 1u << 13;
// Serial engine registers GeniI2c.h does not name (Linux qcom-geni-se.h).
constexpr uint32_t kForceDefault = 0x20, kOutputControl = 0x24, kClockGating = 0x28, kClockSelect = 0x7c, kGsiEvents = 0xe18, kDmaClockGating = 0xe30;
// 400 kHz from 19.2 MHz: divider 2, SCL high 5, low 11, cycle 22 (Linux geni_i2c_clk_map_19p2mhz). The device tree says 1 MHz; no need.
constexpr uint32_t kClockConfig = 2u << 4 | 1u, kSclCounters = 5u << 20 | 11u << 10 | 22u;

volatile uint32_t *gVote, *gShared, *gGcc, *gEngine, *gData, *gClock, *gReset[HapticsBus::Motors];
GeniI2c gBus;

inline uint32_t rd(const volatile uint32_t *base, uint32_t offset)
{
    const uint32_t value = base[offset / 4];
    __asm__ volatile("dmb oshld" ::: "memory");
    return value;
}
inline void wr(volatile uint32_t *base, uint32_t offset, uint32_t value)
{
    __asm__ volatile("dmb oshst" ::: "memory");
    base[offset / 4] = value;
    __asm__ volatile("dsb osh" ::: "memory");
}
volatile uint32_t *map(uint64_t physical, uint64_t bytes)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    IOMemoryMap *mapped = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;      // kept for good
    if (memory) memory->release();
    return mapped ? reinterpret_cast<volatile uint32_t *>(mapped->getVirtualAddress()) : nullptr;
}

bool voted() {return (rd(gVote, kVoteAt) & kVotes) == kVotes;}
bool on(const volatile uint32_t *page, uint32_t offset, uint32_t name)
{
    for (unsigned us = 0; us < 10000 && (rd(page, offset) & kOff); ++us) IODelay(1);
    const uint32_t value = rd(page, offset);
    if (value & kOff) BH_LOG("clock branch %#x stays off (%#x)", name + offset, value);
    return !(value & kOff);
}
bool clocksOn()
{
    for (unsigned attempt = 0; attempt < 8 && !voted(); ++attempt) {
        const boolean_t were = ml_set_interrupts_enabled(FALSE);
        wr(gVote, kVoteAt, rd(gVote, kVoteAt) | kVotes);
        (void)ml_set_interrupts_enabled(were);
        IODelay(10);
    }
    if (!voted()) {
        BH_LOG("clock vote not taken: %#x", rd(gVote, kVoteAt));
        return false;
    }
    for (uint32_t branch : kShared)
        if (!on(gShared, branch, kSharedPage)) return false;
    return on(gGcc, kBranch, kEnginePage);
}

// A clock source configuration that gives 19.2 MHz: crystal (source 0), no M/N, divider bypass or 1.
bool crystal(uint32_t config) {return !(config & 0x3700u) && (config & 0x1fu) <= 1u;}
// The engine's clock level that runs from the crystal; -1: there is none, or it could not be chosen.
int crystalLevel(uint32_t *config, uint32_t *levels)
{
    *config = rd(gGcc, kSource + 4);
    *levels = rd(gGcc, kSource + 0x14);
    if (*levels & 1u) {
        for (int level = 0; level < 8; ++level)
            if (crystal(rd(gGcc, kSource + 0x1c + 4u * uint32_t(level)))) return level;
        return -1;
    }
    if (crystal(*config)) return 0;
    wr(gGcc, kSource + 4, (*config & ~(0x371fu | 1u << 20)) | 1u);
    wr(gGcc, kSource, rd(gGcc, kSource) | 1u);
    for (unsigned us = 0; us < 5000 && (rd(gGcc, kSource) & 1u); ++us) IODelay(1);
    return !(rd(gGcc, kSource) & 1u) && crystal(rd(gGcc, kSource + 4)) ? 0 : -1;
}

uint32_t engineRead(void *, uint32_t reg) {return rd(gEngine, reg);}
void engineWrite(void *, uint32_t reg, uint32_t value) {wr(gEngine, reg, value);}

int openEngine()
{
    const uint32_t firmware = rd(gEngine, GENI_FW_REVISION), fused = rd(gEngine, GENI_IF_DISABLE), status = rd(gEngine, GENI_STATUS),
                   clock = rd(gEngine, GENI_CLK_CFG), counters = rd(gEngine, GENI_SCL_COUNTERS);
    BH_LOG("i2c engine: firmware %#x, fifo off %#x, status %#x, clock %#x, scl %#x", firmware, fused, status, clock, counters);
    if (((firmware >> 8) & 0xffu) != GENI_PROTO_I2C) return -19;        // the boot loader left no I2C firmware in it
    if (status & GENI_M_CMD_ACTIVE) return -16;                         // a command is running: somebody else drives this bus
    if (fused & 1u) return -95;
    if (!(clock & 1u) || !counters) {
        uint32_t config = 0, levels = 0;
        const int level = crystalLevel(&config, &levels);
        if (level < 0) {
            BH_LOG("no 19.2 MHz for the engine: source %#x, levels %#x", config, levels);
            return -5;
        }
        wr(gEngine, kClockGating, rd(gEngine, kClockGating) | 0x7fu);
        wr(gEngine, kDmaClockGating, rd(gEngine, kDmaClockGating) | 0xfu);
        wr(gEngine, kOutputControl, 0x7fu);
        wr(gEngine, kForceDefault, 1u);
        wr(gEngine, kClockSelect, uint32_t(level));
        wr(gEngine, GENI_CLK_CFG, kClockConfig);
        wr(gEngine, GENI_SCL_COUNTERS, kSclCounters);
    }
    wr(gEngine, kGsiEvents, 0);
    const GeniIo io = {engineRead, engineWrite, nullptr};
    return geni_i2c_prepare(&gBus, &io, 0, nullptr) ? -6 : 0;
}

}  // namespace

int HapticsBus::open(bool change)
{
    gData = map(kPinsPa + kData * 0x1000ull, 0x1000);
    gClock = map(kPinsPa + kClock * 0x1000ull, 0x1000);
    for (unsigned m = 0; m < Motors; ++m) gReset[m] = map(kPinsPa + kResetPin[m] * 0x1000ull, 0x1000);
    gVote = map(kGccPa + kVotePage, 0x1000);
    gShared = map(kGccPa + kSharedPage, 0x1000);
    gGcc = map(kGccPa + kEnginePage, 0x1000);
    if (!gData || !gClock || !gReset[Right] || !gReset[Left] || !gVote || !gShared || !gGcc) return -12;
    BH_LOG("pins (setting/level): data %#x/%u, clock %#x/%u, reset right %#x/%u, left %#x/%u; clock votes %#x", rd(gData, 0), rd(gData, 4) & 1u,
           rd(gClock, 0), rd(gClock, 4) & 1u, rd(gReset[Right], 0), rd(gReset[Right], 4) & 1u, rd(gReset[Left], 0), rd(gReset[Left], 4) & 1u,
           rd(gVote, kVoteAt));
    volatile uint32_t *const wires[] = {gData, gClock};
    for (volatile uint32_t *pin : wires) {
        const uint32_t now = rd(pin, 0), wanted = (now & ~(kPull | kFunction | kDrive | kOutput)) | kPull | 1u << 2 | kI2cPull;
        if (now != wanted && (change || !(now & kFunction))) wr(pin, 0, wanted);        // looking needs the bus as well, but no more than that
    }
    if (!clocksOn()) return -110;
    if (!(gEngine = map(kEnginePa, 0x4000))) return -12;
    return openEngine();
}

bool HapticsBus::awake(unsigned motor) const {return rd(gReset[motor], 4) & 1u;}

void HapticsBus::quiet(unsigned motor)
{
    volatile uint32_t *pin = gReset[motor];
    if (!pin) return;
    wr(pin, 4, 0);                                                      // the level first, then the output driver
    uint32_t setting = (rd(pin, 0) & ~(kPull | kFunction | kDrive)) | kPull | kOutput;     // GPIO, 2 mA, the pull-up of the device tree
    if (setting & kIsland) setting |= kFromIsland;                      // a pin the low-power island can own: claimed, as Linux does
    wr(pin, 0, setting);
}
void HapticsBus::restart(unsigned motor)
{
    quiet(motor);
    IOSleep(2);
    wr(gReset[motor], 4, 2);
    IOSleep(10);
}

int HapticsBus::write(uint8_t address, const uint8_t *bytes, unsigned n) {return transfer(address, bytes, n, nullptr, 0);}
int HapticsBus::read(uint8_t address, uint8_t reg, uint8_t *bytes, unsigned n) {return transfer(address, &reg, 1, bytes, n);}
void HapticsBus::wait(unsigned us)
{
    if (us < 1000) IODelay(us);
    else IOSleep((us + 999) / 1000);
}

int HapticsBus::transfer(uint8_t address, const uint8_t *out, unsigned outBytes, uint8_t *in, unsigned inBytes)
{
    static unsigned complaints;
    if (!voted() && !clocksOn()) return -110;
    gBus.address = address;
    if (inBytes ? geni_i2c_start_read_buffer(&gBus, out, outBytes, in, inBytes) : geni_i2c_start_write_buffer(&gBus, out, outBytes)) return -16;
    int result = GeniPending;
    // The transfer (the longest here takes 0.9 ms), its cancel, its abort: 5 ms each.
    for (unsigned stage = 0; stage < 3 && result == GeniPending; ++stage) {
        for (unsigned step = 0; step < 500 && result == GeniPending; ++step) {
            result = geni_i2c_poll(&gBus);
            if (result == GeniPending) IODelay(10);
        }
        if (result == GeniPending) result = geni_i2c_timeout(&gBus);
    }
    if (result == GeniDone) return 0;
    // The engine reports the end of the failed command a little later; left alone it would fail the next transfer.
    uint32_t late = rd(gEngine, GENI_M_IRQ_STATUS);
    for (unsigned i = 0; i < 50 && !((late | gBus.error_status) & GENI_M_CMD_DONE); ++i) {
        IODelay(20);
        late |= rd(gEngine, GENI_M_IRQ_STATUS);
    }
    wr(gEngine, GENI_M_IRQ_CLEAR, 0xffffffffu);
    if (complaints++ < 12) BH_LOG("i2c %#x register %#x failed: error %u, status %#x, late %#x", address, out[0], gBus.error, gBus.error_status, late);
    return gBus.error == GeniErrTimeout ? -110 : -5;
}
