// SPDX-License-Identifier: BSD-2-Clause-Patent
// The storage driver's error recovery (ShengUfs RootRecover.h with the command path of RootCommands.h) against a model of controller, link, flash and
// caches in which everything that can go wrong does: commands that never complete, complete late or with an error, a dead link, a controller
// that does not come back at the first try, a flash that forgets its write cache. Several callers read and write at the same time. Time is
// the model's own and only one thread runs at a time, chosen by the seed, so every run can be repeated: ufs_recover SEED prints its log.
// At the end every block of the disk is compared, before and after a power cut.  Built by run.sh.
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <semaphore>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#undef assert
#define assert(what) ((what) ? (void)0 : failed(#what, __LINE__))
[[noreturn]] static void failed(const char *what, int line);

// ---- chance, time and threads ----
static uint64_t seed = 1;
static uint32_t random(uint32_t below) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return uint32_t((seed >> 11) % below); }
static bool chance(uint32_t in) { return random(in) == 0; }
static uint64_t now = 1000;                       // microseconds
constexpr uint64_t kNever = ~0ULL;
struct Runner { std::binary_semaphore go{0}; uint64_t wake = 0; const void *channel = nullptr; bool done = false, frozen = false; };
static std::vector<Runner *> runners;
static thread_local Runner *self;
static uint64_t deviceNext();                     // when the controller or the flash does something next
static void deviceRun();                          // everything they do up to now
static void pick() {                              // the next thread; this one waits until it is chosen again
    for (;;) {
        deviceRun();
        std::vector<Runner *> ready;
        uint64_t next = deviceNext();
        for (Runner *r : runners) if (!r->done && !r->frozen) { if (r->wake <= now) ready.push_back(r); else if (r->wake < next) next = r->wake; }
        if (ready.empty()) { assert(next != kNever); now = next; continue; }     // or: every thread waits for ever
        assert(now < 3600000000ULL);                                             // or: the same is tried again for ever
        Runner *chosen = ready[random(uint32_t(ready.size()))], *me = self;
        if (chosen == me) return;
        chosen->go.release();
        if (me && !me->done) me->go.acquire();
        return;
    }
}
static void sleepUntil(uint64_t when, const void *channel = nullptr) { self->wake = when; self->channel = channel; pick(); self->wake = 0; self->channel = nullptr; }
static void wake(const void *channel) { for (Runner *r : runners) if (r->channel == channel) { r->wake = now; r->channel = nullptr; } }
static uint32_t awayOneIn = 400;
static void yieldPoint() {                        // another thread may run here; now and then this one is away for longer
    if (!self || !chance(6)) return;
    self->wake = chance(awayOneIn) ? now + random(20000) : now;
    pick();
    self->wake = 0;
}
#define __atomic_fetch_or(...) (yieldPoint(), __atomic_fetch_or(__VA_ARGS__))
#define __atomic_fetch_and(...) (yieldPoint(), __atomic_fetch_and(__VA_ARGS__))
#define __atomic_compare_exchange_n(...) (yieldPoint(), __atomic_compare_exchange_n(__VA_ARGS__))
#define __atomic_store_n(...) (yieldPoint(), __atomic_store_n(__VA_ARGS__))

// ---- the kernel ----
typedef int IOReturn;
typedef uintptr_t vm_offset_t;
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnNotReady, kIOReturnBusy, kIOReturnIOError, kIOReturnTimeout, kIOReturnUnsupported,
       kIOReturnNoMemory, kIOReturnError };
enum { kMicrosecondScale = 1, kMillisecondScale = 1000, THREAD_UNINT = 0 };
struct IOLock { bool held = false; };
static void IOLockLock(IOLock *l) { yieldPoint(); while (l->held) sleepUntil(now + 5); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; yieldPoint(); }
static bool IOLockTryLock(IOLock *l) { if (l->held) return false; return l->held = true; }
static void IOLockSleep(IOLock *l, void *channel, int) { l->held = false; sleepUntil(kNever, channel); while (l->held) sleepUntil(now + 5); l->held = true; }
static void IOLockWakeup(IOLock *, void *channel, bool) { wake(channel); }
static void IODelay(unsigned us) { sleepUntil(now + us); }
static void IOSleep(unsigned ms) { sleepUntil(now + ms * 1000ULL); }
static uint64_t mach_absolute_time() { return now; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *deadline) { *deadline = now + uint64_t(n) * scale; }
static bool loud = false;
static std::string lastLine;
static void IOLog(const char *format, ...) {
    char text[900];
    va_list list; va_start(list, format); vsnprintf(text, sizeof text, format, list); va_end(list);
    lastLine = text;
    if (loud) printf("%10.3f ms  %s", double(now) / 1000, text);
}

// ---- memory: what the processors see, and the RAM ----
constexpr uint64_t kBase = 0x8c8000000ULL, kMemory = 26u << 20, kArena = 6u << 20;
alignas(4096) static uint8_t cpu[kMemory], ram[kMemory];
static bool readsSnoop, writesSnoop;
static uint8_t lent[kMemory / 4096];              // pages of a call that has not returned: only these, and the driver's own, may be touched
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
static void dmaCheck(uint64_t at, size_t n) {
    assert(at >= kBase && at + n <= kBase + kMemory);
    for (uint64_t page = (at - kBase) / 4096; page <= (at - kBase + n - 1) / 4096; ++page) assert(page < kArena / 4096 || lent[page]);
}
static void dmaRead(uint64_t at, void *to, size_t n) { dmaCheck(at, n); memcpy(to, (readsSnoop ? cpu : ram) + (at - kBase), n); }
static void dmaWrite(uint64_t at, const void *from, size_t n) {
    dmaCheck(at, n);
    memcpy(ram + (at - kBase), from, n);
    if (writesSnoop) memcpy(cpu + (at - kBase), from, n);
}

// ---- the flash ----
static IOLock hostLock;
struct { uintptr_t hc = 0x1d84000; uint8_t *virt = cpu; uint64_t phys = kBase; IOLock *lock = &hostLock; bool ready = true, poisoned = false; } gHost;
constexpr uint32_t kDisk = 60000;
struct Block { uint64_t lba, rest[510]; uint32_t version, check; };
static_assert(sizeof(Block) == 4096);
static void fill(Block &b, uint32_t lba, uint32_t version) {
    // Two versions of a block differ in the last word only: a check that looks at less than the whole block is found out.
    b.lba = lba; b.version = version; b.check = version * 0x9e3779b1u;
    for (unsigned i = 0; i < 510; ++i) b.rest[i] = lba * 0x9e3779b97f4a7c15ULL + i;
}
static std::vector<Block> flash(kDisk);           // what survives a power cut
static std::map<uint32_t, Block> writeCache;      // what does not
static std::vector<bool> writable(kDisk);
static const Block &onDisk(uint32_t lba) { const auto it = writeCache.find(lba); return it == writeCache.end() ? flash[lba] : it->second; }

enum Fault { None, Hang, HangAfterData, LostAnswer, NeverArrived, NoAbort, Late, Error, ErrorHeld, FatalStatus, LinkDead, LinkDeadLoud, Attention, kFaults };
static const char *const faultNames[kFaults] = {"none", "never completes", "never completes, data moved", "answer lost", "never reached the flash", "abort refused", "late",
    "error status", "error status, flash still has it", "fatal status", "dead link", "dead link, reported", "flash restarted itself"};
