// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (SM8850P): the memory's and the system cache's clock for what the processors do. Android raises both with the cores' clocks and with
// the bandwidth (qcom,memlat, qcom,bwmon-ddr); in macOS nobody asked for the processors, so only what display and GPU need was there.
// BaldurCpuFreq calls baldur_memory_look() with every look at the cores (20 to 40 ms); MemoryPolicy.h decides.
// Requests go to the buses MC4 and SH5 through the "fast path" request slot of the application processor's RPMh interface, which exists for
// exactly this (qcom,dcvs-fp) and which no other driver here uses. They only add to what others ask for.
// Read besides: the bandwidth counter at the memory (qcom,bwmon-ddr@31091000, its interrupt stays off; BandwidthCounter.h) and the memory's real
// clock (its period in picoseconds, mccc 0x310ba000 + 0x50).
// Boot argument baldur-mem: 0 or absent nothing, 1 only reads and reports, 2 requests follow the work, 3 always the highest.
// sysctl debug.baldur_mem changes it; baldur-mem-ab=<s>: 1 and 2 in turns.
// baldur-mem-base, debug.baldur_mem_base: 0 the boot program's request for 3187 MHz stays, 1 it is taken over with modes 2 and 3 (MemoryPolicy.h, kLeft).
// A sleep needs it taken over: only then does the memory go down with it (baldur_memory_rest).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include "../BaldurPlatform/BaldurSwitch.h"
#include "../BaldurQcom/QcomRpmh.h"
#include "BandwidthCounter.h"
#include "MemoryPolicy.h"

extern "C" void baldur_memory_start(void);
extern "C" void baldur_memory_look(const uint32_t mhz[2], const uint32_t busy[2], bool lit, bool touched, bool moving, bool saving, bool boost, uint8_t floors);
extern "C" uint32_t baldur_memory_mhz(void);
extern "C" bool baldur_memory_rest(bool rest, uint32_t *address, uint32_t *word);
extern "C" bool baldur_dp_live(void) __attribute__((weak_import));             // BaldurDp: a picture on the monitor

#define LOG(format, ...) IOLog("BALDUR Memory: " format "\n", ##__VA_ARGS__)

namespace {

constexpr uint32_t kBlock = 0xd00, kSlot = 7, kDatabaseBytes = 0x20000;         // qcom,tcs-offset; slots: 3 active, 2 sleep, 2 wake, then this one
constexpr uint64_t kSecond = 19200000;
volatile uint32_t *gRsc, *gCounter, *gClock;
QcomRscLayout gLayout;
baldur_memory::Bus gMemory, gCache;
baldur_memory::Bus gLeft[2];                            // MC0 and SH0, where the boot program's request stands
volatile uint32_t gBase;                                // debug.baldur_mem_base
bool gTaken;                                            // it is ours
volatile bool gRest, gAnew;                             // baldur_memory_rest: all cores are about to stand still; afterwards everything is asked for anew
volatile bool gStill;                                   // the looks have seen gRest, and only the base request stands
baldur_memory::Governor gGovernor;
volatile uint32_t gMode;
uint32_t gAb, gSent, gRequests, gBusy;                  // gSent: the rung last asked for
bool gReady;
baldur_bandwidth::Field gField;
struct {
    uint64_t begun, looks, megabytes, rungs, fast, clocks;
    uint32_t most;
    unsigned lines;
} gTold;

volatile uint32_t *window(uint64_t pa, uint64_t size)
{
    IODeviceMemory *m = IODeviceMemory::withRange(pa, size);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(m);
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}
uint32_t rd(volatile uint32_t *w, uint32_t at)
{
    const uint32_t v = w[at / 4];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}
void wr(volatile uint32_t *w, uint32_t at, uint32_t v)
{
    w[at / 4] = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint64_t ticks()
{
    uint64_t v;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v)::"memory");
    return v;
}

// ---- the bandwidth counter ----

