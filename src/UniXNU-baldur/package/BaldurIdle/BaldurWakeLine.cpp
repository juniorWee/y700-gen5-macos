// SPDX-License-Identifier: BSD-2-Clause-Patent
// The registers behind WakeLine.h, and its test on a running macOS, without any sleep:
//   sysctl debug.baldur_wake_line=<s>    the alarm rings in that many seconds (2 to 60) and once more 3 s later; the power key's rings are told as well
//   sysctl debug.baldur_wake_told        how that went
// Nothing is written to the power chips or the wake controller unless this test or a sleep with baldur-sleep-line=1 asks for it.
#include <IOKit/IOLib.h>
#include <kern/thread.h>

#include "BaldurSwitch.h"
#include "BaldurWakeLine.h"
#include "PmicPin.h"

extern "C" {
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);    // UniXNU ArmCpu
IOReturn armcpu_spi_mask(uint32_t intid, bool masked);
}

#define LOG(format, ...) IOLog("BALDUR Sleep: wake line: " format "\n", ##__VA_ARGS__)

namespace {

struct Registers {
    BaldurPlatformWindow observers[baldur_wake::kBlocks], own[baldur_wake::kBlocks], controller, routes;
    int channels[baldur_wake::kBlocks] = {-1, -1, -1};

    bool look(baldur_wake::Block block, uint8_t reg, unsigned bytes, uint32_t *value)
    {
        const baldur_pmic::Answer answer = baldur_pmic::exchange(baldur_wake::StillChannel{{observers[block], 0}}, baldur_pmic::read(reg, bytes));
        if (answer.ok()) *value = bytes == 4 ? answer.data : answer.data & ((1u << 8 * bytes) - 1);
        return answer.ok();
    }
    bool write(baldur_wake::Block block, uint8_t reg, uint8_t value)
    {
        return baldur_pmic::exchange(baldur_wake::StillChannel{{own[block], 0}}, baldur_pmic::write(reg), value).ok();
    }
    uint32_t channel(baldur_wake::Block block, uint32_t at) {return own[block].rd(at);}
    void channel(baldur_wake::Block block, uint32_t at, uint32_t value) {own[block].wr(at, value);}
    uint32_t pdc(uint32_t at) {return controller.rd(at);}
    void pdc(uint32_t at, uint32_t value) {controller.wr(at, value);}
    uint32_t route(uint32_t at) {return routes.rd(at);}
    void route(uint32_t at, uint32_t value) {routes.wr(at, value);}
};

Registers gRegisters;
baldur_wake::Line<Registers> gTheLine(gRegisters), *gLine;    // gLine: once it is usable
const char *gMissing = "not tried yet";
bool gOpened;
uint32_t gRouterBefore;
volatile uint32_t gRings;
volatile uint64_t gRangAt;
volatile uint32_t gTesting;
uint32_t gSeconds;
char gTold[600] = "not tried yet";
struct sysctl_oid gOid, gToldOid;

constexpr uint32_t kWord = baldur_wake::kIntid / 32 * 4, kBit = 1u << baldur_wake::kIntid % 32, kRouter = 0x6000 + 8 * baldur_wake::kIntid;

void rings(void *)                  // the interrupt, while macOS runs. The line stays up until somebody has asked who it was
{
    (void)armcpu_spi_mask(baldur_wake::kIntid, true);
    gRangAt = baldur_wake::counter();
    (void)__atomic_add_fetch(&gRings, 1, __ATOMIC_ACQ_REL);
    thread_wakeup(const_cast<uint32_t *>(&gRings));
}

const char *findAll()
{
    using namespace baldur_wake;
    BaldurPlatformWindow core, map, owners;
    const bool open = core.open(0x0c400000, 0x3000) && map.open(0x0c403000, 0x8000) && owners.open(0x0c42a000, 0x8000) && core.rd(0) >> 28 == 8;
    const uint32_t count = open ? core.rd(4) & 0x1fff : 0;
    static char whose[kBlocks][64];
    const auto block = [&](uint32_t i) {return map.rd(4 * i);};
    const auto owner = [&](uint32_t i) {return owners.rd(4 * i);};
    for (unsigned n = 0; n < kBlocks; ++n) {        // the clock is only read, and belongs to somebody else on this tablet
        const int seen = baldur_pmic::channelToRead(kPeripheral[n], count, block, owner);
        gRegisters.channels[n] = n == ClockBlock ? seen : baldur_pmic::channelOf(kPeripheral[n], count, block, owner);
        snprintf(whose[n], sizeof whose[n], "block %#x: channel %d, processor %d", kPeripheral[n], seen, seen < 0 ? -1 : int(owner(uint32_t(seen)) & 7));
        LOG("%s", whose[n]);
    }
    core.close(), map.close(), owners.close();
    for (unsigned n = 0; n < kBlocks; ++n) {
        const int at = gRegisters.channels[n];
        if (at < 0) return whose[n];
        if (!gRegisters.observers[n].open(0x0c4c0000 + 0x20 * uint64_t(at), 0x20)) return "no window to read";
        if (n != ClockBlock && !gRegisters.own[n].open(0x0c900000 + 0x200 * uint64_t(at), 0x200)) return "no window to write";
    }
    if (!gRegisters.controller.open(0x0b220000, 0x10000) || !gRegisters.routes.open(0x179600f0, 0xf4)) return "no window to the wake controller";
    const IOReturn attached = armcpu_spi_attach(kIntid, false, rings, nullptr, nullptr, nullptr);
    if (attached) return "its interrupt is taken";
    (void)armcpu_spi_mask(kIntid, true);
    gLine = &gTheLine;
    return nullptr;
}

bool wait(uint32_t before, uint32_t ms)     // until the line has rung again
{
    for (uint32_t slept = 0; gRings == before && slept < ms; slept += 100) {
        assert_wait_timeout(const_cast<uint32_t *>(&gRings), THREAD_UNINT, 100, NSEC_PER_MSEC);
        if (gRings != before) (void)clear_wait(current_thread(), THREAD_AWAKENED);
        thread_block(THREAD_CONTINUE_NULL);
    }
    return gRings != before;
}

void test(void *, wait_result_t)
{
    using namespace baldur_wake;
    char *at = gTold;
    size_t left = sizeof gTold;
    const auto say = [&](const char *format, auto... what) {
        const int n = snprintf(at, left, format, what...);
        if (n > 0 && size_t(n) < left) at += n, left -= size_t(n);
    };
    gTold[0] = 0;
    const char *wrong = open();
    if (!wrong) wrong = gLine->armed ? "in use" : arm(gSeconds, true);
    if (wrong) say("not armed: %s", wrong);
    else {
        const uint64_t ms = hertz() / 1000;
        uint32_t asked = gSeconds, alarms = 0;
        for (unsigned round = 0; round < 12 && alarms < 2; ++round) {
            const uint32_t before = gRings;
            const uint64_t begin = counter();
            (void)armcpu_spi_mask(kIntid, false);
            if (!wait(before, (asked + 3) * 1000)) {
                uint32_t latched = 0, enabled = 0, state = 0, now = 0;
                (void)gRegisters.look(AlarmBlock, kLatchedClear, 1, &latched), (void)gRegisters.look(AlarmBlock, kEnable, 1, &enabled);
                (void)gRegisters.look(AlarmBlock, 0x10, 1, &state), (void)gLine->clock(&now);
                say("%u s asked for: NO ring; the alarm's block %#x latched %#x enabled %#x, channel %#x %#x, controller %#x, route %#x; ", asked, state, latched, enabled,
                    gRegisters.channel(AlarmBlock, kAccept), gRegisters.channel(AlarmBlock, kStatus), gRegisters.pdc(kPdcPin), gRegisters.route(kRouteWord));
                break;
            }
            const uint32_t rang = came();
            if (rang & Alarm) say("alarm after %u ms (%u s asked for); ", uint32_t((gRangAt - begin) / ms), asked), ++alarms;
            if (rang & Key) say("power key after %u ms; ", uint32_t((gRangAt - begin) / ms));
            if (!rang) {say("the line is up for somebody else; "); break;}
            const uint32_t quiet = gRings;
            IOSleep(1);
            (void)armcpu_spi_mask(kIntid, false);           // it has to have fallen
            IOSleep(20);
            if (gRings != quiet) {say("the line did NOT fall; "); break;}
            if (alarms < 2 && (rang & Alarm) && !next(asked = 3)) {say("NOT armed again; "); break;}
        }
    }
    (void)armcpu_spi_mask(kIntid, true);
    if (!wrong) say("%s", disarm() ? "all put back" : "NOT all put back");
    LOG("%s", gTold);
    __atomic_store_n(&gTesting, 0u, __ATOMIC_RELEASE);
    (void)thread_terminate(current_thread());
}

int testSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted, nobody = 0;
    int changed;
    const int error = baldur_switch::number(oid, request, gTesting, 2, 60, &wanted, &changed);
    if (error || !changed) return error;
    if (!__atomic_compare_exchange_n(&gTesting, &nobody, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return EBUSY;
    gSeconds = wanted;
    thread_t thread = nullptr;
    if (kernel_thread_start(test, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&gTesting, 0u, __ATOMIC_RELEASE);
        return ENOMEM;
    }
    thread_deallocate(thread);
    return 0;
}
int toldSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request) {return SYSCTL_OUT(request, gTold, strnlen(gTold, sizeof gTold - 1) + 1);}

}  // namespace

