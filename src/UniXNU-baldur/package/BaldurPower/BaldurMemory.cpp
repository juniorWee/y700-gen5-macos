// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (SM8850P): the memory's and the system cache's clock for what the processors do. Android raises both with the cores' clocks and with
// the bandwidth (qcom,memlat, qcom,bwmon-ddr); in macOS nobody asked for the processors, so only what display and GPU need was there.
// BaldurCpuFreq calls baldur_memory_look() with every look at the cores (20 to 40 ms); MemoryPolicy.h decides.
// Requests go to the buses MC4 and SH5 through the "fast path" request slot of the application processor's RPMh interface, which exists for
// exactly this (qcom,dcvs-fp) and which no other driver here uses. They only add to what others ask for.
// Read besides: the bandwidth counter at the memory (qcom,bwmon-ddr@31091000, its interrupt stays off) and the memory's real clock (its period in
// picoseconds, mccc 0x310ba000 + 0x50).
// Boot argument baldur-mem: 0 or absent nothing, 1 only reads and reports, 2 requests follow the work, 3 always the highest.
// sysctl debug.baldur_mem changes it; baldur-mem-ab=<s>: 1 and 2 in turns.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include "../BaldurQcom/QcomRpmh.h"
#include "MemoryPolicy.h"

extern "C" void baldur_memory_start(void);
extern "C" void baldur_memory_look(const uint32_t mhz[2], const uint32_t busy[2], bool lit, bool touched, bool moving, bool saving, bool boost, uint8_t floors);
extern "C" uint32_t baldur_memory_mhz(void);

#define LOG(format, ...) IOLog("BALDUR Memory: " format "\n", ##__VA_ARGS__)

namespace {

constexpr uint32_t kBlock = 0xd00, kSlot = 7, kDatabaseBytes = 0x20000;         // qcom,tcs-offset; slots: 3 active, 2 sleep, 2 wake, then this one
constexpr uint64_t kSecond = 19200000;
volatile uint32_t *gRsc, *gCounter, *gClock;
QcomRscLayout gLayout;
baldur_memory::Bus gMemory, gCache;
baldur_memory::Governor gGovernor;
volatile uint32_t gMode;
uint32_t gAb, gSent, gRequests, gBusy;                  // gSent: the rung last asked for
bool gReady, gCounts;
struct {
    uint64_t begun, last, looks, megabytes, rungs, fast, clocks;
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

constexpr uint32_t kIrqEnable = 0x0c, kEnable = 0x10, kClear = 0x14, kWindow = 0x20, kBytes = 0x38, kTimer = 0x3c;      // bwmon5; bytes in 64 KiB

void restart()                                          // from zero; the write to kClear does not clear itself on every chip
{
    wr(gCounter, kClear, 1);
    wr(gCounter, kClear, 0);
}

// True when it counts what is known to have been read. The whole system runs meanwhile, so more is right as well.
bool tryCounter()
{
    constexpr size_t kSize = 48u << 20;
    uint8_t *much = static_cast<uint8_t *>(IOMallocData(kSize));
    if (!much) return false;
    memset(much, 1, kSize);
    wr(gCounter, kIrqEnable, 0);
    wr(gCounter, kEnable, 0);
    restart();
    wr(gCounter, kWindow, 0xffffff);                    // 0.87 s of its 19.2 MHz clock
    wr(gCounter, kEnable, 1);
    const uint64_t begin = ticks();
    uint64_t sum = 0;
    for (size_t i = 0; i < kSize; i += 64) sum += *reinterpret_cast<volatile uint64_t *>(much + i);
    const uint32_t bytes = rd(gCounter, kBytes), timer = rd(gCounter, kTimer);
    const uint64_t took = ticks() - begin;
    IOFreeData(much, kSize);
    const uint32_t counted = bytes / 16;
    const bool good = counted >= 40 && counted < 4000;
    LOG("counter: 48 MB read in %llu us (%llu), it counted %u MB in %u ticks: %s", took * 1000000 / kSecond, sum & 1, counted, timer,
        good ? "usable" : "NOT usable, the cores' clocks decide alone");
    return good;
}

uint32_t clockMHz()
{
    const uint32_t period = gClock ? rd(gClock, 0x50) : 0;
    return period > 100 && period < 100000 ? 1000000 / period : 0;
}

// ---- requests ----

bool idle() { return rd(gRsc, kBlock + gLayout.tcs_stride * kSlot + gLayout.status) & 1; }

// Both buses in one request. Not waited for: the next one checks whether the slot is free again. False: it is not, ask later.
bool ask(uint32_t rung)
{
    if (!idle()) {
        ++gBusy;
        return false;
    }
    const uint32_t address[2] = {gMemory.address, gCache.address};
    const uint32_t value[2] = {baldur_memory::vote(gMemory, baldur_memory::kRungs[rung].memory), baldur_memory::vote(gCache, baldur_memory::kRungs[rung].cache)};
    QcomRpmhWrite writes[16];
    const unsigned count = qcom_rpmh_active_request(&gLayout, kSlot, address, value, 2, writes, 16);
    for (unsigned i = 0; i < count; ++i) wr(gRsc, kBlock + writes[i].offset, writes[i].value);
    gSent = rung;
    ++gRequests;
    return count != 0;
}

bool askAndWait(uint32_t rung)
{
    if (!ask(rung)) return false;
    for (unsigned n = 0; n < 500 && !idle(); ++n) IODelay(10);
    return idle();
}

int modeSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = gMode;
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > 3) return EINVAL;
    __atomic_store_n(&gMode, wanted, __ATOMIC_RELAXED);
    return 0;
}
struct sysctl_oid gModeOid;