constexpr uint32_t kIrqEnable = 0x0c, kEnable = 0x10, kClear = 0x14, kWindow = 0x20, kThresholds = 0x24, kActions = 0x30, kRepeats = 0x34, kBytes = 0x38,
                   kTimer = 0x3c, kMost = 0x44;                                 // bwmon5; bytes in 64 KiB

void restart(uint32_t what)                             // from zero, 1 the count, 2 the zones' highest; the write does not clear itself on every chip
{
    wr(gCounter, kClear, what);
    wr(gCounter, kClear, 0);
}
void begin(uint32_t ticks)
{
    wr(gCounter, kIrqEnable, 0);
    wr(gCounter, kEnable, 0);
    wr(gCounter, kWindow, ticks);
    restart(3);
    wr(gCounter, kEnable, 1);
}
uint32_t highestWindow()
{
    uint32_t most[4];
    for (unsigned i = 0; i < 4; ++i) most[i] = rd(gCounter, kMost + 4 * i);
    return baldur_bandwidth::highest(most);
}

// MIB read from MUCH, going round in it: far more than the caches hold comes between two reads of the same line. The ticks it took.
uint64_t readMemory(const uint8_t *much, size_t size, size_t *at, uint32_t mib)
{
    const uint64_t from = ticks();
    for (uint64_t left = uint64_t(mib) << 20; left; left -= 64) {
        (void)*reinterpret_cast<const volatile uint64_t *>(much + *at);
        if ((*at += 64) == size) *at = 0;
    }
    __asm__ volatile("dsb ld" ::: "memory");
    return ticks() - from;
}

// Reads what is known and looks how the counter shows it: how wide its field is decides how it can be used, or whether at all.
baldur_bandwidth::Field tryCounter()
{
    using namespace baldur_bandwidth;
    constexpr size_t kSize = 48u << 20;
    uint8_t *much = static_cast<uint8_t *>(IOMallocData(kSize));
    if (!much) return Field::unusable;
    memset(much, 1, kSize);
    size_t at = 0;
    (void)readMemory(much, kSize, &at, 48);             // what memset left in the caches is written back before anything is counted
    uint32_t raw[3];
    for (unsigned i = 0; i < 3; ++i) {
        begin(kLongWindow);
        const uint64_t took = readMemory(much, kSize, &at, kTries[i]);
        raw[i] = rd(gCounter, kBytes);
        const uint32_t timer = rd(gCounter, kTimer);
        LOG("counter: %u MiB read in %llu us: register %08x, timer %u of %llu ticks, zones %08x %08x %08x %08x", kTries[i], took * 1000000 / kSecond, raw[i],
            timer, took, rd(gCounter, kMost), rd(gCounter, kMost + 4), rd(gCounter, kMost + 8), rd(gCounter, kMost + 12));
    }
    Field field = judge(raw);
    if (field == Field::narrow) {                       // the counter's own windows then, as Linux sets them; do they say what was read?
        for (unsigned i = 0; i < 3; ++i) wr(gCounter, kThresholds + 4 * i, 0);
        wr(gCounter, kActions, 0x95250901);
        wr(gCounter, kRepeats, 0xffffffff);
        begin(kShortWindow);
        const uint64_t took = readMemory(much, kSize, &at, 400);
        const uint32_t said = highestWindow(), known = rate(400 * 16, uint32_t(took));
        LOG("counter: windows of 2 ms: %u MB/s in the highest, %u MB/s were read", said, known);
        if (!agrees(said, known)) field = Field::unusable;
    }
    IOFreeData(much, kSize);
    LOG("counter: %s", field == Field::wide ? "usable, 13 bits or more: the average between two looks" :
        field == Field::narrow ? "usable, 12 bits: the highest window of 2 ms between two looks" : "NOT usable, the cores' clocks decide alone");
    return field;
}