struct Task { uint8_t type, lun, tag; uint8_t cdb[16]; uint32_t entry, id; uint64_t ucd, list; uint32_t prds; Fault fault; bool immediate; uint32_t era; std::vector<Block> data; std::vector<std::pair<uint32_t, uint32_t>> covered; };
static std::map<uint8_t, Task> tasks;             // what the flash has, by tag
static uint32_t taskIds = 0;
static uint8_t attention[256];
static bool deviceInit = true, forgets = false;   // forgets: a reset of the link empties the write cache
static uint32_t devicePower = 0x11, wbFlags = 0, initLeft = 0;
static bool background = true;                    // fBackgroundOpsEn
static std::set<uint32_t> rpmbSeen;
enum Link { Down, Slow, Fast };
static Link wire = Fast;
static bool dead = false;                         // the link carries nothing any more, whatever the registers say

// What the seed has in store.
static struct { unsigned oneIn = 0, stop = 0, start = 0, uicReady = 0, linkUp = 0, line = 0, nop = 0, init = 0, power = 0, taskLess = 0; bool allFaults = true; Fault only = None; } plan;
struct Shared { std::atomic<uint64_t> slept, runs, commands, faults[kFaults], late, aborts, resets, tries[6], sent, gaveUp, forgotten, lost, checked, forced, quarantined, pretended[4], panics, panicResets, held, rpmb, most, unlucky, bad; };
static Shared *total;
static bool reallyLost = false;
static uint32_t badNumber = ~0u, badBlock = ~0u;  // no read of this one ever works
static bool restarted = false; static uint64_t doubtsThen = 0;                   // it did by itself, and the driver does not know yet
static uint32_t watched = ~0u;                    // UFS_WATCH=block: its history
#define history(lba, ...) ((lba) == watched ? (void)(printf("%10.3f ms  block: ", double(now) / 1000), printf(__VA_ARGS__), puts("")) : (void)0)
static void loseCache() {
    for (auto &[lba, b] : writeCache) history(lba, "version lost");
    if (!writeCache.empty()) reallyLost = true;
    writeCache.clear();
}

// ---- the controller ----
static struct { uint32_t ie, is, ahit, doorbell, tasksRung, runStop, taskRun, arg1, arg2, arg3, upmcrs; uint64_t list, taskList; bool on, ready; std::map<uint32_t, uint32_t> vendor; } hc;
static std::map<uint32_t, uint32_t> local, peer, goodLocal, goodPeer, goodVendor;
static uint32_t era = 0, linkEra = 0;             // grow when the controller or the link is reset: what was under way is gone
static unsigned tableErrors = 0;
static unsigned together, starts, lineResets;
struct Event { std::function<void()> run; };
static std::multimap<uint64_t, Event> events;
static void later(uint64_t us, std::function<void()> run) { events.insert({now + us, {std::move(run)}}); }
static void laterHc(uint64_t us, std::function<void()> run) { const uint32_t e = era; later(us, [=] { if (era == e) run(); }); }
static uint64_t deviceNext() { return events.empty() ? kNever : events.begin()->first; }
static void deviceRun() { while (!events.empty() && events.begin()->first <= now) { auto run = std::move(events.begin()->second.run); events.erase(events.begin()); run(); } }

#include "TransferPoll.h"
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
static uint32_t read32(uintptr_t, unsigned offset);
static void hostWrite(unsigned offset, uint32_t value);
static UfsRootDiagnostics gRootDiagnostic;
static IOReturn recordTransport(IOReturn result, uint32_t ocs) { gRootDiagnostic.ocs = ocs; gRootDiagnostic.result = uint32_t(result); return result; }
static bool irqMode = false;
static uint32_t hostCompletionCount(unsigned slot);
static bool hostInterruptMode();
static void hostWaitCompletion(unsigned slot, uint32_t seen, uint64_t started);
static void hostWaitDone(uint64_t) {}
#include "RootQueue.h"
#include "PinnedMap.h"
#include "RootCommands.h"
#include "RootRest.h"

static uint32_t hostCompletionCount(unsigned slot) { return gSlotGen[slot]; }
static bool hostInterruptMode() { return irqMode && !gHostPanic; }
static void hostWaitCompletion(unsigned slot, uint32_t seen, uint64_t) {
    // A thread may always look later than it could: with nothing to come it is quiet for long, which keeps ten seconds of waiting cheap.
    const uint64_t next = deviceNext(), most = now + 30000, until = next < most ? (next > now ? next : now + 1) : most;
    if (!hostInterruptMode()) return sleepUntil(until > now + 200 ? until : now + 2);
    if (gSlotGen[slot] != seen) return;
    sleepUntil(until > now + 1000 ? until : now + 1000, const_cast<uint32_t *>(&gSlotGen[slot]));
}
static void interrupt() {                         // NativeUfs.cpp hostInterrupt
    if (!(hc.ie & 1) || !(hc.is & 1)) return;
    hc.is &= ~1u;
    for (uint32_t done = uint32_t(gOutstanding) & ~hc.doorbell; done; done &= done - 1) {
        const int slot = gEntrySlot[__builtin_ctz(done)];
        if (slot < 0) continue;
        gSlotGen[slot] = gSlotGen[slot] + 1;
        wake(const_cast<uint32_t *>(&gSlotGen[slot]));
    }
}
static bool hostDeviceReset() {
    if (gHostPanic && !plan.line) return false;
    ++lineResets; ++linkEra;
    plan.line = 0;
    loseCache(); tasks.clear();
    deviceInit = false; dead = false;
    return true;
}

static void deviceUp() {                          // the flash after a link start-up: nothing of before is under way
    ++linkEra;
    tasks.clear();
    if (forgets && !writeCache.empty()) { ++total->forgotten; loseCache(); }
    memset(attention, 1, sizeof attention);
    deviceInit = false; wbFlags = 0; initLeft = random(4);
    devicePower = chance(3) ? 0x00 : 0x11;
    background = true;
    dead = false;
}

