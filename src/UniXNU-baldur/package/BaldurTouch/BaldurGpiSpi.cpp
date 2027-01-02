// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include "BaldurGpiSpi.h"
#include "../BaldurQcom/PlainIo.h"

extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);

namespace {

constexpr uint64_t kSmmuBase = 0x15000000;                          // apps SMMU
constexpr uint64_t kGpiBase = 0x01a00000 + 0x10000 + 0x4000 * 1;    // gpi_dma4, execution environment 0, GPII 1
constexpr uint16_t kStreams[2] = {0x536, 0x523};                    // device tree: gpi_dma4, qupv3_4
constexpr uint32_t kDmaSize = 0x6000, kEvents = 0x0000, kTxBuf = 0x2000, kRxBuf = 0x4000, kXferMax = 0x2000;
constexpr uint32_t kRing = 64, kEventRing = 256;
constexpr uint32_t ringOff(unsigned k) { return 0x1000u + 0x400u * k; }
constexpr uint32_t chan(unsigned k) { return 0x80u * k; }           // channel context: 0 transmit, 1 receive
constexpr uint32_t doorbell(unsigned k) { return 0x2000u + 8u * k; }
constexpr uint32_t kEvent = 0x1000, kEventDoorbell = 0x2100, kGpii = 0x3000;

volatile uint32_t *gSe, *gGpi, *gSmmu;
volatile uint8_t *gDma;
uint64_t gDmaPa;
unsigned gWrite[2], gEventRead, gLevel, gDivider, gFailures;
bool gDead;

volatile uint32_t *mapWindow(uint64_t pa, uint64_t size)   // for the life of the system
{
    IODeviceMemory *m = IODeviceMemory::withRange(pa, size);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(m);
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}
uint32_t rd(volatile uint32_t *w, uint32_t off)
{
    const uint32_t v = baldur_io::load32(reinterpret_cast<uintptr_t>(w) + off);
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
}
void wr(volatile uint32_t *w, uint32_t off, uint32_t v)
{
    __asm__ volatile("dmb oshst" ::: "memory");
    baldur_io::put32(reinterpret_cast<uintptr_t>(w) + off, v);
    __asm__ volatile("dsb osh" ::: "memory");
}
void next(const char *what)   // before the first access to a block: a bus hang leaves this as the last line
{
    IOLog("BALDUR Touch: next: %s\n", what);
    IOSleep(50);
}
void sync(uint32_t off, uint32_t len) { flush_dcache64(addr64_t(gDmaPa + off), len, 1); }

uint32_t streamMatch(uint16_t id, uint32_t count)   // the stream match register that holds id, or count
{
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t smr = rd(gSmmu, 0x800 + 4 * i);
        if ((smr & 0x80000000u) && !((id ^ smr) & ~(smr >> 16) & 0x7fffu)) return i;
    }
    return count;
}