namespace baldur_wake {

const char *open()
{
    if (gOpened) return gMissing;
    gOpened = true;
    gMissing = findAll();
    LOG("channels: key %d, clock %d, alarm %d; %s", gRegisters.channels[KeyBlock], gRegisters.channels[ClockBlock], gRegisters.channels[AlarmBlock],
        gMissing ? gMissing : "usable");
    if (gLine) LOG("controller version %#x, line %u is %#x, route %#x", gRegisters.pdc(kPdcVersion), kPin, gRegisters.pdc(kPdcPin), gRegisters.route(kRouteWord));
    return gMissing;
}
const char *arm(uint32_t seconds, bool key) {return gLine ? gLine->arm(seconds, key) : gMissing;}
bool next(uint32_t seconds) {return gLine && gLine->next(seconds);}
uint32_t came() {return gLine ? gLine->came() : uint32_t(Nothing);}
bool disarm() {return !gLine || gLine->disarm();}

// Which core an interrupt goes to is in the distributor. Another core than the one that looks would be woken, find nothing for it and never rest again.
void deliver(const BaldurPlatformWindow &gic, bool on)
{
    if (on) {
        uint64_t me;
        __asm__ volatile("mrs %0, mpidr_el1" : "=r"(me));
        gRouterBefore = gic.rd(kRouter);
        gic.wr(kRouter, uint32_t(me) & 0xffffff);
        gic.wr(0x100 + kWord, kBit);
        return;
    }
    gic.wr(0x180 + kWord, kBit);
    for (unsigned n = 0; n < 10000 && gic.rd(0) >> 31; ++n) __asm__ volatile("isb");
    gic.wr(kRouter, gRouterBefore);
}
bool up(const BaldurPlatformWindow &gic) {return gic.rd(0x200 + kWord) & kBit;}

void publish()
{
    baldur_switch::publish(gOid, "baldur_wake_line", testSysctl, "Test: the power chips' clock rings in that many seconds, 2 to 60; debug.baldur_wake_told says how it went",
                           baldur_switch::Who::Screen);
    baldur_switch::publishText(gToldOid, "baldur_wake_told", toldSysctl, "how the last test of the wake line went");
}

}  // namespace baldur_wake