// The controller gets the flash's answer for this tag: response into the descriptor, status into the list, doorbell off.
static void answer(uint32_t entry, uint64_t list, uint64_t ucd, bool irq, std::vector<uint8_t> response, uint32_t ocs) {
    if (!(hc.doorbell >> entry & 1)) return;      // it was cleared meanwhile
    if (!response.empty()) dmaWrite(ucd + kRspOffset, response.data(), response.size());
    dmaWrite(list + 8, &ocs, 4);
    hc.doorbell &= ~(1u << entry); --together;
    if (irq) { hc.is |= 1; interrupt(); }
}
static void respond(const Task &t, uint8_t status, uint8_t senseKey = 0, uint8_t asc = 0) {
    std::vector<uint8_t> r(64);
    r[0] = uint8_t(t.type + 0x20); r[2] = t.lun; r[3] = t.tag; r[7] = status;
    if (senseKey) { r[11] = 20; r[33] = 18; r[34] = 0x70; r[36] = senseKey; r[46] = asc; }
    const uint32_t entry = t.entry; const uint64_t list = t.list, ucd = t.ucd; const bool irq = t.immediate;
    laterHc(1 + random(15), [=] { answer(entry, list, ucd, irq, r, 0); });
}
static void move(Task &t) {                       // the data of a read or write
    const uint32_t lba = loadBe32(t.cdb + 2), blocks = uint32_t(t.cdb[7]) << 8 | t.cdb[8];
    if (t.type != 1 || (t.cdb[0] != 0x28 && t.cdb[0] != 0x2a)) return;
    assert(lba + blocks <= kDisk);
    std::vector<uint32_t> table(t.prds * 4);
    dmaRead(t.ucd + kPrdtOffset, table.data(), table.size() * 4);
    std::vector<Block> data(blocks);
    if (t.cdb[0] == 0x28) for (uint32_t b = 0; b < blocks; ++b) data[b] = onDisk(lba + b);
    uint64_t done = 0;
    for (size_t i = 0; i < table.size(); i += 4) {
        const uint64_t at = table[i] | uint64_t(table[i + 1]) << 32, bytes = uint64_t(table[i + 3]) + 1;
        uint8_t *there = reinterpret_cast<uint8_t *>(data.data()) + done;
        assert(done + bytes <= blocks * 4096ULL);
        if (t.cdb[0] == 0x28) dmaWrite(at, there, bytes); else dmaRead(at, there, bytes);
        done += bytes;
    }
    assert(done == blocks * 4096ULL);
    if (t.cdb[0] == 0x2a) t.data = std::move(data);
}
static void land(const Task &t) {                 // a write's data is on the disk, or in its cache
    const uint32_t lba = loadBe32(t.cdb + 2);
    for (uint32_t b = 0; b < t.data.size(); ++b) {
        assert(writable[lba + b]);
        history(lba + b, "version %u %s", t.data[b].version, t.cdb[1] & 8 ? "forced" : "in the cache");
        if (t.cdb[1] & 8) { flash[lba + b] = t.data[b]; writeCache.erase(lba + b); } else writeCache[lba + b] = t.data[b];
    }
    while (writeCache.size() > 3000 || (!writeCache.empty() && chance(40))) { history(writeCache.begin()->first, "to the flash"); flash[writeCache.begin()->first] = writeCache.begin()->second; writeCache.erase(writeCache.begin()); }
}
static void finish(uint8_t tag, uint32_t id) {    // the flash is done with a command
    const auto it = tasks.find(tag);
    if (it == tasks.end() || it->second.id != id) return;                        // aborted
    Task t = it->second;
    tasks.erase(it);
    land(t);
    if (t.type == 1 && t.cdb[0] == 0x35) for (auto [lba, version] : t.covered) { // what was in the cache when the command came, and nothing more
        if (flash[lba].version < version) fill(flash[lba], lba, version);
        const auto cached = writeCache.find(lba);
        if (cached != writeCache.end() && cached->second.version == version) { history(lba, "synced"); writeCache.erase(cached); }
    }
    if (t.type == 1 && t.cdb[0] == 0x1b) { assert(t.lun == 0xd0 && (t.cdb[4] == 0x10 || (t.cdb[4] == 0x20 && !background))); devicePower = t.cdb[4] == 0x10 ? 0x11 : 0x22; }
    if (t.type == 1 && t.lun == 0xc4 && t.cdb[0] == 0xb5) {
        uint32_t table[4], frame; dmaRead(t.ucd + kPrdtOffset, table, 16); dmaRead(table[0] | uint64_t(table[1]) << 32, &frame, 4);
        assert(rpmbSeen.insert(frame).second);                                   // each frame once
    }
    if (t.fault != LostAnswer && t.era == era) respond(t, 0);                    // a stopped controller hears nothing, and got no data either
}
static void query(const Task &t, uint8_t opcode, uint8_t idn) {
    std::vector<uint8_t> r(96);
    r[0] = 0x36; r[3] = t.tag; r[12] = opcode; r[13] = idn;
    if (opcode == 0x06 && idn == 1) initLeft = 1 + random(4);
    assert(devicePower != 0x22);                                                 // asleep it knows one command
    if (opcode == 0x06 && idn >= 0x0e) wbFlags |= 1u << (idn - 0x0e);
    if (opcode >= 0x06 && idn == 4) background = opcode == 0x06;
    if (opcode == 0x05 && idn == 4) r[23] = background;
    if (opcode == 0x05 && idn == 1) { if (initLeft) --initLeft; r[23] = initLeft != 0; if (!initLeft) deviceInit = true; }
    if (opcode == 0x03) r[23] = uint8_t(devicePower);
    if (opcode == 0x01) { r[11] = 18; r[14] = 0; r[32] = 18; r[33] = idn; }
    const uint32_t entry = t.entry; const uint64_t list = t.list, ucd = t.ucd; const bool irq = t.immediate;
    laterHc(5 + random(100), [=] { answer(entry, list, ucd, irq, r, 0); });
}
static bool recovering() { return (gOutstanding & kUfsGate) != 0 || gHostPanic; }
static void arrive(Task t) {                      // the flash gets a command
    const auto old = tasks.find(t.tag);
    if (old != tasks.end()) assert(!"a tag is used again while the flash still has its command");
    if (t.type == 0) {
        if (wire == Slow && plan.nop) { --plan.nop; return; }
        std::vector<uint8_t> r(32); r[0] = 0x20; r[3] = t.tag;
        const uint32_t entry = t.entry; const uint64_t list = t.list, ucd = t.ucd;
        laterHc(5 + random(50), [=] { answer(entry, list, ucd, false, r, 0); });
        return;
    }
    const bool own = t.entry == gSlotGeom[gHostPanic ? 0 : gSlotCount - 1].entry && recovering();
    if (t.type == 0x16) {
        if (!own && t.fault == None) assert(deviceInit);
        if (t.fault == None) query(t, t.cdb[0], t.cdb[1]);
        return;
    }
    assert(t.type == 1 && (own || deviceInit));
    // A SYNCHRONIZE CACHE cannot overtake the news of the restart here. In the driver it could, within microseconds: see notes.
    if (restarted && gRecoverStats.doubts != doubtsThen) restarted = false;
    if (restarted && t.cdb[0] == 0x35) attention[t.lun] = 1;
    if (attention[t.lun]) {
        attention[t.lun] = uint8_t(attention[t.lun] == 1 && chance(4) ? 2 : 0);
        respond(t, 2, 6, 0x29);
        return;
    }
    if (t.lun != 0xd0) assert(devicePower == 0x11);
    if (!own && random(300) == 0) { respond(t, chance(2) ? 0x28 : 0x08); return; }
    const uint8_t tag = t.tag; const uint32_t id = t.id = ++taskIds;
    const uint32_t blocks = uint32_t(t.cdb[7]) << 8 | t.cdb[8];
    uint64_t took = t.cdb[0] == 0x35 ? 200 + random(3000) : 30 + random(150) + blocks * 2;
    if (t.fault == Late) took = gSlotTimeoutUs[gEntrySlot[t.entry]] - 500 + random(3000);
    if (t.cdb[0] == 0x35) for (auto &[lba, b] : writeCache) t.covered.push_back({lba, b.version});
    const Fault fault = t.fault;
    tasks[tag] = std::move(t);
    if (fault == Hang || fault == NoAbort) return;
    const uint32_t l = linkEra;
    laterHc(took / 2 + 1, [=] {
        const auto it = tasks.find(tag);
        if (dead || l != linkEra || it == tasks.end() || it->second.id != id || !(hc.doorbell >> it->second.entry & 1)) return;
        move(it->second);
    });
    if (fault == HangAfterData) return;
    later(took + 1, [=] { if (!dead && l == linkEra) finish(tag, id); });        // past the controller: it does not need it any more
}
static bool hopeless(const Task &t) {
    const uint32_t lba = loadBe32(t.cdb + 2);
    return badBlock != ~0u && t.type == 1 && t.lun == 0 && t.cdb[0] == 0x28 && lba <= badBlock && badBlock - lba < (uint32_t(t.cdb[7]) << 8 | t.cdb[8]);
}
static void startFault(const Task &t, Fault fault) {
    ++total->faults[fault];
    if (loud) printf("%10.3f ms  -- %s: entry %u type %x lun %x op %02x\n", double(now) / 1000, faultNames[fault], t.entry, t.type, t.lun, t.cdb[0]);
}
static void fetch(uint32_t entry) {               // the controller reads an entry of the list
    if (!(hc.doorbell >> entry & 1) || (hc.is & kUfsFatalStatus)) return;
    const UfsSlot *slot = nullptr;
    for (unsigned i = 0; i < gSlotCount; ++i) if (gSlotGeom[i].entry == entry) slot = &gSlotGeom[i];
    assert(slot);
    uint32_t request[8];
    const uint64_t list = hc.list + entry * 32;
    assert(list == kBase + offsetOf(slot->utrd));
    dmaRead(list, request, sizeof request);
    const uint64_t ucd = request[4] | uint64_t(request[5]) << 32;
    assert(ucd == slot->ucdPhys && (request[2] & 0xff) == 15 && request[0] >> 28 == 1);
    uint8_t c[1024], empty[512] = {};
    dmaRead(ucd, c, sizeof c);
    assert(!memcmp(c + kRspOffset, empty, 32));                                  // no old answer that could pass for the new one
    Task t = {};
    t.type = c[0]; t.lun = c[2]; t.tag = c[3]; t.entry = entry; t.ucd = ucd; t.list = list; t.prds = request[7] & 0xffff; t.immediate = request[0] >> 24 & 1;
    t.era = era;
    memcpy(t.cdb, c + (t.type == 1 ? 16 : 12), 16);
    assert(t.tag == entry && (t.type == 0 || t.type == 1 || t.type == 0x16));
    if (t.type == 0x16) assert(c[12] >= 1 && c[12] <= 7 && c[5] == (c[12] == 2 || c[12] == 4 || c[12] >= 6 ? 0x81 : 0x01));
    assert(wire == Fast || recovering());
    ++total->commands;
    if (dead || wire == Down) return;
    const bool own = recovering() && entry == gSlotGeom[gHostPanic ? 0 : gSlotCount - 1].entry;
    if (hopeless(t) || (plan.oneIn && !own && t.lun != 0xd0 && chance(t.lun == 0xc4 ? plan.oneIn / 8 + 1 : plan.oneIn))) {
        Fault fault = plan.only != None ? plan.only : Fault(1 + random(kFaults - 1));
        if (fault == Attention && (t.type != 1 || t.lun)) fault = Hang;
        if (fault == ErrorHeld && t.type != 1) fault = Error;                    // nobody can take a query back
        startFault(t, fault);
        t.fault = fault;
        if (fault == NeverArrived) return;
        if (fault == LinkDead || fault == LinkDeadLoud) { dead = true; if (fault == LinkDeadLoud) hc.is |= 0x80; plan.taskLess = 0; return; }
        if (fault == FatalStatus) { static const uint32_t kinds[] = {0x800, 0x1000, 0x10000, 0x20000, 0x40000}; hc.is |= kinds[random(5)]; ++era; return; }
        if (fault == Attention) {                                                // it restarted: its cache may be gone, what it had is
            if (forgets) loseCache();
            if (forgets || chance(2)) tasks.clear();
            attention[0] = 1; t.fault = None; restarted = true; doubtsThen = gRecoverStats.doubts;
        }
        if (fault == Error || fault == ErrorHeld) {
            static const uint32_t codes[] = {3, 4, 5, 6, 7, 8, 1, 2};
            const uint32_t code = codes[random(awayOneIn == 25 ? 8 : 6)];
            if (code < 3) ++tableErrors;                                         // the driver does not send such a command again
            const bool irq = t.immediate;
            if (fault == ErrorHeld) {                                            // the flash took it, and will still do it, unless it is told not to
                move(t);
                const uint8_t tag = t.tag; const uint32_t id = t.id = ++taskIds, l = linkEra;
                Task copy = t; copy.fault = chance(4) ? NoAbort : LostAnswer;
                tasks[tag] = copy;
                later(500 + random(30000), [=] { if (l == linkEra && !dead) finish(tag, id); });
            }
            laterHc(5 + random(200), [=] { answer(entry, list, ucd, irq, {}, code); });
            return;
        }
    }
    const uint32_t l = linkEra;
    laterHc(1 + random(3), [=] { if (l == linkEra && !dead && (hc.doorbell >> entry & 1)) arrive(t); });
}
static void taskRequest() {
    uint8_t d[80];
    dmaRead(hc.taskList, d, sizeof d);
    assert(d[8] == 15 && d[16] == 0x04 && (d[21] == 0x80 || d[21] == 0x01));
    if (dead || wire != Fast || plan.taskLess) { if (plan.taskLess) --plan.taskLess; return; }
    const uint8_t function = d[21], lun = d[18], tag = d[35];
    assert(d[31] == lun);
    laterHc(20 + random(400), [=] {
        if (dead || !(hc.tasksRung & 1)) return;
        const auto it = tasks.find(tag);
        const bool has = it != tasks.end() && it->second.lun == lun;
        uint8_t code = 0;
        if (function == 0x80) code = has ? 8 : 0;
        else if (has && it->second.fault == NoAbort) code = 5;
        else if (has) tasks.erase(it);
        laterHc(16 + random(20), [=] {                                           // in order behind a response that is on its way
            if (!(hc.tasksRung & 1)) return;
            uint8_t r[32] = {}; r[0] = 0x24; r[15] = code;
            const uint32_t good = 0;
            dmaWrite(hc.taskList + 48, r, sizeof r);
            dmaWrite(hc.taskList + 8, &good, 4);
            hc.tasksRung = 0; hc.is |= 1u << 9;
        });
    });
}
static void uic(uint32_t command) {
    assert(hc.on && hc.ready);
    const uint32_t id = hc.arg1 >> 16, value = hc.arg3;
    laterHc(5 + random(60), [=] {
        uint32_t code = 0;
        if (command == 0x01) { if (id == 0x41) hc.arg3 = 1; else { const auto it = local.find(id); if (it == local.end()) code = 1; else hc.arg3 = it->second; } }
        else if (command == 0x03) { const auto it = peer.find(id); if (wire == Down || dead || it == peer.end()) code = 1; else hc.arg3 = it->second; }
        else if (command == 0x04) { if (wire == Down) code = 9; else peer[id] = value; }
        else if (command == 0x16) {
            if (plan.linkUp || plan.line) { if (plan.linkUp) --plan.linkUp; code = 1; if (chance(2)) hc.is |= 0x80; }
            else { wire = Slow; peer = {}; deviceUp(); hc.is |= 1u << 2; }
        } else if (command == 0x02 && id == 0x1571) {
            if (wire == Down) code = 9;
            else laterHc(50 + random(500), [=] {
                if (plan.power) { --plan.power; hc.upmcrs = 4; } else { hc.upmcrs = 1; local[0x1571] = value; wire = Fast; }
                hc.is |= 1u << 4;
            });
        } else if (command == 0x02) local[id] = value;
        else assert(!"UIC command");
        hc.arg2 = code; hc.is |= 1u << 10;
    });
}
static void controllerOff() {
    if (hc.on || hc.doorbell) ++era;
    together -= unsigned(__builtin_popcount(hc.doorbell));
    hc = {};
    local = {{0x1568, 1}, {0x1583, 1}, {0x1560, 1}, {0x1580, 1}};
    wire = Down;
}
static uint32_t read32(uintptr_t, unsigned offset) {
    now += chance(3);
    yieldPoint();
    deviceRun();
    switch (offset) {
    case 0x18: return hc.ahit;
    case 0x20: return hc.is;
    case 0x30: return uint32_t(wire != Down) | uint32_t(hc.runStop) << 1 | uint32_t(hc.taskRun) << 2 | uint32_t(hc.ready) << 3 | hc.upmcrs << 8;
    case 0x34: return hc.on;
    case 0x38: case 0x3c: case 0x40: case 0x44: case 0x48: return 0;
    case 0x50: return uint32_t(hc.list);
    case 0x54: return uint32_t(hc.list >> 32);
    case 0x58: return hc.doorbell;
    case 0x60: return hc.runStop;
    case 0x78: return hc.tasksRung;
    case 0x80: return hc.taskRun;
    case 0x98: return hc.arg2;
    case 0x9c: return hc.arg3;
    }
    for (uint16_t v : kVendorRegisters) if (v == offset) return hc.vendor[offset];
    assert(!"register read");
}
static void restored(uint32_t rung) {             // the first command after a reset that is not the recovery's own: everything is as it was
    if (loud) printf("%10.3f ms  first ring after a reset: %x; gate %llx, link %d, attributes %d, registers %d, IE %x, AHIT %x, flags %x, init %d\n", double(now) / 1000, rung,
                     (unsigned long long)gOutstanding, wire, local == goodLocal, hc.vendor == goodVendor, hc.ie, hc.ahit, wbFlags, deviceInit);
    assert(wire == Fast && local == goodLocal && hc.vendor == goodVendor && hc.ie == uint32_t(hostInterruptMode()) && (hc.ahit == 0x1234 || gHostPanic) && wbFlags == 7 && deviceInit);
    for (auto [id, value] : goodPeer) assert(peer[id] == value);
}
static bool checkRestored = false;
static void hostWrite(unsigned offset, uint32_t value) {
    yieldPoint();
    deviceRun();
    if (loud && getenv("UFS_REGISTERS")) printf("%10.3f ms  %x = %x (gate %llx, HCE %d)\n", double(now) / 1000, offset, value, (unsigned long long)gOutstanding, hc.on);
    switch (offset) {
    case 0x18: hc.ahit = value; return;
    case 0x20: hc.is &= ~value; return;
    case 0x24: hc.ie = value; interrupt(); return;
    case 0x34:
        if (!(value & 1)) { if (hc.on && plan.stop) { --plan.stop; return; } controllerOff(); checkRestored = true; return; }
        assert(!hc.on);
        ++starts;
        if (plan.start) { --plan.start; return; }
        later(150 + random(2000), [e = era] { if (era != e) return; hc.on = true; if (plan.uicReady) --plan.uicReady; else hc.ready = true; });
        return;
    case 0x50: hc.list = (hc.list & ~0xffffffffULL) | value; return;
    case 0x54: hc.list = (hc.list & 0xffffffffULL) | uint64_t(value) << 32; return;
    case 0x58: {
        assert(value && hc.on && hc.runStop && hc.ready && !(hc.doorbell & value));
        const uint32_t own = gSlotGeom[gHostPanic ? 0 : gSlotCount - 1].bit;
        if (checkRestored && value != own) { restored(value); checkRestored = false; }
        hc.doorbell |= value; together += unsigned(__builtin_popcount(value));
        if (together > total->most) total->most = together;
        for (uint32_t bits = value; bits; bits &= bits - 1) laterHc(random(3), [entry = uint32_t(__builtin_ctz(bits))] { fetch(entry); });
        return;
    }
    case 0x5c: for (uint32_t bits = ~value & hc.doorbell; bits; bits &= bits - 1) { hc.doorbell &= ~(bits & -bits); --together; } return;
    case 0x60: hc.runStop = value & 1; return;
    case 0x70: assert(!hc.taskRun && !(value & 1023)); hc.taskList = (hc.taskList & ~0xffffffffULL) | value; return;
    case 0x74: hc.taskList = (hc.taskList & 0xffffffffULL) | uint64_t(value) << 32; return;
    case 0x78: assert(value == 1 && hc.taskRun && !hc.tasksRung); hc.tasksRung = 1; laterHc(random(3), taskRequest); return;
    case 0x7c: hc.tasksRung &= value; return;
    case 0x80: hc.taskRun = value & 1; return;
    case 0x90: uic(value); return;
    case 0x94: hc.arg1 = value; return;
    case 0x98: hc.arg2 = value; return;
    case 0x9c: hc.arg3 = value; return;
    }
    for (uint16_t v : kVendorRegisters) if (v == offset) { hc.vendor[offset] = value; return; }
    assert(!"register write");
}

