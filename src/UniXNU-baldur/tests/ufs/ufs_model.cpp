// SPDX-License-Identifier: BSD-2-Clause-Patent
// The storage driver's command path (ShengUfs RootCommands.h with patches/ShengUfs.patch) against a model of the controller, the disk and the
// processors' caches. There are two copies of the memory: what the processors see and what is in the RAM. Cache maintenance copies between them;
// whether the controller sees the one or the other is the model's choice, for each direction. Built by run.sh with ShengUfs in the include path.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

// ---- the kernel, as far as RootCommands.h needs it ----
typedef int IOReturn;
typedef uintptr_t vm_offset_t;
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNotReady, kIOReturnBusy, kIOReturnIOError, kIOReturnTimeout, kIOReturnUnsupported,
       kIOReturnNoMemory, kIOReturnError };
enum { kMicrosecondScale = 1000, THREAD_UNINT = 0 };
struct IOLock {};
static void IOLockLock(IOLock *) {}
static void IOLockUnlock(IOLock *) {}
static bool IOLockTryLock(IOLock *) { return true; }
static void IOLockSleep(IOLock *, void *, int) { assert(!"a thread would sleep for ever"); }
static void IOLockWakeup(IOLock *, void *, bool) {}
static void IODelay(unsigned) {}
static void IOSleep(unsigned) {}
static void IOLog(const char *, ...) {}
static bool hostDeviceReset() { return false; }  // recovery is off here: ufs_recover.cpp
static uint64_t now;
static uint64_t mach_absolute_time() { return ++now; }
static void clock_interval_to_deadline(uint32_t us, uint32_t, uint64_t *deadline) { *deadline = now + us; }
static void *IOMalloc(size_t n) { return malloc(n); }
static void IOFree(void *p, size_t) { free(p); }

// ---- memory: 8 MiB from kBase, page aligned ----
constexpr uint64_t kBase = 0x8c8000000ULL, kMemory = 8u << 20;
alignas(4096) static uint8_t cpu[kMemory], ram[kMemory];
static bool readsSnoop, writesSnoop;            // the controller's reads come from the caches; its writes reach them
static size_t offsetOf(const void *p) { const size_t at = size_t(static_cast<const uint8_t *>(p) - cpu); assert(at < kMemory); return at; }
static void lines(const void *p, size_t n, void (*each)(size_t)) {
    const size_t from = offsetOf(p) & ~size_t(63), to = (offsetOf(p) + n + 63) & ~size_t(63);
    for (size_t at = from; at < to; at += 64) each(at);
}
static void cacheClean(const void *p, size_t n) { lines(p, n, [](size_t at) { memcpy(ram + at, cpu + at, 64); }); }
static void cacheCivac(const void *p, size_t n) { cacheClean(p, n); }
static void cacheInvalidate(const void *p, size_t n) { lines(p, n, [](size_t at) { memcpy(cpu + at, ram + at, 64); }); }
static void ufsCoherentRelease() {}
static void ufsCoherentAcquire() {}
static uint64_t hostDmaAddress(const void *p) { return kBase + offsetOf(p); }
static void dmaRead(uint64_t at, void *to, size_t n) { assert(at >= kBase && at + n <= kBase + kMemory); memcpy(to, (readsSnoop ? cpu : ram) + (at - kBase), n); }
static void dmaWrite(uint64_t at, const void *from, size_t n) {
    assert(at >= kBase && at + n <= kBase + kMemory);
    memcpy(ram + (at - kBase), from, n);
    if (writesSnoop) memcpy(cpu + (at - kBase), from, n);
}

// ---- the controller ----
struct { uintptr_t hc = 0x1d84000; uint8_t *virt = cpu; uint64_t phys = kBase; IOLock *lock = nullptr; bool ready = true, poisoned = false; } gHost;
constexpr uint32_t kDisk = 60000;
static std::vector<uint8_t> disk(size_t(kDisk) * 4096);
static uint32_t doorbell, isr;
static unsigned commands, together, mostTogether, refusals;
static uint32_t read32(uintptr_t, unsigned offset);
static void hostWrite(unsigned offset, uint32_t value);

#include "TransferPoll.h"
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
static UfsRootDiagnostics gRootDiagnostic;
static IOReturn recordTransport(IOReturn result, uint32_t ocs) { gRootDiagnostic.ocs = ocs; gRootDiagnostic.result = uint32_t(result); return result; }
static uint32_t hostCompletionCount(unsigned) { return 0; }
static bool hostInterruptMode() { return false; }
static void hostWaitCompletion(unsigned, uint32_t, uint64_t) {}
static void hostWaitDone(uint64_t) {}
static bool hostWaitRegister(unsigned, uint32_t, uint32_t) { return true; }
static bool hostStopQueue(const char **) { return true; }
static bool hostStartQueue(const char **) { return true; }
#include "PinnedMap.h"
#include "RootCommands.h"
#include "SmmuTakeover.h"

