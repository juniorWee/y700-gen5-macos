// SPDX-License-Identifier: BSD-2-Clause-Patent
// How deep the chip has rested, by its own count (ChipDepth.h). Reads only; the one message it sends asks where the control processor keeps its table.
//   baldur-depth=1  asks for the table, at the start. Without it the shared memory's count of the whole block alone.
//   sysctl debug.baldur_depth: both as text, any time
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "BaldurPlatform.h"
#include "BaldurDepth.h"
#include "BaldurSwitch.h"
#include "../BaldurQcom/Scmi.h"

#define LOG(format, ...) IOLog("BALDUR Depth: " format "\n", ##__VA_ARGS__)

namespace {

using namespace baldur_depth;

// Live device tree: smem_region@81d00000; cpucp_tx: scmi-shmem@0 of cpucp-sram@1d838000; mailbox qcom,cpucp@18830000 channel 0, its command word as at pdp0.
constexpr uint64_t kSmem = 0x81d00000, kSmemBytes = 0x200000, kSram = 0x1d838000, kMailbox = 0x18830000;
constexpr uint32_t kBell = 0x104;

struct Part {                               // a piece of a window, from an address on
    const BaldurPlatformWindow &window;
    uint64_t at;
    uint32_t rd(uint32_t offset) const
    {
        const uint32_t v = window.rd(at + offset);
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }
};

bool gAsk;                                  // baldur-depth
BaldurPlatformWindow gSmem, gHead, gNames, gValues;
uint64_t gHeadAt, gNamesAt, gValuesAt;      // in their windows, which begin at a page
Table gTable;
volatile bool gTableReady;
const char *volatile gNoTable = "not asked for (baldur-depth)";    // why there is none; the start of the log is often gone when somebody asks
int gAnswer;                                                        // the control processor's last one, and the place it told
uint64_t gPlace;
struct sysctl_oid gOid;

bool map(BaldurPlatformWindow &window, uint64_t &at, uint64_t pa, uint64_t bytes)
{
    const uint64_t page = pa & ~uint64_t(0xfff);
    at = pa - page;
    return window.open(page, (at + bytes + 0xfff) & ~uint64_t(0xfff));
}

const char *findTable()
{
    BaldurPlatformWindow sram, mailbox;
    if (!sram.open(kSram, 0x1000) || !mailbox.open(kMailbox, 0x1000)) return "its message area cannot be mapped";
    baldur_scmi::Channel<baldur_scmi::Mapped> channel = {
        {reinterpret_cast<volatile uint32_t *>(sram.va), reinterpret_cast<volatile uint32_t *>(mailbox.va + kBell)}};
    uint32_t where[2] = {}, version[1] = {};
    int rc = channel.message(0x10, 0, nullptr, 0, version, 1);
    if (!rc) rc = channel.message(kProtocol, kGetParam, kWhere, 4, where, 2);
    gAnswer = rc;
    sram.close(), mailbox.close();
    const uint64_t pa = gPlace = where[0] | uint64_t(where[1]) << 32;
    LOG("the control processor: answer %d, version %#x, its table is at %#llx", rc, version[0], (unsigned long long)pa);
    if (rc) return "it did not tell where its table is";
    if (!theirs(pa, kHeaderBytes)) return "its table is somewhere else than expected";
    if (!map(gHead, gHeadAt, pa, kHeaderBytes)) return "its table cannot be mapped";
    if (const char *wrong = header(Part{gHead, gHeadAt}, gTable)) return wrong;
    if (!map(gNames, gNamesAt, gTable.names, gTable.counters * kNameBytes) || !map(gValues, gValuesAt, gTable.values, gTable.counters * kValueBytes))
        return "its counters cannot be mapped";
    return entries(Part{gNames, gNamesAt}, gTable);
}

// Each of the others: how often and how long, since FROM if there is one.
size_t others(const Look &l, const Look *from, char *text, size_t size)
{
    size_t at = scnprintf(text, size, "; others:");
    for (unsigned n = 0; n < kOtherCount; ++n) {
        const Sleep &s = l.other[n];
        const Rest was = from && from->other[n].known ? from->other[n].rest : Rest{};
        if (!s.known) at += scnprintf(text + at, size - at, " %s ?", kOthers[n].name);
        else at += scnprintf(text + at, size - at, " %s %u (%llu ms%s)", kOthers[n].name, s.rest.times - was.times, s.rest.ms - was.ms, s.now ? ", asleep" : "");
    }
    return at;
}

int depthSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[640];
    const Look l = look();
    size_t at = l.block ? scnprintf(text, sizeof text, "whole block %u times, %llu ms", l.slept.times, l.slept.ms) : scnprintf(text, sizeof text, "whole block not counted");
    if (l.table) {
        at += scnprintf(text + at, sizeof text - at, "; table: ss3 %u (%llu ms), cl5", l.place[kBlock].times, l.place[kBlock].ms);
        for (unsigned c = 0; c < kClusters; ++c) at += scnprintf(text + at, sizeof text - at, " %u (%llu ms)", l.place[kCores + c].times, l.place[kCores + c].ms);
        at += scnprintf(text + at, sizeof text - at, ", c4");
        for (unsigned c = 0; c < kCores; ++c) at += scnprintf(text + at, sizeof text - at, " %u (%llu ms)", l.place[c].times, l.place[c].ms);
    }
    else if (const char *why = gNoTable) at += scnprintf(text + at, sizeof text - at, "; no table: %s, answer %d, place %#llx, %u counters, names %#llx, values %#llx", why,
                                                       gAnswer, (unsigned long long)gPlace, gTable.counters, (unsigned long long)gTable.names, (unsigned long long)gTable.values);
    at += others(l, nullptr, text + at, sizeof text - at);
    return SYSCTL_OUT(request, text, at + 1);
}