// ---- the callers ----
constexpr unsigned kCallers = 5, kCallerPages = 700;
constexpr uint32_t kShare = 6000;                 // blocks of each caller, by their number in the pinned file
struct Known { uint32_t version = 0, floor = 0, written = 0; };                  // acknowledged; durable for sure; ever sent
static std::vector<Known> known(kCallers * kShare);
static uint64_t windowFirst;
static unsigned callersLeft;
static bool mayFail = false;                      // the disk may be lost in this run
static uint32_t realOf(uint32_t n) { uint64_t real = windowFirst + n; uint32_t run; pinnedMapLookup(real, 1, &real, &run); return uint32_t(real); }
static uint8_t *pagesOf(unsigned caller) { return cpu + kArena + caller * kCallerPages * 4096ULL; }
static void lend(const void *p, uint64_t bytes, bool on) { memset(lent + offsetOf(p) / 4096, on, bytes / 4096); }
static bool gone() {
    if (gHost.poisoned) assert(mayFail || gRecoverStats.resets == kResetsKept);
    return gHost.poisoned;
}
static bool givenUp = false;                      // a command failed for good without the disk being gone
static bool mayRefuse() {                         // a command came back with an error
    if (gone()) return true;
    givenUp = true;
    if (gRecoverStats.gaveUp && !mayFail && !tableErrors) ++total->unlucky;                      // hit by a fault four times; the end looks how often
    return gRecoverStats.gaveUp != 0;
}
static uint32_t frames = 0, seldom = 1;