static void run(unsigned entry) {                // one command of the request list
    const UfsSlot *slot = nullptr;
    for (unsigned i = 0; i < gSlotCount; ++i) if (gSlotGeom[i].bit == 1u << entry) slot = &gSlotGeom[i];
    assert(slot);
    uint32_t request[8];
    const uint64_t list = kBase + offsetOf(slot->utrd);
    dmaRead(list, request, sizeof request);
    const uint64_t ucd = request[4] | uint64_t(request[5]) << 32;
    assert(ucd == slot->ucdPhys && (request[2] & 0xff) == 15);
    uint8_t c[1024], answer[64] = {};
    dmaRead(ucd, c, sizeof c);
    assert(c[0] == 1 && c[2] == 0);
    answer[0] = 0x21; answer[2] = c[2]; answer[3] = c[3];
    const uint8_t *cdb = c + 16;
    const uint32_t lba = loadBe32(cdb + 2), blocks = uint32_t(cdb[7]) << 8 | cdb[8];
    assert((cdb[0] == 0x28 || cdb[0] == 0x2a) && lba + blocks <= kDisk && loadBe32(c + 12) == blocks * 4096);
    if (refusals) { --refusals; answer[7] = 0x28; }      // the device's queue is full
    else {
        std::vector<uint32_t> table((request[7] & 0xffff) * 4);
        dmaRead(ucd + kPrdtOffset, table.data(), table.size() * 4);
        uint64_t done = 0;
        for (size_t i = 0; i < table.size(); i += 4) {
            const uint64_t at = table[i] | uint64_t(table[i + 1]) << 32, bytes = uint64_t(table[i + 3]) + 1;
            uint8_t *there = disk.data() + uint64_t(lba) * 4096 + done;
            if (cdb[0] == 0x28) dmaWrite(at, there, bytes); else dmaRead(at, there, bytes);
            done += bytes;
        }
        assert(done == uint64_t(blocks) * 4096);
    }
    dmaWrite(ucd + kRspOffset, answer, sizeof answer);
    const uint32_t ok = 0;
    dmaWrite(list + 8, &ok, 4);
    ++commands;
}
static unsigned patience;                        // polls until the oldest command is done
static uint32_t read32(uintptr_t, unsigned offset) {
    if (offset == 0x20) return isr;
    assert(offset == 0x58);
    if (doorbell && ++patience >= 25) {
        patience = 0;
        const unsigned entry = unsigned(__builtin_ctz(doorbell));
        run(entry);
        doorbell &= ~(1u << entry);
        --together;
    }
    return doorbell;
}
static void hostWrite(unsigned offset, uint32_t value) {
    if (offset == 0x20) isr &= ~value;
    if (offset == 0x58) { assert(!(doorbell & value)); doorbell |= value; ++together; if (together > mostTogether) mostTogether = together; }
}

static uint64_t seed = 0x5eed;
static uint32_t random(uint32_t below) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return uint32_t(seed % below); }
static uint8_t *const work = cpu + (5u << 20);                          // after region A: the callers' pages
constexpr uint32_t kWork = 512;

static void start(bool reads, bool writes, bool pinned) {
    readsSnoop = reads; writesSnoop = writes;
    gUfsCoherent = false; gHost.ready = true; gHost.poisoned = false; doorbell = isr = 0; together = mostTogether = commands = 0;
    memset(cpu, 0xee, kMemory); memset(ram, 0x77, kMemory);
    for (size_t i = 0; i < disk.size(); i += 8) { const uint64_t v = i * 0x9e3779b97f4a7c15ULL ^ seed; memcpy(disk.data() + i, &v, 8); }
    memcpy(disk.data() + 4096, "EFI PART", 8);
    gListUncached = false;
    for (unsigned s = 0; s < kRegionSlots; ++s)                         // the list in region A: entry 2s, one line each
        gSlotGeom[s] = {s, 2 * s, 1u << 2 * s, cpu + 64 * s, cpu + ufsSlotUcdOffset(s), cpu + ufsSlotDataOffset(s),
                        kBase + ufsSlotUcdOffset(s), kBase + ufsSlotDataOffset(s)};
    static IOLock lock;
    hostSlotsInit(kRegionSlots, &lock);
    gPinnedBase = 0;
    if (pinned) assert(pinnedMapEnable(100, kDisk - 1));
}
static uint64_t realOf(uint64_t lba) { uint64_t real = lba; uint32_t run; pinnedMapLookup(lba, 1, &real, &run); return real; }
static bool probe() {
    alignas(4096) static uint8_t reference[4096];
    memcpy(reference, disk.data() + 4096, 4096);
    return hostProbeSnoop(work, hostDmaAddress(work), reference, [] { return false; });
}