void openAll(void *, wait_result_t)
{
    (void)gSmem.open(kSmem, kSmemBytes);
    if (gAsk) {
        const char *wrong = findTable();
        gNoTable = wrong;
        if (wrong) LOG("no table: %s", wrong);
        else __atomic_store_n(&gTableReady, true, __ATOMIC_RELEASE), LOG("the table has %u counters, one for every core, cluster and the block", gTable.counters);
    }
    const Look now = look();
    LOG("the whole block: %s, %u times so far", now.block ? "counted" : "not counted", now.slept.times);
    baldur_switch::publishText(gOid, "baldur_depth", depthSysctl, "how deep the cores, the clusters and the whole block have rested, by the chip's own count");
    (void)thread_terminate(current_thread());
}

}  // namespace

namespace baldur_depth {

void start()
{
    uint32_t ask = 0;
    gAsk = PE_parse_boot_argn("baldur-depth", &ask, sizeof ask) && ask;
    thread_t thread = nullptr;
    if (kernel_thread_start(openAll, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

Look look()
{
    Look l = {};
    const QcomSmem smem = {gSmem.va, uint32_t(kSmemBytes)};
    l.block = smem.base && block(smem, l.slept);
    for (unsigned n = 0; smem.base && n < kOtherCount; ++n) {
        Sleep &s = l.other[n];
        s.known = counted(smem, kOthers[n].host, kOthers[n].item, __builtin_arm_rsr64("cntvct_el0"), s.rest, &s.now);
    }
    if (__atomic_load_n(&gTableReady, __ATOMIC_ACQUIRE)) l.table = read(Part{gHead, gHeadAt}, Part{gValues, gValuesAt}, gTable, l.place);
    return l;
}

bool chargerSleeps()
{
    const QcomSmem smem = {gSmem.va, uint32_t(kSmemBytes)};
    Rest rest;
    bool now = false;
    return smem.base && counted(smem, kOthers[kCharger].host, kOthers[kCharger].item, __builtin_arm_rsr64("cntvct_el0"), rest, &now) && now;
}

void tell(const Look &a, const Look &b)
{
    if (b.block) LOG("the whole block really slept %u times, %llu ms", b.slept.times - (a.block ? a.slept.times : 0), b.slept.ms - (a.block ? a.slept.ms : 0));
    else LOG("the whole block: the firmware counts nothing yet");
    char text[320];
    (void)others(b, &a, text, sizeof text);
    LOG("meanwhile%s", text + 1);
    if (!a.table || !b.table) return;
    Rest d[kPlaces];
    for (unsigned p = 0; p < kPlaces; ++p) d[p] = {b.place[p].times - a.place[p].times, b.place[p].ms - a.place[p].ms};
    LOG("ss3 %u (%llu ms); cl5 %u (%llu ms), %u (%llu ms)", d[kBlock].times, d[kBlock].ms, d[8].times, d[8].ms, d[9].times, d[9].ms);
    LOG("c4 %u (%llu ms), %u (%llu), %u (%llu), %u (%llu), %u (%llu), %u (%llu); %u (%llu), %u (%llu)", d[0].times, d[0].ms, d[1].times, d[1].ms, d[2].times, d[2].ms,
        d[3].times, d[3].ms, d[4].times, d[4].ms, d[5].times, d[5].ms, d[6].times, d[6].ms, d[7].times, d[7].ms);
}

}  // namespace baldur_depth