static void caller(unsigned who, unsigned rounds) {
    uint8_t *const pages = pagesOf(who);
    const uint32_t mine = who * kShare;
    for (unsigned round = 0; round < rounds && !gone(); ++round) {
        unsigned what = random(20);
        if ((what == 17 || what == 18) && random(seldom)) what = 16;
        if (what < 9) {                                                          // reads, several at once
            UfsReadRun runs[6];
            uint32_t first[6], page = 0; unsigned used = 0;
            const uint32_t skew = random(4) == 0;                                // not page aligned: through the driver's own buffer
            for (const unsigned count = 1 + random(6); used < count; ++used) {
                const uint32_t big = chance(12) ? 1 + random(270) : 1 + random(20);
                if (page + big + 1 > kCallerPages) break;
                first[used] = mine + random(kShare - big);
                if (badNumber >= mine && badNumber - mine < kShare - big && chance(8)) first[used] = badNumber;
                runs[used] = {windowFirst + first[used], big, pages + page * 4096ULL + skew * 64};
                page += big + skew;
            }
            memset(pages, int(round), page * 4096ULL + 64);
            lend(pages, (page + 1) * 4096ULL, true);
            const IOReturn status = hostReadRuns(0, runs, used);
            lend(pages, (page + 1) * 4096ULL, false);
            if (status != kIOReturnSuccess) { assert(mayRefuse()); return; }
            for (unsigned i = 0; i < used; ++i) for (uint32_t b = 0; b < runs[i].blocks; ++b) {
                Block want;
                const Known &k = known[first[i] + b];
                const uint8_t *got = static_cast<uint8_t *>(runs[i].dst) + b * 4096ULL;
                uint32_t version = k.version;
                if (reallyLost) { memcpy(&version, got + 4088, 4); if (version < k.floor || version > k.written) printf("block %u: %u read, %u promised, %u sent\n", realOf(first[i] + b), version, k.floor, k.written); assert(version >= k.floor && version <= k.written); }   // an old one, until a sync finds out
                fill(want, realOf(first[i] + b), version);
                if (memcmp(got, &want, 4096)) {
                    const uint32_t *g = reinterpret_cast<const uint32_t *>(got), *w = reinterpret_cast<const uint32_t *>(&want);
                    unsigned at = 0; while (g[at] == w[at]) ++at;
                    printf("read %u of %u, block %u of %u at %p: word %u is %x, not %x; version %u\n", i, used, b, runs[i].blocks, runs[i].dst, at, g[at], w[at], version);
                }
                assert(!memcmp(got, &want, 4096));
            }
        } else if (what < 17) {                                                  // a write
            const uint32_t big = chance(8) ? 1 + random(256) : 1 + random(24), first = mine + random(kShare - big);
            const uint32_t skew = random(4) == 0;
            uint8_t *from = pages + skew * 64;
            for (uint32_t b = 0; b < big; ++b) { Known &k = known[first + b]; Block now; fill(now, realOf(first + b), ++k.written); memcpy(from + b * 4096ULL, &now, 4096); }
            lend(pages, (big + 1) * 4096ULL, true);
            const bool fua = chance(4);
            const IOReturn status = hostWrite4k(0, windowFirst + first, big, from, fua);
            lend(pages, (big + 1) * 4096ULL, false);
            memset(pages, 0xdb, (big + 1) * 4096ULL);                            // the caller uses its pages again at once
            if (status != kIOReturnSuccess) { assert(gRecoverStats.lost ? reallyLost : mayRefuse()); return; }
            for (uint32_t b = 0; b < big; ++b) { Known &k = known[first + b]; k.version = k.written; if (fua) k.floor = k.written; }
        } else if (what < 19) {                                                  // everything written so far is to be durable
            std::vector<uint32_t> before(known.size());
            for (size_t i = 0; i < known.size(); ++i) before[i] = known[i].version;
            const IOReturn status = hostSyncCache();
            if (status == kIOReturnSuccess) { for (size_t i = 0; i < known.size(); ++i) if (known[i].floor < before[i]) known[i].floor = before[i]; }
            else if (gRecoverStats.lost) { assert(reallyLost); return; }         // never a false alarm; a caller like RamBlock stops here
            else { assert(mayRefuse()); return; }
        } else if (chance(2)) {
            uint8_t descriptor[64]; uint32_t got = 0;
            const IOReturn status = hostQueryReadDesc(2, 0, descriptor, 64, &got);
            if (status != kIOReturnSuccess) assert(mayRefuse()); else assert(got == 18);
        } else {                                                                 // an RPMB frame: once or not at all
            alignas(64) static uint8_t frame[512];
            static bool busy = false;
            if (busy) continue;
            busy = true;
            const uint32_t number = ++frames;
            memcpy(frame, &number, 4);
            const IOReturn status = hostRpmbTransfer(true, frame, 1);
            if (status == kIOReturnSuccess) assert(rpmbSeen.count(number));
            ++total->rpmb;
            busy = false;
        }
        if (chance(3)) sleepUntil(now + random(2000));
    }
}