// MB/s since it was last asked, or kUnknown: too soon after that to say (it counts on), or so long ago that it says nothing about now.
uint32_t traffic(uint64_t now)
{
    using namespace baldur_bandwidth;
    static uint64_t begun;                              // when the counter last began from zero
    const uint64_t passed = now - begun;
    if (gField == Field::unusable || passed < (gField == Field::narrow ? 2 * kShortWindow : kSecond / 1000)) return kUnknown;
    uint32_t found;
    if (gField == Field::narrow) {
        found = highestWindow();
        restart(3);
    } else {
        const uint32_t raw = rd(gCounter, kBytes);
        found = average(raw, rd(gCounter, kTimer), passed);
        restart(1);
    }
    begun = now;
    return passed < kSecond / 2 ? found : kUnknown;
}

uint32_t clockMHz()
{
    const uint32_t period = gClock ? rd(gClock, 0x50) : 0;
    return period > 100 && period < 100000 ? 1000000 / period : 0;
}

// ---- requests ----

// Free again: then the controller has taken the last request, and the sleep may count on it (BaldurIdle/SleepLists.h). Only the sender asks.
bool idle()
{
    const bool is = rd(gRsc, kBlock + gLayout.tcs_stride * kSlot + gLayout.status) & 1;
    if (is) qcom_rpmh_answered(kSlot);
    return is;
}
bool settled()
{
    for (unsigned n = 0; n < 500 && !idle(); ++n) IODelay(10);
    return idle();
}

// Both buses in one request. Not waited for: the next one checks whether the slot is free again. False: it is not, ask later.
bool send(const uint32_t address[2], const uint32_t value[2])
{
    if (!idle()) {
        ++gBusy;
        return false;
    }
    QcomRpmhWrite writes[16];
    const unsigned count = qcom_rpmh_active_request(&gLayout, kSlot, address, value, 2, writes, 16);
    for (unsigned i = 0; i < count; ++i) wr(gRsc, kBlock + writes[i].offset, writes[i].value);
    ++gRequests;
    return count != 0;
}
bool ask(uint32_t rung)
{
    const uint32_t address[2] = {gMemory.address, gCache.address};
    const uint32_t value[2] = {baldur_memory::vote(gMemory, baldur_memory::kRungs[rung].memory), baldur_memory::vote(gCache, baldur_memory::kRungs[rung].cache)};
    if (!send(address, value)) return false;
    gSent = rung;
    return true;
}
// The boot program's request: a small one in its place, or as it was.
bool take(bool ours)
{
    using namespace baldur_memory;
    const uint32_t address[2] = {gLeft[0].address, gLeft[1].address};
    const uint32_t value[2] = {ours ? kSmallRequest : kLeftMemory, ours ? kSmallRequest : vote(gLeft[1], kLeft[1])};
    if (!send(address, value)) return false;
    gTaken = ours;
    static unsigned told;                               // it is asked for anew after every sleep
    if (told++ < 6) LOG("the boot program's request is %s: MC0 %08x, SH0 %08x; the memory ran at %u MHz", ours ? "taken over" : "put back", value[0], value[1], clockMHz());
    return true;
}

bool request(bool base, uint32_t rung)
{
    using baldur_memory::Send;
    switch (baldur_memory::step(gTaken, base, rung, gSent)) {
    case Send::rung: return ask(rung);
    case Send::take: return take(true);
    case Send::giveBack: return take(false);
    case Send::nothing: break;
    }
    return true;
}

bool askAndWait(uint32_t rung)
{
    return ask(rung) && settled();
}

int modeSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    int changed;
    uint32_t wanted;
    const int error = baldur_switch::number(oid, request, gMode, 0, 3, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gMode, wanted, __ATOMIC_RELAXED);
    return error;
}
int baseSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    int changed;
    uint32_t wanted;
    const int error = baldur_switch::number(oid, request, gBase, 0, 1, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gBase, wanted, __ATOMIC_RELAXED);
    return error;
}
struct sysctl_oid gModeOid, gBaseOid;