// Our two streams share a context the boot firmware left one to one (translation off, stage 2 bypassed): the one of its other GPI
// (0xb6, as wuji), else of QUP 1, UFS or USB, else any such.
bool smmuStreams()
{
    const uint32_t idr1 = rd(gSmmu, 0x24), count = rd(gSmmu, 0x20) & 0xffu;
    const uint64_t page = (idr1 & 0x80000000u) ? 0x10000 : 0x1000, banks = page << (((idr1 >> 28) & 7u) + 1);
    const uint32_t bankCount = idr1 & 0xffu;
    IOLog("BALDUR Touch: smmu cr0=%#x idr1=%#x matches=%u banks=%u fault=%#x\n", rd(gSmmu, 0), idr1, count, bankCount, rd(gSmmu, 0x48));
    volatile uint32_t *gr1 = mapWindow(kSmmuBase + page, 0x1000), *cb = mapWindow(kSmmuBase + banks, bankCount * page);
    if (!gr1 || !cb || count > 128u) return false;
    auto oneToOne = [&](uint32_t i) {
        const uint32_t s2cr = rd(gSmmu, 0xc00 + 4 * i), bank = s2cr & 0xffu;
        if (((s2cr >> 16) & 3u) != 0 || bank >= bankCount) return false;
        return ((rd(gr1, 4 * bank) >> 16) & 3u) == 1u && !(rd(cb, uint32_t(bank * page)) & 1u);
    };
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t smr = rd(gSmmu, 0x800 + 4 * i), s2cr = rd(gSmmu, 0xc00 + 4 * i), bank = s2cr & 0xffu;
        if (smr & 0x80000000u)
            IOLog("BALDUR Touch: smmu match %u: %#x -> %#x cbar=%#x sctlr=%#x%s\n", i, smr, s2cr, bank < bankCount ? rd(gr1, 4 * bank) : 0,
                  bank < bankCount ? rd(cb, uint32_t(bank * page)) : 0, oneToOne(i) ? " one to one" : "");
    }
    uint32_t like = count;
    static constexpr uint16_t kLike[] = {0xb6, 0xa3, 0x60, 0x40};
    for (uint16_t id : kLike) {
        const uint32_t i = streamMatch(id, count);
        if (i < count && oneToOne(i)) { like = i; break; }
    }
    for (uint32_t i = 0; i < count && like == count; ++i)
        if ((rd(gSmmu, 0x800 + 4 * i) & 0x80000000u) && oneToOne(i)) like = i;
    for (uint16_t id : kStreams) {
        uint32_t i = streamMatch(id, count);
        if (i < count) {
            if (oneToOne(i)) continue;
            IOLog("BALDUR Touch: smmu stream %#x already translated by match %u\n", id, i);
            return false;
        }
        for (i = 0; i < count && (rd(gSmmu, 0x800 + 4 * i) & 0x80000000u); ++i) {}
        if (i == count || like == count) {
            IOLog("BALDUR Touch: smmu has no %s\n", i == count ? "free match" : "one-to-one context");
            return false;
        }
        const uint32_t s2cr = rd(gSmmu, 0xc00 + 4 * like);
        IOLog("BALDUR Touch: smmu stream %#x: match %u -> %#x (as match %u)\n", id, i, s2cr, like);
        IOSleep(50);
        wr(gSmmu, 0xc00 + 4 * i, s2cr);
        wr(gSmmu, 0x800 + 4 * i, 0x80000000u | id);
        if (streamMatch(id, count) != i) return false;
    }
    return true;
}

uint32_t state(uint32_t context) { return (rd(gGpi, context) >> 20) & 0xfu; }
bool command(uint32_t reg, uint32_t v, uint32_t context, uint32_t want)
{
    wr(gGpi, kGpii + reg, v);
    for (unsigned us = 0; us < 50000; ++us) {
        const uint32_t s = state(context);
        if (s == want) {
            wr(gGpi, kGpii + 0xa0, rd(gGpi, kGpii + 0x90));
            wr(gGpi, kGpii + 0xa4, rd(gGpi, kGpii + 0x94));
            return true;
        }
        if (s == 0xfu) break;
        IODelay(1);
    }
    IOLog("BALDUR Touch: gpi command %#x: state %#x, want %u, error log %#x\n", v, state(context), want, rd(gGpi, kGpii + 0x200));
    return false;
}