static void setUp(int ways, bool irq, uint32_t mode, uint32_t journal) {   // a small journal: with few slots
    readsSnoop = ways & 1; writesSnoop = ways & 2;
    irqMode = irq;
    gListUncached = false;
    static_assert(kDmaBytes < kArena / 2);
    for (unsigned e = 0; e < 32; ++e) gEntrySlot[e] = -1;
    const unsigned slots = chance(3) || journal < 16384 ? 4 : kRegionSlots;
    for (unsigned s = 0; s < slots; ++s)
        hostSlotGeometry(s, cpu + 64 * s, 2 * s, cpu + ufsSlotUcdOffset(s), kBase + ufsSlotUcdOffset(s), cpu + ufsSlotDataOffset(s), kBase + ufsSlotDataOffset(s));
    hostSlotsInit(slots, &hostLock);
    gUfsCoherent = ways == 3;                                                    // proved elsewhere (ufs_model.cpp)
    if (chance(2)) assert(pinnedMapEnable(100, kDisk - 1));
    windowFirst = gPinnedBase ? gPinnedBase + 11 : 2000;
    assert(hostStoreOpen(windowFirst, kCallers * kShare));
    if (gPinnedBase) for (unsigned i = 0; i < kPinnedExtentCount; ++i) for (uint32_t b = 0; b < kPinnedExtents[i].blocks; ++b) writable[100 + kPinnedExtents[i].partBlock + b] = true;
    else for (uint32_t b = 0; b < kCallers * kShare; ++b) writable[windowFirst + b] = true;
    // The link as the boot firmware left it.
    hc.on = hc.ready = true; hc.list = kBase; hc.runStop = 1; hc.ahit = 0x1234; hc.ie = irq; hc.upmcrs = 1; wbFlags = 7;
    for (unsigned i = 0; i < kVendorCount; ++i) hc.vendor[kVendorRegisters[i]] = 0x1000 + i;
    for (unsigned i = 0; i < kLinkCount; ++i) local[kLinkAttributes[i].id] = 0x40 + i;
    local[0x1568] = local[0x1583] = 5; local[0x1560] = local[0x1580] = 2; local[0x15d4] = 1; local[0x1571] = 0x11;
    peer = {{0x15a8, 7}, {0x15a7, 9}};
    goodLocal = local; goodPeer = peer; goodVendor = hc.vendor;
    gWbFlags = 7;
    uint8_t *memory = cpu + kArena / 2;
    assert(hostRecoverMemory(journal) <= kArena / 2);
    memset(memory, 0, hostRecoverMemory(journal));
    hostRecoverPrepare(mode, memory, journal);
    assert(gRecoverMode == mode && (mode < 1 || gTaskList));
}

