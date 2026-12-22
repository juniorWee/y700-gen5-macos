// SPDX-License-Identifier: BSD-2-Clause-Patent
// Memory the WCN7860 may read and write, and its way through the apps SMMU.
//
// The arena is 128 MiB of low DDR at 0xb0000000: the chip addresses 32 bits, XNU owns memory only above 32 GiB, and neither the device
// tree of this tablet nor another of our drivers uses that range. The allocator is iceland's (IcelandWifiDma.inc). It must be mapped as
// normal, not cached memory: the core copies with unaligned and zeroing instructions, which fault on device memory. XNU maps what it
// does not own as device memory unless kernel patch 0114 is in, so the attribute is read back before the first use.
//
// SMMU: the way BaldurTouch uses on this tablet. The boot loader leaves UFS a stream entry whose context passes addresses unchanged; the
// radio's two streams (iommu-map 0x1400, 0x1401) get a free entry with the same route. Nothing else in the SMMU is written.
#include "BaldurWifiInternal.h"
#include <IOKit/IOLocks.h>
#include <mach/boolean.h>
#include <string.h>

extern "C" boolean_t ml_set_interrupts_enabled(boolean_t enable);

namespace baldur_wifi {
namespace {

// ---- arena ----
constexpr unsigned kBlocks = 16384;
constexpr uint32_t kPage = 4096;
struct Block {
    uint32_t offset, size;
    bool used;
};
Region gWindow;
IOLock *gLock;
Block *gBlocks;
unsigned gCount;
size_t gUsed, gPeak;
uint32_t gFailures;

// How the processor sees an address: memory attributes (0x44 = normal, not cached; 0x40 the same without FEAT_XS's XS bit) and the page.
bool translate(const void *address, uint8_t *attribute, uint64_t *physical)
{
    uint64_t result;
    const boolean_t enabled = ml_set_interrupts_enabled(false);     // a handler may use the same result register
    __asm__ volatile("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1" : "=r"(result) : "r"(address) : "memory");
    (void)ml_set_interrupts_enabled(enabled);
    *attribute = static_cast<uint8_t>(result >> 56);
    *physical = result & 0x0000fffffffff000ull;
    return !(result & 1u);
}

void clean(void *memory, size_t bytes)
{
    const uintptr_t start = reinterpret_cast<uintptr_t>(memory);
    for (uintptr_t at = start; at < start + bytes; at += 64) __asm__ volatile("dc civac, %0" ::"r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

bool inside(const void *memory)
{
    const uintptr_t at = reinterpret_cast<uintptr_t>(memory);
    return gWindow.va && at >= gWindow.va && at < gWindow.va + kDmaBytes;
}

// ---- SMMU ----
constexpr uint64_t kSmmu = 0x15000000ull;                           // apps-smmu@15000000
constexpr uint32_t kSmmuBytes = 0x100000;
constexpr uint16_t kStream = 0x1400, kStreamMask = 1;               // qcom,smmu-sid-base; the port and the radio
constexpr uint32_t kMatch = 0x800, kRoute = 0xc00, kValid = 1u << 31;
Region gSmmu;
uint32_t gMatches, gBanks, gBankPage, gFirstBank;
int gEntry = -1;
uint32_t gFoundMatch, gFoundRoute;

uint32_t match(uint32_t i) { return rd32(gSmmu.va, kMatch + 4 * i); }
uint32_t route(uint32_t i) { return rd32(gSmmu.va, kRoute + 4 * i); }
uint32_t attributeOf(uint32_t bank) { return rd32(gSmmu.va, gBankPage + 4 * bank); }
uint32_t controlOf(uint32_t bank) { return rd32(gSmmu.va, (gFirstBank + bank) * gBankPage); }

uint32_t findStream(uint16_t stream)
{
    for (uint32_t i = 0; i < gMatches; ++i) {
        const uint32_t value = match(i);
        if ((value & kValid) && !((stream ^ value) & ~(value >> 16) & 0x7fffu)) return i;
    }
    return gMatches;
}
bool passesUnchanged(uint32_t i)                                    // a context with translation off and no second stage
{
    if (i >= gMatches) return false;
    const uint32_t value = route(i), bank = value & 0xffu;
    return !(value >> 16 & 3u) && bank < gBanks && (attributeOf(bank) >> 16 & 3u) == 1u && !(controlOf(bank) & 1u);
}
uint32_t findModel()
{
    static constexpr uint16_t kModels[] = {0x60, 0xb6, 0xa3};       // UFS, two GPI DMA engines
    for (const uint16_t stream : kModels) {
        const uint32_t i = findStream(stream);
        if (passesUnchanged(i)) return i;
    }
    for (uint32_t i = 0; i < gMatches; ++i)
        if ((match(i) & kValid) && passesUnchanged(i)) return i;
    return gMatches;
}
bool smmuOpen()
{
    if (gMatches) return true;
    if (!mapRegion(kSmmu, kSmmuBytes, gSmmu)) return false;
    const uint32_t id0 = rd32(gSmmu.va, 0x20), id1 = rd32(gSmmu.va, 0x24);
    gBankPage = id1 >> 31 ? 0x10000u : 0x1000u;
    gFirstBank = 1u << ((id1 >> 28 & 7u) + 1);
    gBanks = id1 & 0xffu;
    const uint32_t matches = id0 & 0xffu;
    if (!matches || matches > 128 || !gBanks || (gFirstBank + gBanks) * static_cast<uint64_t>(gBankPage) > kSmmuBytes) {
        WLOG("SMMU: unexpected layout %08x %08x", id0, id1);
        return false;
    }
    gMatches = matches;
    return true;
}

}  // namespace

bool dmaInit()
{
    if (gBlocks) return true;
    step("the radio's memory at 0xb0000000");
    if (!mapRegion(kDmaBase, kDmaBytes, gWindow, kIOMapWriteCombineCache)) {
        WLOG("memory: 128 MiB at %#llx cannot be mapped", kDmaBase);
        return false;
    }
    static constexpr uint32_t kLooks[] = {0, kDmaBytes / 2, kDmaBytes - kPage};
    for (const uint32_t offset : kLooks) {
        uint8_t attribute = 0;
        uint64_t physical = 0;
        const bool mapped = translate(reinterpret_cast<void *>(gWindow.va + offset), &attribute, &physical);
        if (!mapped || (attribute | 4) != 0x44 || physical != kDmaBase + offset) {
            WLOG("memory: +%#x is %s, attribute %#x (0x44 needed), at %#llx: kernel patch 0114 (normal memory for the radio) is missing", offset,
                 mapped ? "mapped" : "not mapped", attribute, physical);
            return false;
        }
    }
    gLock = IOLockAlloc();
    Block *blocks = static_cast<Block *>(IOMallocZeroData(kBlocks * sizeof(Block)));
    if (!gLock || !blocks) return false;
    blocks[0] = {kPage, kDmaBytes - kPage, false};                  // the first page is the target of the message interrupts
    gCount = 1;
    gUsed = gPeak = kPage;
    bzero(reinterpret_cast<void *>(gWindow.va), kPage);
    clean(reinterpret_cast<void *>(gWindow.va), kPage);
    gBlocks = blocks;
    WLOG("memory: %u MiB at %#llx, normal and not cached", kDmaBytes >> 20, kDmaBase);
    return true;
}

void *dmaAlloc(size_t bytes, uint64_t *bus)
{
    if (!gBlocks || !bytes || bytes > kDmaBytes) return nullptr;
    const uint32_t size = static_cast<uint32_t>((bytes + kPage - 1) & ~static_cast<size_t>(kPage - 1));
    uint32_t align = kPage;
    while (align < size && align < 16u << 20) align <<= 1;          // as dma_alloc_coherent
    IOLockLock(gLock);
    for (unsigned i = 0; i < gCount; ++i) {
        const Block whole = gBlocks[i];
        if (whole.used) continue;
        const uint32_t start = (whole.offset + align - 1) & ~(align - 1), before = start - whole.offset;
        if (whole.size < before || whole.size - before < size) continue;
        const uint32_t after = whole.size - before - size;
        const unsigned extra = (before ? 1u : 0u) + (after ? 1u : 0u);
        if (gCount + extra > kBlocks) break;
        memmove(&gBlocks[i + extra], &gBlocks[i], (gCount - i) * sizeof(Block));
        gCount += extra;
        unsigned at = i;
        if (before) gBlocks[at++] = {whole.offset, before, false};
        gBlocks[at] = {start, size, true};
        if (after) gBlocks[at + 1] = {start + size, after, false};
        gUsed += size;
        if (gUsed > gPeak) gPeak = gUsed;
        IOLockUnlock(gLock);
        void *memory = reinterpret_cast<void *>(gWindow.va + start);
        bzero(memory, size);
        clean(memory, size);
        if (bus) *bus = kDmaBase + start;
        return memory;
    }
    ++gFailures;
    IOLockUnlock(gLock);
    return nullptr;
}

void dmaFree(size_t, void *memory, uint64_t)
{
    if (!gBlocks || !inside(memory)) return;
    const uint32_t offset = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(memory) - gWindow.va);
    IOLockLock(gLock);
    for (unsigned i = 0; i < gCount; ++i) {
        if (gBlocks[i].offset != offset || !gBlocks[i].used) continue;
        gUsed -= gBlocks[i].size;
        gBlocks[i].used = false;
        if (i + 1 < gCount && !gBlocks[i + 1].used) {
            gBlocks[i].size += gBlocks[i + 1].size;
            memmove(&gBlocks[i + 1], &gBlocks[i + 2], (gCount - i - 2) * sizeof(Block));
            --gCount;
        }
        if (i > 0 && !gBlocks[i - 1].used) {
            gBlocks[i - 1].size += gBlocks[i].size;
            memmove(&gBlocks[i], &gBlocks[i + 1], (gCount - i - 1) * sizeof(Block));
            --gCount;
        }
        break;
    }
    IOLockUnlock(gLock);
}

uint64_t dmaBus(void *memory, size_t bytes, int)
{
    if (!inside(memory)) return 0;
    const uintptr_t offset = reinterpret_cast<uintptr_t>(memory) - gWindow.va;
    return bytes > kDmaBytes - offset ? 0 : kDmaBase + offset;
}

// Nothing of the arena is ever in a cache: the barrier empties the write buffer before the radio reads and orders reads after its writes.
void dmaSync(uint64_t, size_t, int) { __asm__ volatile("dsb osh" ::: "memory"); }

void dmaText(char *text, size_t size)
{
    snprintf(text, size, "memory %zu KiB, peak %zu, pieces %u, refused %u", gUsed >> 10, gPeak >> 10, gCount, gFailures);
}

bool smmuLook()
{
    step("SMMU");
    if (!smmuOpen()) return false;
    const uint32_t port = findStream(kStream), radio = findStream(kStream | kStreamMask), model = findModel();
    WLOG("SMMU: control %08x, %u entries, %u banks, fault %x; streams 0x1400/0x1401 in entry %d/%d of %u; model entry %u: %08x -> %08x",
         rd32(gSmmu.va, 0), gMatches, gBanks, rd32(gSmmu.va, 0x48), port < gMatches ? static_cast<int>(port) : -1,
         radio < gMatches ? static_cast<int>(radio) : -1, gMatches, model, model < gMatches ? match(model) : 0, model < gMatches ? route(model) : 0);
    return true;
}

bool smmuMap()
{
    if (!smmuLook()) return false;
    const uint32_t port = findStream(kStream), radio = findStream(kStream | kStreamMask);
    if (port < gMatches || radio < gMatches) {
        if (passesUnchanged(port) && passesUnchanged(radio)) return true;
        const uint32_t i = radio < gMatches ? radio : port;
        WLOG("SMMU: the radio's stream belongs to somebody: entry %u %08x -> %08x", i, match(i), route(i));
        return false;
    }
    const uint32_t model = findModel();
    if (model == gMatches) {
        WLOG("SMMU: no entry passes addresses unchanged, none to copy");
        return false;
    }
    const uint32_t modelMatch = match(model), wantedRoute = route(model), wantedMatch = kValid | static_cast<uint32_t>(kStreamMask) << 16 | kStream;
    unsigned refused = 0;
    for (uint32_t i = gMatches; i-- > 0 && refused < 6;) {          // from the top: touch and audio take the lowest free one
        if (match(i) & kValid) continue;
        gFoundMatch = match(i);
        gFoundRoute = route(i);
        wr32(gSmmu.va, kRoute + 4 * i, wantedRoute);                // where to, before what
        wr32(gSmmu.va, kMatch + 4 * i, wantedMatch);
        const bool first = match(i) == wantedMatch && ((route(i) ^ wantedRoute) & 0x300ffu) == 0;
        IOSleep(20);                                                // another driver may have chosen the same entry at the same moment
        const bool second = match(i) == wantedMatch && ((route(i) ^ wantedRoute) & 0x300ffu) == 0;
        WLOG("SMMU: entry %u: %08x -> %08x, reads %08x -> %08x%s; entry %u %08x -> %08x, fault %x", i, wantedMatch, wantedRoute, match(i), route(i),
             first && second ? "" : " NOT TAKEN", model, match(model), route(model), rd32(gSmmu.va, 0x48));
        const bool sound = match(model) == modelMatch && route(model) == wantedRoute;
        gEntry = static_cast<int>(i);
        if (sound && first && second) return true;
        smmuUnmap();                                                // no half of it may stay: two entries for one stream are a fault
        ++refused;
        if (sound) continue;
        WLOG("SMMU: the model entry changed, stopping");
        return false;
    }
    WLOG("SMMU: no entry took it, %u refused", refused);
    return false;
}

void smmuUnmap()
{
    if (gEntry < 0) return;
    const uint32_t i = static_cast<uint32_t>(gEntry);
    gEntry = -1;
    if (match(i) != (kValid | static_cast<uint32_t>(kStreamMask) << 16 | kStream)) return;   // not ours any more
    wr32(gSmmu.va, kMatch + 4 * i, gFoundMatch & ~kValid);
    wr32(gSmmu.va, kRoute + 4 * i, gFoundRoute);
}

void smmuFaults(char *text, size_t size)
{
    if (!gMatches) {
        snprintf(text, size, "smmu -");
        return;
    }
    snprintf(text, size, "smmu fault %x (%x, stream %x)", rd32(gSmmu.va, 0x48), rd32(gSmmu.va, 0x50), rd32(gSmmu.va, 0x54));
}

}  // namespace baldur_wifi