void report(uint64_t now, uint32_t mode)
{
    if (!gTold.looks) return;
    LOG("%llu s %s: %llu MB/s on average, %u at most; rung %llu.%llu of %u, memory %llu MHz on average, now %u; %u requests, %u waited; the base is %s",
        (now - gTold.begun) / kSecond, mode == 3 ? "at the highest" : mode == 2 ? "by the work" : "not asked for", gTold.megabytes / gTold.looks, gTold.most,
        gTold.rungs / gTold.looks, gTold.rungs * 10 / gTold.looks % 10, baldur_memory::kTop, gTold.clocks ? gTold.fast / gTold.clocks : 0, clockMHz(), gRequests, gBusy,
        gTaken ? "ours" : "the boot program's");
    const unsigned lines = gTold.lines + 1;
    gTold = {};
    gTold.begun = now, gTold.lines = lines;
}

}  // namespace

uint32_t baldur_memory_mhz(void) { return clockMHz(); }

// For a sleep of the whole tablet (BaldurIdle/BaldurSleep.cpp). REST: only the base request stands from now on; without this the memory keeps the clock of the last
// moment awake until the wake, up to 2092 MHz. True: that has happened, and ADDRESS and WORD say what the base is, on the memory's bus. Not REST: the cores run again.
bool baldur_memory_rest(bool rest, uint32_t *address, uint32_t *word)
{
    if (!rest) __atomic_store_n(&gAnew, true, __ATOMIC_RELEASE);
    __atomic_store_n(&gStill, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gRest, rest, __ATOMIC_RELEASE);
    if (!rest || !__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) return false;
    for (unsigned n = 0; n < 120; ++n) {                 // only the looks send, and with the screen dark they come up to 250 ms apart
        if (__atomic_load_n(&gStill, __ATOMIC_ACQUIRE)) {
            *address = gLeft[0].address, *word = baldur_memory::kSmallRequest;
            return true;
        }
        IOSleep(5);
    }
    return false;
}

void baldur_memory_look(const uint32_t mhz[2], const uint32_t busy[2], bool lit, bool touched, bool moving, bool saving, bool boost, uint8_t floors)
{
    static uint32_t before;
    static uint64_t turn;
    if (!__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) return;
    uint32_t mode = __atomic_load_n(&gMode, __ATOMIC_RELAXED);
    const uint64_t now = ticks();
    if (gAb && mode == 2) {
        if (!turn) turn = now;
        if ((now - turn) / kSecond / gAb & 1) mode = 1;
    }
    if (mode != before) {
        if (before) report(now, before);
        before = mode;
    }
    const bool base = mode >= 2 && gLeft[0].address && __atomic_load_n(&gBase, __ATOMIC_RELAXED);
    if (!mode) {
        (void)request(base, 0);
        return;
    }
    const uint32_t bandwidth = traffic(now);
    if (!gTold.begun) gTold.begun = now;
    const baldur_memory::Look look = {{mhz[0], mhz[1]}, {busy[0], busy[1]}, bandwidth, lit, touched, moving, saving, boost, floors, base || gTaken,
                                      baldur_dp_live && baldur_dp_live()};
    uint32_t want = gGovernor.next(look);
    if (mode == 3) want = baldur_memory::kTop;
    if (mode == 1 && !gTaken) want = 0;
    const bool rest = __atomic_load_n(&gRest, __ATOMIC_ACQUIRE);
    if (rest) want = 0;
    else if (__atomic_exchange_n(&gAnew, false, __ATOMIC_ACQ_REL)) gTaken = false, gSent = 0;  // step() sends both again
    (void)request(base, want);
    if (rest && !gSent && gTaken && settled()) __atomic_store_n(&gStill, true, __ATOMIC_RELEASE);
    ++gTold.looks;
    gTold.rungs += gSent;
    if (bandwidth != baldur_memory::kUnknown) {
        gTold.megabytes += bandwidth;
        if (bandwidth > gTold.most) gTold.most = bandwidth;
    }
    if (gTold.looks % 8 == 0)
        if (const uint32_t c = clockMHz()) gTold.fast += c, ++gTold.clocks;
    if ((now - gTold.begun) / kSecond >= (gTold.lines < 12 ? 20 : 300)) report(now, mode);
}