// The last core sends the chip to sleep and wakes it (RootRest.h), with the driver's own packets. Before and after, others use it.
struct StillPort {
    uint32_t rd(uint32_t at) const { return read32(0, at); }
    void wr(uint32_t at, uint32_t value) const { hostWrite(at, value); }
    static void us(unsigned n) { IODelay(n); }
    uint32_t packet(uint8_t type, const uint8_t *body) const { return hostStillPut(type, body); }
    int answer(uint8_t type, uint32_t *value) const { return hostStillTake(type, value); }
};
static void chipSleeps() {
    StillPort port;
    ufs_rest::Kept k = {};
    if (chance(3)) attention[0xd0] = 1;          // it restarted, and says so once or twice
    const bool may = background = chance(2);
    const char *why = ufs_rest::chipDown(port, k);
    assert(!why && k.chip && !k.refused && devicePower == 0x22 && !background);
    why = ufs_rest::chipUp(port, k);
    assert(!why && !k.chip && devicePower == 0x11 && background == may && !hc.doorbell);
    ++total->slept;
}
static void everyBlock() {
    std::vector<bool> mine(kDisk);
    // First as the running system sees it: unless the flash lost its cache, each block is the last one written.
    for (uint32_t n = 0; n < known.size(); ++n) {
        const uint32_t lba = realOf(n);
        const Known &k = known[n];
        mine[lba] = true;
        const Block &b = onDisk(lba);
        Block want; fill(want, lba, b.version);
        assert(!memcmp(&b, &want, 4096));                                        // whole, of one version
        assert(b.version <= k.written);
        if (!reallyLost && !gHost.poisoned && !gHostPanic) assert(b.version == k.version ? k.version == k.written || givenUp : b.version > k.version && givenUp);
    }
    // Then after a power cut: at least what the last good SYNCHRONIZE CACHE or a forced write made durable.
    for (uint32_t n = 0; n < known.size(); ++n) {
        const uint32_t lba = realOf(n);
        Block want; fill(want, lba, flash[lba].version);
        if (flash[lba].version < known[n].floor) printf("block %u: version %u on the flash, %u promised\n", lba, flash[lba].version, known[n].floor);
        assert(!memcmp(&flash[lba], &want, 4096) && flash[lba].version >= known[n].floor);
    }
    for (uint32_t lba = 0; lba < kDisk; ++lba) if (!mine[lba]) { Block want; fill(want, lba, 0); assert(!memcmp(&flash[lba], &want, 4096) && (!writeCache.count(lba) || gHostPanic)); }
}

enum Scene { Mixed, Single, Stubborn, Forgetful, Lost, Pretend, SmallJournal, Panic, Report, Clean, kScenes };
static uint64_t runSeed;
[[noreturn]] static void failed(const char *what, int line) {
    printf("FAILED: seed %llu at %.3f ms, line %d: %s\n    last log line: %s\n", static_cast<unsigned long long>(runSeed), double(now) / 1000, line, what, lastLine.c_str());
    fflush(stdout);
    _exit(1);
}

