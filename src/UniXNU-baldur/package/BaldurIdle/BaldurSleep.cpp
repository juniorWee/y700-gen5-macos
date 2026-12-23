// SPDX-License-Identifier: BSD-2-Clause-Patent
// Preparation of a real system sleep (Apple menu, idle timer), in the manner of Linux's s2idle: macOS stops everything, seven cores go off
// (PSCI CPU_OFF), the boot core waits with interrupts masked and looks for the power key five times a second. Switched off by default;
// nothing of it has run on the tablet. docs/baldur-idle.md says what is still missing before it saves what Android's sleep saves.
//
//   baldur-sleep=0  nothing (macOS stays forbidden to sleep, the device tree's sleep-disabled)
//               =1  only says whether everything a sleep needs is there
//               =2  sleep allowed (patch 0116-baldur-system-sleep), the boot core waits in WFI
//               =3  the same, and it waits in retention
//   baldur-sleep-max=<s>   wakes by itself after that time (120; 0: only by the power key)
//   baldur-sleep-test=<s>  sends the tablet to sleep once, so long after this driver started
//
// ArmCpu (drivers/ArmCpu, platform-sleep=1, on in every image) does the work; this gives it the wake source and pings the hypervisor's
// watchdog, which would restart the tablet after 30 s.
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurIdle.h"
#include "BaldurPlatform.h"
#include "IdlePolicy.h"

// drivers/ArmCpu/ArmCpuSleep.h's layouts; a board does not build against the driver's headers.
struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t intid);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
struct armcpu_sleep_stats {
    uint32_t phase, entries, spurious, last_intid, last_reason, cpu_off_failures;
    uint64_t asleep_ticks;
    uint32_t masked, ticks, unarmed;
};
static_assert(sizeof(armcpu_sleep_board) == 56 && sizeof(armcpu_sleep_stats) == 48, "differs from ArmCpuSleep.h");

extern "C" {
int armcpu_sleep_register(const struct armcpu_sleep_board *);
int armcpu_sleep_psci_control(int set, uint32_t value);
extern volatile struct armcpu_sleep_stats armcpu_sleep_stats;
extern volatile uint32_t armcpu_sleep_deep[8];
int armcpu_sleep_poll(uint32_t per_period, int retention);                                  // 0002-armcpu-sleep-board-poll.patch; else -99
void armcpu_sleep_wake(void);
void boot_reset_watchdog_ping(void);                                                        // package/BootReset.c
void iceland_gpu_sleep(bool entering);                                                      // package/adreno840
}

#define LOG(format, ...) IOLog("BALDUR Sleep: " format "\n", ##__VA_ARGS__)

