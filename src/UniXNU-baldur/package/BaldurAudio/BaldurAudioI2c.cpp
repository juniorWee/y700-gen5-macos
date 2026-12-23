// SPDX-License-Identifier: BSD-2-Clause-Patent
// The TLMM pins of the audio path and the amplifiers' I2C bus: i2c@a90000 = QUP wrapper 1, serial engine 4, in FIFO mode.
//
// From UniXNU-wuji's WujiAudioI2c.c (sister tablet, same SoC, same bus, same pins): the order pins -> clock votes -> branch status ->
// clock source -> engine, the 19.2 MHz source search and the 400 kHz timing. The transfer engine is GeniI2c.c of package/BaldurQcom.
// Different here: the vote is looked at before every transfer (Wi-Fi's driver changes other bits of the same register and there is no
// common lock), windows are IOKit mappings, and the 1.2 s pauses that wuji needed to find hangs are gone.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <machine/machine_routines.h>
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
extern "C" {
#include "GeniI2c.h"
}

namespace {

// Serial engine registers GeniI2c.h does not name (Linux qcom-geni-se.h).
constexpr uint32_t kForceDefault = 0x20, kOutputControl = 0x24, kClockGating = 0x28, kClockSelect = 0x7c, kGsiEvents = 0xe18,
                   kDmaClockGating = 0xe30, kPads = 0x908;
// 400 kHz from 19.2 MHz: divider 2, SCL high 5, low 11, cycle 22 (Linux geni_i2c_clk_map_19p2mhz).
constexpr uint32_t kClockConfig = 2u << 4 | 1u, kSclCounters = 5u << 20 | 11u << 10 | 22u;
// Wrapper 1's shared branches in GCC: core 2x, core, m_axi, s_ahb. Bit 31 of a branch register: the clock is off.
constexpr uint32_t kSharedBranches[4] = {0x2315c, 0x23148, 0x23140, 0x23144};
constexpr uint32_t kBranchOff = 0x80000000u;

volatile uint32_t *gVote, *gShared, *gSource, *gEngine;
GeniI2c gBus;
bool gOpen;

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

volatile uint32_t *pinRegisters(unsigned pin)
{
    static volatile uint32_t *known[9];
    static unsigned number[9];
    for (unsigned i = 0; i < 9; ++i) {
        if (known[i] && number[i] == pin) return known[i];
        if (known[i]) continue;
        number[i] = pin;
        return known[i] = baldur_audio_map(BA_TLMM_PA + pin * 0x1000ull, 0x1000);
    }
    return nullptr;                                 // more pins than this driver has
}

// The vote register serves PCIe 0 (Wi-Fi) as well: our bits are added with interrupts off, read back and added again if they got lost.
bool vote()
{
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        const boolean_t were = ml_set_interrupts_enabled(FALSE);
        const uint32_t now = rd(gVote, 0);
        if ((now & BA_GCC_VOTE_BITS) != BA_GCC_VOTE_BITS) wr(gVote, 0, now | BA_GCC_VOTE_BITS);
        (void)ml_set_interrupts_enabled(were);
        if ((rd(gVote, 0) & BA_GCC_VOTE_BITS) == BA_GCC_VOTE_BITS) return true;
        IODelay(10);
    }
    return false;
}

bool branchOn(const volatile uint32_t *base, uint32_t offset, uint32_t name)
{
    for (unsigned us = 0; us < 10000 && (rd(base, offset) & kBranchOff); ++us) IODelay(1);
    const uint32_t value = rd(base, offset);
    if (!(value & kBranchOff)) return true;
    BA_LOG("clock branch %#x stays off (%#x)", name, value);
    return false;
}

// Touching a serial engine without its clocks hangs the bus: every branch must report on first.
bool clocksOn()
{
    if (!vote()) {
        BA_LOG("clock vote not taken: %#x", rd(gVote, 0));
        return false;
    }
    for (uint32_t branch : kSharedBranches)
        if (!branchOn(gShared, branch & 0xfff, branch)) return false;
    return branchOn(gSource, BA_GCC_SE4_CBCR & 0xfff, BA_GCC_SE4_CBCR);
}

// A clock source configuration that gives 19.2 MHz: crystal (source 0), no M/N, divider bypass or 1.
bool crystal(uint32_t config) {return !(config & 0x3700u) && (config & 0x1fu) <= 1u;}