void report(uint64_t now, uint32_t mode)
{
    if (!gTold.looks) return;
    LOG("%llu s %s: %llu MB/s on average, %u at most; rung %llu.%llu of %u, memory %llu MHz on average, now %u; %u requests, %u waited",
        (now - gTold.begun) / kSecond, mode == 3 ? "at the highest" : mode == 2 ? "by the work" : "not asked for", gTold.megabytes / gTold.looks, gTold.most,
        gTold.rungs / gTold.looks, gTold.rungs * 10 / gTold.looks % 10, baldur_memory::kTop, gTold.clocks ? gTold.fast / gTold.clocks : 0, clockMHz(), gRequests, gBusy);
    const unsigned lines = gTold.lines + 1;
    const uint64_t last = gTold.last;
    gTold = {};
    gTold.begun = now, gTold.last = last, gTold.lines = lines;
}

}  // namespace

uint32_t baldur_memory_mhz(void) { return clockMHz(); }

void baldur_memory_look(const uint32_t mhz[2], const uint32_t busy[2], bool lit, bool touched, bool moving, bool saving, bool boost, uint8_t floors)
{
    static uint32_t before;
    static uint64_t turn;
    if (!gReady) return;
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
    if (!mode) {
        if (gSent) (void)ask(0);
        return;
    }
    uint32_t bandwidth = baldur_memory::kUnknown;
    if (gCounts) {
        const uint32_t bytes = rd(gCounter, kBytes);
        const uint64_t passed = now - gTold.last;
        restart();
        if (gTold.last && passed > kSecond / 1000 && passed < kSecond / 2) bandwidth = uint32_t(uint64_t(bytes) * 65536 * kSecond / passed / 1000000);
    }
    gTold.last = now;
    if (!gTold.begun) gTold.begun = now;
    const baldur_memory::Look look = {{mhz[0], mhz[1]}, {busy[0], busy[1]}, bandwidth, lit, touched, moving, saving, boost, floors};
    uint32_t want = gGovernor.next(look);
    if (mode == 3) want = baldur_memory::kTop;
    if (mode == 1) want = 0;
    if (want != gSent) (void)ask(want);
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
    IOFreeData(copy, kDatabaseBytes);
    const uint32_t version = rd(gRsc, 0);
    gLayout = qcom_rsc_layout(version);
    LOG("MC4 %08x unit %u width %u, SH5 %08x unit %u width %u; slot %u of version %08x is %s; the memory runs at %u MHz", gMemory.address, gMemory.unit,
        gMemory.width, gCache.address, gCache.unit, gCache.width, kSlot, version, idle() ? "free" : "BUSY", clockMHz());
    gCounts = tryCounter();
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
    gReady = true;
    gModeOid.oid_parent = &sysctl__debug_children;
    gModeOid.oid_number = OID_AUTO;
    gModeOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gModeOid.oid_name = "baldur_mem";
    gModeOid.oid_handler = modeSysctl;
    gModeOid.oid_fmt = "IU";
    gModeOid.oid_descr = "BaldurMemory: 0 no requests, 1 only read, 2 by the work, 3 always the highest";
    gModeOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gModeOid);
}