bool gpiStart()   // stop and reset both channels and the event ring, then allocate and start them
{
    const uint32_t lo = uint32_t(gDmaPa), hi = uint32_t(gDmaPa >> 32);
    for (unsigned k = 0; k < 2; ++k) {
        if (state(chan(k)) == 2u) (void)command(0x08, (2u << 24) | k, chan(k), 3);
        if (state(chan(k))) {
            (void)command(0x08, (9u << 24) | k, chan(k), 1);
            wr(gGpi, kGpii + 0x08, (10u << 24) | k);
            IODelay(1000);
        }
    }
    if (state(kEvent)) {
        (void)command(0x10, 9u << 24, kEvent, 1);
        wr(gGpi, kGpii + 0x10, 10u << 24);
        IODelay(1000);
    }
    bzero(const_cast<uint8_t *>(gDma), kDmaSize);
    sync(0, kDmaSize);
    static constexpr struct { uint32_t reg, value; } kIrq[] = {
        {0x88, 0x4f}, {0xb8, 1}, {0x98, 3}, {0x9c, 1}, {0x108, 1}, {0x120, 0xf}, {0x188, 0}, {0x18c, 0}, {0x400, 0}, {0x404, 0},
        {0x180, 1}, {0x200, 0}};
    for (const auto &r : kIrq) wr(gGpi, kGpii + r.reg, r.value);
    if (!command(0x10, 0, kEvent, 1)) return false;
    wr(gGpi, kEvent + 0x00, 0x10010002u);
    wr(gGpi, kEvent + 0x04, kEventRing * 16);
    wr(gGpi, kEvent + 0x08, lo + kEvents);
    wr(gGpi, kEvent + 0x0c, hi);
    wr(gGpi, kEventDoorbell + 4, hi);
    for (uint32_t o = 0x20; o <= 0x34; o += 4) wr(gGpi, kEvent + o, 0);
    gEventRead = 0;
    wr(gGpi, kEventDoorbell, lo + kEvents + kEventRing * 16 - 16);
    for (unsigned k = 0; k < 2; ++k) {
        if (!command(0x08, k, chan(k), 1)) return false;
        wr(gGpi, chan(k) + 0x00, k ? 0x10000002u : 0x1000000au);
        wr(gGpi, chan(k) + 0x04, kRing * 16);
        wr(gGpi, chan(k) + 0x08, lo + ringOff(k));
        wr(gGpi, chan(k) + 0x0c, hi);
        wr(gGpi, doorbell(k) + 4, hi);
        wr(gGpi, chan(k) + 0x60, k ? 0x00000010u : 0x00010010u);   // the paired channel, protocol 1 (SPI), serial engine 0
        for (uint32_t o = 0x64; o <= 0x6c; o += 4) wr(gGpi, chan(k) + o, 0);
        wr(gGpi, chan(k) + 0x5c, 1);
        gWrite[k] = 0;
    }
    for (unsigned k = 0; k < 2; ++k)
        if (!command(0x08, (1u << 24) | k, chan(k), 2)) return false;
    return true;
}

void element(unsigned k, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3)
{
    const uint32_t at = ringOff(k) + 16 * gWrite[k];
    auto *t = reinterpret_cast<volatile uint32_t *>(gDma + at);
    t[0] = d0;
    t[1] = d1;
    t[2] = d2;
    t[3] = d3;
    sync(at, 16);
    gWrite[k] = (gWrite[k] + 1) % kRing;
}
void ring(unsigned k)
{
    __asm__ volatile("dsb sy" ::: "memory");
    wr(gGpi, doorbell(k), uint32_t(gDmaPa) + ringOff(k) + 16 * gWrite[k]);
}

int waitDone()   // the end-of-transfer event of both channels
{
    unsigned seen = 0;
    for (unsigned us = 0; us < 50000; ++us) {
        const uint32_t hw = rd(gGpi, kEvent + 0x10);
        if (hw == uint32_t(gDmaPa) + kEvents + 16 * gEventRead) {
            IODelay(1);
            continue;
        }
        if (hw < uint32_t(gDmaPa) + kEvents || hw >= uint32_t(gDmaPa) + kEvents + 16 * kEventRing || (hw & 15u)) return -3;
        bool bad = false;
        while (hw != uint32_t(gDmaPa) + kEvents + 16 * gEventRead) {
            sync(kEvents + 16 * gEventRead, 16);
            auto *e = reinterpret_cast<volatile uint32_t *>(gDma + kEvents + 16 * gEventRead);
            const uint32_t d2 = e[2], d3 = e[3], code = d2 >> 24, type = (d3 >> 16) & 0xffu, ch = d3 >> 24;
            gEventRead = (gEventRead + 1) % kEventRing;
            if (code == 16u || type == 0xffu || ch >= 2u) {
                bad = true;
                if (gFailures < 10u) IOLog("BALDUR Touch: gpi event %#x %#x\n", d2, d3);
            } else if (type == 0x22u && code == 2u) {
                seen |= 1u << ch;
            }
        }
        wr(gGpi, kEventDoorbell, uint32_t(gDmaPa) + kEvents + 16 * ((gEventRead + kEventRing - 1) % kEventRing));
        wr(gGpi, kGpii + 0xc0, 1);
        if (bad) return -1;
        if (seen == 3u) return 0;
    }
    return -2;
}

}  // namespace