static void traffic(const char *name) {
    std::vector<uint8_t> want(kWork * 4096ULL);
    unsigned split = 0;
    for (unsigned round = 0; round < 3000; ++round) {
        UfsReadRun runs[9];
        unsigned count = 1 + random(9), page = 0, used = 0;
        for (; used < count; ++used) {
            const uint32_t big = random(20) == 0 ? 1 + random(300) : 1 + random(24);
            if (page + big > kWork) break;
            const uint64_t first = gPinnedBase ? gPinnedBase + random(kPinnedFileBlocks - big) : random(kDisk - big);
            runs[used] = {first, big, work + page * 4096ULL};
            for (uint32_t b = 0; b < big; ++b) memcpy(&want[(page + b) * 4096ULL], disk.data() + realOf(first + b) * 4096, 4096);
            split += realOf(first + big - 1) != realOf(first) + big - 1;
            page += big;
        }
        memset(work, int(round), page * 4096ULL);
        if (random(10) == 0) refusals = 1 + random(3);
        assert(hostReadRuns(0, runs, used) == kIOReturnSuccess);
        assert(!memcmp(work, want.data(), page * 4096ULL));
        assert(gSlotFree == (1u << (kRegionSlots - 1)) - 1 && !doorbell);
        if (gPinnedBase && round % 4 == 0) {                            // and a write, read back past the driver
            gStoreOpen = true; gStoreFirst = gPinnedBase; gStoreBlocks = kPinnedFileBlocks;
            const uint32_t blocks = 1 + random(200);
            const uint64_t lba = gPinnedBase + random(kPinnedFileBlocks - blocks);
            for (size_t i = 0; i < blocks * 4096ULL; ++i) work[i] = uint8_t(i * 7 + round);
            assert(hostWrite4k(0, lba, blocks, work) == kIOReturnSuccess);
            for (uint32_t b = 0; b < blocks; ++b) assert(!memcmp(disk.data() + realOf(lba + b) * 4096, work + b * 4096ULL, 4096));
        }
    }
    printf("%s: %u commands, up to %u at once, %u runs in two pieces\n", name, commands, mostTogether, split);
    assert(mostTogether == kReadPipe && (!gPinnedBase || split > 100));
}

int main() {
    // Only a controller that uses the caches both ways may go without cache maintenance.
    for (int ways = 0; ways < 4; ++ways) {
        start(ways & 1, ways & 2, false);
        const bool said = probe();
        printf("reads %s, writes %s: %s\n", ways & 1 ? "from the caches" : "from the RAM", ways & 2 ? "reach the caches" : "do not", said ? "coherent" : "not");
        assert(said == (ways == 3) && gUfsCoherent == said && !gHost.poisoned && !gUfsProbing && !gUfsProbeCommand);
        traffic(said ? "without maintenance" : "with maintenance");
    }
    for (int ways : {0, 3}) {
        start(ways & 1, ways & 2, true);
        assert(probe() == (ways == 3));
        traffic(ways ? "pinned file, without maintenance" : "pinned file, with maintenance");
    }

    // The number of the stream's bank: its own, unless an active bank has it in one of its two halves; never 0.
    std::vector<uint32_t> smmu(0x100000 / 4);
    const auto get = [&](unsigned at) { return smmu[at / 4]; };
    const auto bank = [&](unsigned b, bool on, uint32_t low, uint32_t high) {
        const unsigned cb = (128 + b) * 1024;
        smmu[cb] = on; smmu[cb + 9] = low << 16 | 8; smmu[cb + 11] = high << 16;
    };
    assert(ufsSmmuFreeAsid(128, 81, 80, get) == 80);
    bank(80, true, 80, 80);
    assert(ufsSmmuFreeAsid(128, 81, 80, get) == 80);       // what the bank itself holds does not count
    bank(3, false, 80, 80);
    assert(ufsSmmuFreeAsid(128, 81, 80, get) == 80);       // nor a bank that is off
    bank(3, true, 80, 7);
    assert(ufsSmmuFreeAsid(128, 81, 80, get) == 81);
    bank(4, true, 9, 81);
    assert(ufsSmmuFreeAsid(128, 81, 80, get) == 82 && ufsSmmuFreeAsid(128, 81, 0, get) == 1);
    for (unsigned b = 0; b < 128; ++b) bank(b, true, 2 * b, 2 * b + 1);
    assert(ufsSmmuFreeAsid(128, 127, 126, get) == 252);    // of the last bank, which is not counted (and its own)
    puts("all passed");
    return 0;
}