static void scenario(uint64_t number) {
    runSeed = number;
    seed = number * 0x9e3779b97f4a7c15ULL | 1;
    if (const char *block = getenv("UFS_WATCH")) watched = uint32_t(atoi(block));
    for (int i = 0; i < 8; ++i) random(2);
    const Scene scene = Scene(number % kScenes);
    static Runner host;                                                          // this thread: sets up, waits, compares
    self = &host; runners.push_back(self);
    forgets = scene == Forgetful || (scene != Clean && chance(3));
    setUp(int(random(4)), random(2), scene == Report ? 1 : 2, scene == SmallJournal ? 2048 : 16384);
    if (chance(4)) awayOneIn = 25;                                               // threads that are slow at the worst places
    unsigned rounds = scene == SmallJournal ? 150 : 60;
    if (scene == SmallJournal) seldom = 40;                                      // syncs from above
    if (scene != Clean && scene != Pretend) plan.oneIn = 40 + random(200);
    if (scene == Single) plan.only = Fault(1 + number / kScenes % (kFaults - 1));
    if (scene == Report) { plan.only = chance(2) ? Hang : FatalStatus; mayFail = true; }
    if (scene == Stubborn || scene == Lost) plan.only = chance(2) ? LinkDead : FatalStatus;
    if (scene == Stubborn) {                                                     // together at most four attempts are in vain
        plan.oneIn = 250;
        switch (random(8)) {
        case 0: plan.stop = 1 + random(4); break;
        case 1: plan.start = 1 + random(4); break;
        case 2: plan.uicReady = 1 + random(4); break;
        case 3: plan.linkUp = 1 + random(12); break;
        case 4: plan.line = 1; break;
        case 5: plan.nop = 1 + random(40); break;
        case 6: plan.power = 1 + random(4); break;
        case 7: plan.linkUp = 3; plan.power = 1; plan.start = 1; break;
        }
    }
    if (scene == Lost) { plan.linkUp = plan.start = 0; plan.oneIn = 150; mayFail = true; switch (random(6)) {
    case 5: {
        static const Fault kinds[] = {Hang, ErrorHeld, FatalStatus, NoAbort, Error};
        badNumber = random(kCallers * kShare); badBlock = realOf(badNumber); plan.only = kinds[random(5)]; plan.oneIn = 0; ++total->bad; break;
    }
    case 4: plan.only = FatalStatus; plan.oneIn = 6; awayOneIn = 25; break; case 0: plan.linkUp = 1000; break; case 1: plan.start = 1000; break; case 2: plan.stop = 1000; break; case 3: plan.nop = 1000; break; } }
    if (chance(4)) plan.taskLess = 1 + random(3);
    std::vector<std::thread> threads;
    std::vector<Runner *> callers;
    for (unsigned who = 0; who < kCallers; ++who) {
        Runner *r = new Runner; runners.push_back(r); callers.push_back(r);
        threads.emplace_back([=] { r->go.acquire(); self = r; caller(who, rounds); r->done = true; pick(); });
    }
    const auto running = [&] { for (Runner *r : callers) if (!r->done) return true; return false; };
    if (scene == Panic) {
        // At any moment, also in the middle of a recovery, all processors but one stand still, and that one writes the log.
        plan.oneIn = 60;
        const uint64_t at = now + 2000 + random(chance(2) ? 200000 : 12000000);
        while (running() && now < at && !((gOutstanding & kUfsGate) && chance(30))) sleepUntil(now + 300 + random(20000));
        if (gHost.poisoned) { total->runs++; _exit(0); }
        if (gOutstanding & kUfsGate) ++total->held;
        for (Runner *r : callers) r->frozen = true;
        hostLock.held = false;
        gHostPanic = true;
        plan = {};
        if (chance(3)) { plan.only = chance(2) ? Hang : LinkDead; plan.oneIn = 6; plan.linkUp = random(4); }
        uint8_t *const page = pagesOf(kCallers);
        lend(page, 16 * 4096, true);
        gLogOpen = false;
        unsigned good = 0;
        for (unsigned i = 0; i < 12; ++i) {
            const uint32_t n = random(kCallers * kShare - 16);
            std::vector<uint32_t> v(16);
            for (uint32_t b = 0; b < 16; ++b) { Block image; fill(image, realOf(n + b), v[b] = ++known[n + b].written); memcpy(page + b * 4096, &image, 4096); }
            const IOReturn status = hostWrite4k(0, windowFirst + n, 16, page, true);
            if (status != kIOReturnSuccess) { assert(gPanicResets == 2 && gHost.poisoned); break; }
            ++good;
            for (uint32_t b = 0; b < 16; ++b) assert(onDisk(realOf(n + b)).version == v[b]);
            for (uint32_t b = 0; b < 16; ++b) known[n + b].floor = v[b];
        }
        ++total->panics; total->panicResets += gPanicResets;
        if (!plan.only) assert(good == 12);
        everyBlock();
        ++total->runs;
        fflush(stdout);
        _exit(0);
    }
    if (scene == Pretend) {
        rounds = 100;
        for (unsigned i = 0; i < 5 && running(); ++i) {
            sleepUntil(now + random(4000));
            const uint64_t resets = gRecoverStats.resets, aborts = gRecoverStats.aborts;
            const unsigned lines = lineResets;
            gPretendLevel = 1 + random(3);
            __atomic_fetch_or(&gOutstanding, kUfsPretend, __ATOMIC_RELEASE);
            const auto tested = [&] { return gPretendLevel == 1 ? gRecoverStats.aborts > aborts || gRecoverStats.resets > resets : gRecoverStats.resets > resets; };
            while (running() && ((gOutstanding & kUfsPretend) || !tested())) sleepUntil(now + 100);
            while (gRecoverBusy) sleepUntil(now + 100);
            if (gOutstanding & kUfsPretend) break;                               // no read came any more
            assert(tested());
            assert(gPretendLevel != 3 || lineResets > lines);
            ++total->pretended[gPretendLevel];
        }
        gOutstanding = gOutstanding & ~kUfsPretend;
    }
    while (running()) sleepUntil(now + 5000);
    for (auto &t : threads) t.join();
    assert(!gRecoverBusy && !gJournalBusy && !(gOutstanding & kUfsGate) == !(gHost.poisoned && gRecoverMode == 2));
    if (gHost.poisoned) { ++total->quarantined; assert(scene == Report || !hc.on || plan.stop); if (scene != Report) assert(gRecoverStats.resetTries >= gRecoverStats.resets - 1 + kHostResets || gRecoverStats.resets == kResetsKept); }
    else {
        // Every slot is free but one that an RPMB command may have kept, as before recovery existed.
        const uint32_t all = (1u << (gSlotCount - 1)) - 1;
        assert(gSlotFree == all || (gRpmbState == 2 && __builtin_popcount(all & ~gSlotFree) == 1));
        if (gRpmbState != 2) assert(!uint32_t(gOutstanding) && !hc.doorbell);
        if (scene == Clean) assert(!gRecoverStats.events && lastLine.find("recovery on") != std::string::npos);
        // A write after everything, and a last SYNCHRONIZE CACHE: it says no exactly when the flash forgot something it had acknowledged.
        plan = {};
        const IOReturn last = hostSyncCache();
        if (last == kIOReturnSuccess) for (Known &k : known) k.floor = k.version; else assert(reallyLost && gRecoverStats.lost);
        if (!gHost.poisoned && !uint32_t(gOutstanding) && !hc.doorbell) {
            chipSleeps();
            assert(hostSyncCache() == last);
        }
    }
    everyBlock();
    const UfsRecoverStats &s = gRecoverStats;
    ++total->runs; total->late += s.late; total->aborts += s.aborts; total->resets += s.resets; total->sent += s.sent; total->gaveUp += s.gaveUp;
    total->lost += s.lost; total->checked += s.checked; total->forced += s.forcedSyncs;
    if (s.resets) ++total->tries[s.resetTries / s.resets > 5 ? 5 : s.resetTries / s.resets];
    if (loud) printf("%10.3f ms  done: %u commands at once at most, %llu recoveries, %llu resets\n", double(now) / 1000, unsigned(total->most), (unsigned long long)s.events, (unsigned long long)s.resets);
    fflush(stdout);
    _exit(0);
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    total = static_cast<Shared *>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0));
    memset(cpu, 0xee, kMemory); memset(ram, 0x77, kMemory);                      // once: the runs are copies of this process
    memset(cpu, 0, 4096); memset(ram, 0, 4096);
    for (uint32_t lba = 0; lba < kDisk; ++lba) fill(flash[lba], lba, 0);
    if (argc == 2) { loud = true; scenario(strtoull(argv[1], nullptr, 0)); }
    const uint64_t first = argc > 2 ? strtoull(argv[1], nullptr, 0) : 1, count = argc > 2 ? strtoull(argv[2], nullptr, 0) : 600;
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned running = 0, bad = 0;
    const auto reap = [&] { int status = 0; if (wait(&status) > 0) { --running; bad += status != 0; } };
    for (uint64_t n = first; n < first + count && bad < 5; ++n) {
        while (running >= unsigned(processors)) reap();
        const pid_t child = fork();
        if (!child) { alarm(300); scenario(n); }
        ++running;
    }
    while (running) reap();
    const Shared &t = *total;
    const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    printf("%llu runs, %llu commands, up to %llu at once\n  faults:", u(t.runs), u(t.commands), u(t.most));
    for (unsigned f = 1; f < kFaults; ++f) printf(" %s %llu%s", faultNames[f], u(t.faults[f]), f + 1 < kFaults ? "," : "\n");
    printf("  %llu late, %llu taken back, %llu resets (runs by tries: %llu/%llu/%llu/%llu/%llu), %llu sent again, %llu given up (%llu runs by chance), %llu quarantined\n", u(t.late), u(t.aborts), u(t.resets),
           u(t.tries[1]), u(t.tries[2]), u(t.tries[3]), u(t.tries[4]), u(t.tries[5]), u(t.sent), u(t.gaveUp), u(t.unlucky), u(t.quarantined));
    printf("  the flash forgot its cache %llu times: %llu runs noticed, %llu blocks read back; %llu syncs of the journal's own\n", u(t.forgotten), u(t.lost), u(t.checked), u(t.forced));
    printf("  tests %llu/%llu/%llu; panics %llu, %llu in the middle of a recovery, %llu resets in them; RPMB frames %llu\n", u(t.pretended[1]), u(t.pretended[2]), u(t.pretended[3]), u(t.panics), u(t.held),
           u(t.panicResets), u(t.rpmb));
    printf("  the chip slept in %llu runs\n", u(t.slept));
    if (bad) { printf("%u runs FAILED\n", bad); return 1; }
    if (t.slept * 2 < t.runs) { puts("the chip hardly ever slept"); return 1; }
    if (t.unlucky * 100 > t.runs) { printf("%llu runs with a command given up: too many\n", u(t.unlucky)); return 1; }
    if (count >= 600) {                                                          // nothing passes because it was never tried
        for (unsigned f = 1; f < kFaults; ++f) if (!t.faults[f]) { printf("fault %s never came\n", faultNames[f]); return 1; }
        if (!t.late || !t.aborts || !t.resets || !t.tries[2] || !t.quarantined || !t.lost || !t.checked || !t.forced || !t.pretended[1] || !t.pretended[2] || !t.pretended[3] || !t.held || !t.panicResets || !t.rpmb || !t.bad) { puts("a part was never tried"); return 1; }
    }
    puts("recovery: all passed");
    return 0;
}