bool baldur_gpi_spi_start(volatile uint32_t *se, unsigned dfsLevel, unsigned divider)
{
    gSe = se;
    gLevel = dfsLevel;
    gDivider = divider;
    if (((rd(gSe, 0x68) >> 8) & 0xffu) != 1u || (rd(gSe, 0x40) & 1u)) {
        IOLog("BALDUR Touch: serial engine not SPI or busy (fw=%#x status=%#x)\n", rd(gSe, 0x68), rd(gSe, 0x40));
        return false;
    }
    if (!gGpi) gGpi = mapWindow(kGpiBase, 0x4000);              // once, like the memory: it is started again after failures
    if (!gSmmu) gSmmu = mapWindow(kSmmuBase, 0x1000);
    if (!gGpi || !gSmmu) return false;
    gDead = false, gFailures = 0;
    next("SMMU");
    if (!smmuStreams()) return false;
    static IOBufferMemoryDescriptor *memory;
    if (!memory) memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), kDmaSize, 0x0000000ffffff000ull);
    if (!memory) return false;
    gDma = static_cast<volatile uint8_t *>(memory->getBytesNoCopy());   // cacheable: an uncached page hung wuji
    gDmaPa = memory->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!gDma || !gDmaPa || (gDmaPa & 0xfffu)) return false;

    next("GPI DMA engine");
    IOLog("BALDUR Touch: gpi before: channels %#x %#x event %#x error log %#x, memory %#llx\n", rd(gGpi, chan(0)), rd(gGpi, chan(1)),
          rd(gGpi, kEvent), rd(gGpi, kGpii + 0x200), gDmaPa);
    // geni_se_select_mode(GPI DMA): interrupts off and cleared, default outputs, DMA mode, the four GSI event sources.
    wr(gSe, 0xe18, 0);
    static constexpr uint32_t kClear[] = {0x618, 0x648, 0xc44, 0xd44};
    for (uint32_t clear : kClear) wr(gSe, clear, 0xffffffffu);
    wr(gSe, 0x28, rd(gSe, 0x28) | 0x7fu);
    wr(gSe, 0xe30, rd(gSe, 0xe30) | 0xfu);
    wr(gSe, 0x24, 0x7fu);
    wr(gSe, 0x20, 1);
    wr(gSe, 0xe1c, 0);
    wr(gSe, 0x614, rd(gSe, 0x614) & ~((1u << 0) | (1u << 26) | (1u << 27) | (1u << 30)));
    wr(gSe, 0x644, rd(gSe, 0x644) & ~1u);
    wr(gSe, 0x258, 1);
    wr(gSe, 0xe18, rd(gSe, 0xe18) | 0xfu);
    const bool ok = gpiStart();
    IOLog("BALDUR Touch: gpi %s: channels %#x %#x event %#x, smmu fault %#x\n", ok ? "started" : "failed", rd(gGpi, chan(0)),
          rd(gGpi, chan(1)), rd(gGpi, kEvent), rd(gSmmu, 0x48));
    return ok;
}

int baldur_gpi_spi_transfer(const uint8_t *tx, uint8_t *rx, size_t len)
{
    if (gDead || !tx || !len || len > kXferMax) return -4;
    for (size_t i = 0; i < len; ++i) gDma[kTxBuf + i] = tx[i];
    sync(kTxBuf, uint32_t(len));
    sync(kRxBuf, uint32_t(len));
    const uint32_t lo = uint32_t(gDmaPa), hi = uint32_t(gDmaPa >> 32), n = uint32_t(len);
    element(1, lo + kRxBuf, hi, n, 0x00100200u);
    element(0, 0x03000004u, 0, (gLevel << 16) | gDivider, 0x00220001u);   // CONFIG0: 8 bits, mode 0, clock
    element(0, 3u, 0, n, 0x00200801u);                                    // GO: full duplex
    element(0, lo + kTxBuf, hi, n, 0x00100200u);
    ring(1);
    ring(0);
    if (const int rc = waitDone()) {
        if (gFailures++ < 10u)
            IOLog("BALDUR Touch: transfer of %u bytes failed %d: channels %#x %#x error log %#x smmu fault %#x engine %#x\n", n, rc,
                  rd(gGpi, chan(0)), rd(gGpi, chan(1)), rd(gGpi, kGpii + 0x200), rd(gSmmu, 0x48), rd(gSe, 0x40));
        gDead = gFailures > 200u || !gpiStart();
        return rc;
    }
    sync(kRxBuf, n);
    for (size_t i = 0; rx && i < len; ++i) rx[i] = gDma[kRxBuf + i];
    return 0;
}