// The engine's CLK_SEL for 19.2 MHz: with frequency switching on, the first level that runs from the crystal; -1 if there is none.
int crystalLevel(uint32_t *config, uint32_t *switching)
{
    const uint32_t source = BA_GCC_SE4_RCG & 0xfff;
    *config = rd(gSource, source + 4);
    *switching = rd(gSource, source + 0x14);
    if (!(*switching & 1u)) return crystal(*config) ? 0 : -1;
    for (int level = 0; level < 8; ++level)
        if (crystal(rd(gSource, source + 0x1c + 4u * static_cast<uint32_t>(level)))) return level;
    return -1;
}

// Without frequency switching the source can be set directly: crystal, divider 1, then the update bit, 5 ms at most.
bool selectCrystal()
{
    const uint32_t source = BA_GCC_SE4_RCG & 0xfff;
    wr(gSource, source + 4, (rd(gSource, source + 4) & ~(0x371fu | 1u << 20)) | 1u);
    wr(gSource, source, rd(gSource, source) | 1u);
    for (unsigned us = 0; us < 5000 && (rd(gSource, source) & 1u); ++us) IODelay(1);
    return !(rd(gSource, source) & 1u) && crystal(rd(gSource, source + 4));
}

uint32_t engineRead(void *, uint32_t reg) {return rd(gEngine, reg);}
void engineWrite(void *, uint32_t reg, uint32_t value) {wr(gEngine, reg, value);}

int setUpEngine()
{
    uint32_t config = 0, switching = 0;
    int level = crystalLevel(&config, &switching);
    const uint32_t firmware = rd(gEngine, GENI_FW_REVISION), fused = rd(gEngine, GENI_IF_DISABLE), status = rd(gEngine, GENI_STATUS);
    const uint32_t clock = rd(gEngine, GENI_CLK_CFG), counters = rd(gEngine, GENI_SCL_COUNTERS);
    BA_LOG("i2c engine fw=%#x if-disable=%#x status=%#x clk=%#x scl=%#x sel=%#x dma=%#x gsi=%#x; source cfg=%#x dfs=%#x level=%d", firmware,
           fused, status, clock, counters, rd(gEngine, kClockSelect), rd(gEngine, GENI_DMA_MODE), rd(gEngine, kGsiEvents), config,
           switching, level);
    if (((firmware >> 8) & 0xffu) != GENI_PROTO_I2C) return -19;    // the boot loader left no I2C firmware in it
    if (status & 1u) return -16;                                    // a command is running: somebody else drives this bus
    if (fused & 1u) return -95;                                     // FIFO mode is fused off
    if (!(clock & 1u) || !counters) {
        if (level < 0 && !(switching & 1u) && selectCrystal()) level = 0;
        if (level < 0) return -5;
        wr(gEngine, kClockGating, rd(gEngine, kClockGating) | 0x7fu);
        wr(gEngine, kDmaClockGating, rd(gEngine, kDmaClockGating) | 0xfu);
        wr(gEngine, kOutputControl, 0x7fu);
        wr(gEngine, kForceDefault, 1u);
        wr(gEngine, kClockSelect, static_cast<uint32_t>(level));
        wr(gEngine, GENI_CLK_CFG, kClockConfig);
        wr(gEngine, GENI_SCL_COUNTERS, kSclCounters);
    }
    wr(gEngine, kGsiEvents, 0);
    const GeniIo io = {engineRead, engineWrite, nullptr};
    uint32_t seen = 0;
    if (geni_i2c_prepare(&gBus, &io, 0, &seen)) return -6;
    BA_LOG("i2c ready: config=%#x scl=%#x fifo=%u/%u words pads=%#x", seen, rd(gEngine, GENI_SCL_COUNTERS), gBus.tx_fifo_words,
           gBus.rx_fifo_words, rd(gEngine, kPads));
    return 0;
}

}  // namespace

extern "C" volatile uint32_t *baldur_audio_map(uint64_t physical, uint64_t bytes)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;     // never released
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}

extern "C" bool baldur_audio_pin_read(unsigned pin, uint32_t *control, uint32_t *io)
{
    const volatile uint32_t *registers = pinRegisters(pin);
    if (!registers) return false;
    *control = rd(registers, 0);
    *io = rd(registers, 4);
    return true;
}