void baldur_memory_start(void)
{
    uint32_t mode = 0;
    if (!PE_parse_boot_argn("baldur-mem", &mode, sizeof mode) || !mode || gReady) return;
    (void)PE_parse_boot_argn("baldur-mem-ab", &gAb, sizeof gAb);
    uint32_t base = 0;
    if (PE_parse_boot_argn("baldur-mem-base", &base, sizeof base) && base <= 1) gBase = base;
    gRsc = window(0x18920000, 0x10000);                 // rsc@18900000, drv-2
    gCounter = window(0x31091000, 0x1000);
    gClock = window(0x310ba000, 0x1000);
    volatile uint32_t *database = window(0x81c60000, kDatabaseBytes);
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kDatabaseBytes));
    if (!gRsc || !gCounter || !gClock || !database || !copy) {
        LOG("not all registers could be mapped");
        if (copy) IOFreeData(copy, kDatabaseBytes);
        return;
    }
    for (uint32_t at = 0; at < kDatabaseBytes; at += 4) {
        const uint32_t word = database[at / 4];
        memcpy(copy + at, &word, 4);
    }
    const bool known = baldur_memory::find(copy, kDatabaseBytes, "MC4", &gMemory) && baldur_memory::find(copy, kDatabaseBytes, "SH5", &gCache);
    if (!baldur_memory::find(copy, kDatabaseBytes, "MC0", &gLeft[0]) || !baldur_memory::find(copy, kDatabaseBytes, "SH0", &gLeft[1])) gLeft[0] = {};
    LOG("left by the boot program: MC0 %08x unit %u width %u, SH0 %08x unit %u width %u", gLeft[0].address, gLeft[0].unit, gLeft[0].width, gLeft[1].address,
        gLeft[1].unit, gLeft[1].width);
    IOFreeData(copy, kDatabaseBytes);
    const uint32_t version = rd(gRsc, 0);
    gLayout = qcom_rsc_layout(version);
    LOG("MC4 %08x unit %u width %u, SH5 %08x unit %u width %u; slot %u of version %08x is %s; the memory runs at %u MHz", gMemory.address, gMemory.unit,
        gMemory.width, gCache.address, gCache.unit, gCache.width, kSlot, version, idle() ? "free" : "BUSY", clockMHz());
    gField = tryCounter();
    if (!known || !idle()) {
        LOG("no requests: %s", known ? "the slot is not free" : "the database does not know the buses");
        if (mode > 1) mode = 1;
    }
    if (mode > 1) {                                     // does the memory follow? Then back.
        const uint32_t was = clockMHz();
        const bool sent = askAndWait(baldur_memory::kTop);
        IOSleep(5);
        const uint32_t high = clockMHz();
        const bool back = askAndWait(0);
        IOSleep(5);
        LOG("tried: %u MHz, asked for the highest (%s) %u MHz, taken back (%s) %u MHz", was, sent ? "answered" : "NO ANSWER", high, back ? "answered" : "NO ANSWER",
            clockMHz());
        if (!sent || !back) mode = 1;
    }
    gMode = mode;
    __atomic_store_n(&gReady, true, __ATOMIC_RELEASE);
    baldur_switch::publish(gModeOid, "baldur_mem", modeSysctl, "BaldurMemory: 0 no requests, 1 only read, 2 by the work, 3 always the highest",
                           baldur_switch::Who::Root);
    baldur_switch::publish(gBaseOid, "baldur_mem_base", baseSysctl, "The boot program's request for 3187 MHz: 0 it stays, 1 the driver asks for what is needed",
                           baldur_switch::Who::Root);
}