namespace {

constexpr uint32_t kPerSecond = 5, kPatience = 3 * kPerSecond, kPingEvery = 5 * kPerSecond;
constexpr IOOptionBits kWakeEventSource = 1;    // kIOPMWakeEventSource, IOPMPrivate.h

BaldurPlatformWindow gPon, gCounters;
bool gKey;
uint32_t gLevel, gMax = 120, gTest;
baldur_idle::SleepKey gSleepKey;
uint32_t gTicks, gUnread;
volatile uint32_t gWoke;                        // 1 the power key, 2 the time limit

// The power-on block through the arbiter's observer channel, as package/BaldurPlatform/BaldurButtons.cpp finds and reads it. That driver may
// have been stopped between its command and its answer; it reads the same register, so what it finds is still right.
bool readPon(uint8_t reg, uint8_t *value)
{
    gPon.wr(0x00, 1u << 27 | uint32_t(reg) << 4);
    for (unsigned n = 0; n < 1000; ++n) {
        const uint32_t status = gPon.rd(0x08);
        if (status & 1) {
            if (status & 0x7e) return false;
            *value = uint8_t(gPon.rd(0x18));
            return true;
        }
        IODelay(1);
    }
    return false;
}

void findKey()
{
    BaldurPlatformWindow core, map, owners;
    int channel = -1;
    uint32_t owner = 0;
    if (core.open(0x0c400000, 0x3000) && map.open(0x0c403000, 0x8000) && owners.open(0x0c42a000, 0x8000) && core.rd(0) >> 28 == 8)
        for (uint32_t n = 0, count = core.rd(4) & 0x1fff; n < count && n < 0x2000; ++n) {
            if ((map.rd(4 * n) & 0x1fff) != 0x013) continue;
            const uint32_t who = owners.rd(4 * n) & 7;
            if (channel >= 0 && (who || !owner)) continue;
            channel = int(n), owner = who;
        }
    core.close(), map.close(), owners.close();
    uint8_t type = 0, subtype = 0;
    gKey = channel >= 0 && gPon.open(0x0c4c0000 + 0x20 * uint64_t(channel), 0x20) && readPon(0x04, &type) && readPon(0x05, &subtype) &&
           type == 0x01 && subtype == 0x09;
}

// ---- on the boot core, interrupts masked, every other core off ----

void prepare()
{
    gSleepKey.begin();
    gTicks = gUnread = 0;
    gWoke = 0;
}

void tick()
{
    if (++gTicks % kPingEvery == 0) boot_reset_watchdog_ping();
    uint8_t levels = 0;
    if (gKey && !readPon(0x10, &levels)) ++gUnread;
    else if (gKey && gSleepKey.look(levels & 0x80, kPatience)) gWoke = 1;
    // A key that cannot be read must not leave the tablet asleep for ever.
    const uint32_t limit = gMax ? gMax : gUnread > 10 * kPerSecond ? 1 : 0;
    if (!gWoke && limit && gTicks >= limit * kPerSecond) gWoke = 2;
    if (gWoke) armcpu_sleep_wake();
}

const armcpu_sleep_board kBoard = {prepare, nullptr, nullptr, nullptr, 0, tick, 1};

// ---- around it ----

// How often the always-on block, CX and the memory have slept (ram@c3f0000, read only): whether a sleep reached the chip or only the cores.
void counters(const char *when)
{
    if (!gCounters.va) return;
    uint32_t v[3][2];
    for (unsigned n = 0; n < 3; ++n) v[n][0] = gCounters.rd(0x48 + 32 * n), v[n][1] = gCounters.rd(0x4c + 32 * n);
    LOG("%s: slept so far %.4s %u, %.4s %u, %.4s %u", when, reinterpret_cast<const char *>(&v[0][0]), v[0][1],
        reinterpret_cast<const char *>(&v[1][0]), v[1][1], reinterpret_cast<const char *>(&v[2][0]), v[2][1]);
}

IOReturn changed(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    switch (message) {
    case kIOMessageSystemWillSleep:
        LOG("macOS goes to sleep; power key %s, limit %u s", gKey ? "watched" : "NOT readable", gMax);
        counters("before");
        iceland_gpu_sleep(true);
        break;
    case kIOMessageSystemWillNotSleep:
        LOG("macOS stays awake after all");
        iceland_gpu_sleep(false);
        break;
    case kIOMessageSystemWillPowerOn:
        if (root && gWoke) root->claimSystemWakeEvent(root, kWakeEventSource, gWoke == 1 ? "baldur.power" : "baldur.limit");
        break;
    case kIOMessageSystemHasPoweredOn: {
        iceland_gpu_sleep(false);
        const volatile struct armcpu_sleep_stats &s = armcpu_sleep_stats;
        LOG("awake by %s after %llu ms: sleeps %u, looks %u (%u unread), phase %u, reason %u, cores that did not go off %u, retained %u, refused %u",
            gWoke == 1 ? "the power key" : gWoke ? "the time limit" : "something else", s.asleep_ticks / 19200, s.entries, s.ticks, gUnread, s.phase,
            s.last_reason, s.cpu_off_failures, armcpu_sleep_deep[3], armcpu_sleep_deep[4]);
        counters("after");
        if (gWoke == 1) baldur_platform_screen_on();
        if (root && gWoke) root->requestUserActive(root, "baldur");
        break;
    }
    default: break;
    }
    return kIOReturnSuccess;
}

void sleepThread(void *, wait_result_t)
{
    int answer = armcpu_sleep_register(&kBoard);
    if (!answer) answer = armcpu_sleep_poll(kPerSecond, gLevel >= 3);
    if (!answer && gLevel >= 3) answer = armcpu_sleep_psci_control(1, baldur_idle::kSmallUs.power);
    IONotifier *notifier = answer ? nullptr : registerSleepWakeInterest(changed, nullptr, nullptr);
    LOG("level %u: ArmCpu %d, notifications %s, limit %u s%s", gLevel, answer, notifier ? "on" : "OFF", gMax, gTest ? ", a test sleep follows" : "");
    if (!answer && notifier && gTest) {
        IOSleep(gTest * 1000);
        LOG("test: to sleep now");
        if (IOPMrootDomain *root = IOService::getPMRootDomain()) (void)root->receivePowerNotification(kIOPMSleepNow);
    }
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_sleep_start(void)
{
    if (!PE_parse_boot_argn("baldur-sleep", &gLevel, sizeof gLevel) || !gLevel) return;
    (void)PE_parse_boot_argn("baldur-sleep-max", &gMax, sizeof gMax);
    (void)PE_parse_boot_argn("baldur-sleep-test", &gTest, sizeof gTest);
    findKey();
    (void)gCounters.open(0x0c3f0000, 0x400);
    const bool able = armcpu_sleep_poll(1, 0) != -99;
    LOG("power key %s; ArmCpu's sleep %s, its sleep for a polled key %s", gKey ? "readable" : "NOT readable",
        armcpu_sleep_psci_control(0, 0) >= 0 ? "on" : "OFF (platform-sleep=1?)", able ? "there" : "MISSING (0002-armcpu-sleep-board-poll)");
    counters("now");
    if (gLevel < 2) return;
    if (!able) return;
    if (!gKey && (!gMax || gMax > 60)) gMax = 60;
    thread_t thread = nullptr;
    if (kernel_thread_start(sleepThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