extern "C" bool baldur_audio_pin(unsigned pin, unsigned function, unsigned pull, unsigned milliamps, int out)
{
    volatile uint32_t *registers = pinRegisters(pin);
    if (!registers) return false;
    if (out >= 0) wr(registers, 4, out ? 2u : 0u);                  // the level first, then the output driver
    uint32_t control = (rd(registers, 0) & ~0x3ffu) | pull | function << 2 | (milliamps / 2 - 1) << 6 | (out >= 0 ? 1u << 9 : 0u);
    if (control & 1u << 11) control |= 1u << 12;                    // a pin the low-power island can own: claim it, as Linux does
    wr(registers, 0, control);
    return rd(registers, 0) == control;
}

extern "C" int baldur_audio_i2c_open(void)
{
    if (gOpen) return 0;
    if (!gVote) gVote = baldur_audio_map(BA_GCC_PA + BA_GCC_VOTE, 4);
    if (!gShared) gShared = baldur_audio_map(BA_GCC_PA + (kSharedBranches[0] & ~0xfffu), 0x1000);
    if (!gSource) gSource = baldur_audio_map(BA_GCC_PA + (BA_GCC_SE4_CBCR & ~0xfffu), 0x1000);
    if (!gVote || !gShared || !gSource) return -12;

    uint32_t data = 0, clock = 0, dataIo = 0, clockIo = 0;
    if (!baldur_audio_pin_read(BA_PIN_SDA, &data, &dataIo) || !baldur_audio_pin_read(BA_PIN_SCL, &clock, &clockIo)) return -12;
    BA_LOG("i2c pins %u=%#x/%#x %u=%#x/%#x vote=%#x", BA_PIN_SDA, data, dataIo, BA_PIN_SCL, clock, clockIo, rd(gVote, 0));
    if (!((data >> 2) & 0xfu)) (void)baldur_audio_pin(BA_PIN_SDA, 1, BaPullUp, 2, -1);
    if (!((clock >> 2) & 0xfu)) (void)baldur_audio_pin(BA_PIN_SCL, 1, BaPullUp, 2, -1);

    if (!clocksOn()) return -110;
    if (!gEngine) gEngine = baldur_audio_map(BA_SE4_PA, BA_SE4_BYTES);
    if (!gEngine) return -12;
    const int result = setUpEngine();
    gOpen = !result;
    return result;
}

extern "C" int baldur_audio_i2c(uint8_t address, const uint8_t *w, unsigned nw, uint8_t *r, unsigned nr)
{
    static unsigned complaints;
    if (!gOpen) return -6;
    if (!w || !nw || nw > (nr ? 4u : 8u) || nr > 4u || (nr && !r)) return -22;
    if ((rd(gVote, 0) & BA_GCC_VOTE_BITS) != BA_GCC_VOTE_BITS && !clocksOn()) return -110;
    gBus.address = address;
    if (nr ? geni_i2c_start_read_bytes(&gBus, w, nw, nr) : geni_i2c_start_write_bytes(&gBus, w, nw)) return -16;
    int result = GeniPending;
    for (unsigned stage = 0; stage < 3 && result == GeniPending; ++stage) {     // the transfer, its cancel, its abort: 20 ms each
        for (unsigned step = 0; step < 1000 && result == GeniPending; ++step) {
            result = geni_i2c_poll(&gBus);
            if (result == GeniPending) IODelay(20);
        }
        if (result == GeniPending) result = geni_i2c_timeout(&gBus);
    }
    if (result == GeniDone) {
        for (unsigned i = 0; i < nr; ++i) r[i] = static_cast<uint8_t>(gBus.rx >> (8 * i));
        return 0;
    }
    // The engine reports the end of the failed command a little later; left alone it would fail the next transfer.
    uint32_t late = rd(gEngine, GENI_M_IRQ_STATUS);
    for (unsigned i = 0; i < 50 && !((late | gBus.error_status) & GENI_M_CMD_DONE); ++i) {
        IODelay(20);
        late |= rd(gEngine, GENI_M_IRQ_STATUS);
    }
    wr(gEngine, GENI_M_IRQ_CLEAR, 0xffffffffu);
    native_audio_stats[13] = native_audio_stats[13] + 1;
    if (complaints++ < 12)
        BA_LOG("i2c %#x register %#x failed: error=%u status=%#x late=%#x", address, w[0], gBus.error, gBus.error_status, late);
    return gBus.error == GeniErrTimeout ? -110 : -5;
}
