// SPDX-License-Identifier: BSD-2-Clause-Patent
// A real system sleep in the manner of Linux's s2idle: every core but the boot core stands still in its own kernel thread, interrupts masked,
// in WFI or in the retention state that baldur-cpuidle already uses; the boot core looks for the power key twenty times a second and pings
// the hypervisor's watchdog. No core is switched off, no cluster state is asked for, no supply vote is touched: nothing has to be restored
// but the clock. Off by default. docs/baldur-idle.md has the tests.
//
//   baldur-sleep=0  nothing (macOS stays forbidden to sleep, the device tree's sleep-disabled)
//               =1  the board alone: macOS is not told, its drivers do not stop, all cores stand still. Only with -test or -dark below
//               =2  macOS may sleep; its cores wait in WFI
//               =3  the same, and they wait in retention
//   baldur-sleep-max=<s>    wakes by itself after that time (0: only by the power key). Without it: 30 with -test, 45 with baldur-sensors=2
//                           (that DSP crashes when nobody serves it for about a minute, docs/baldur-sensors.md), else 120
//   baldur-sleep-test=<s>   sleeps by itself so long after this driver's start (at level 1 first in WFI, from the second time in retention)
//   baldur-sleep-count=<n>  so many times (1), -gap=<s> apart (60)
//   baldur-sleep-dark=<s>   daily use: sleeps once the panel has been dark for so long (the power key, or nobody there); 0: never
//
// The kernel's half is patches/xnu-12377/0130-baldur-s2idle.patch. A core that does not follow within a second ends the sleep before it
// begins. If the waiting itself hangs, nobody pings the watchdog: the tablet restarts into Android after 30 s.
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurIdle.h"
#include "BaldurPlatform.h"
#include "IdlePolicy.h"

// osfmk/arm64/cpu.c's, from the patch.
struct baldur_sleep_board {
    uint32_t size, look_ms;
    void (*before)(void);
    void (*lines)(bool off);
    void (*wait)(int cpu);
    int (*look)(bool first);
    void (*awake)(int why);
};
struct baldur_sleep_told {
    uint32_t size;
    int32_t why;
    uint32_t missing, looks, early, taken, line, stray, park_us, stop_us, back_us, runs;
    uint64_t slept;
};
static_assert(sizeof(baldur_sleep_board) == 48 && sizeof(baldur_sleep_told) == 56, "differs from osfmk/arm64/cpu.c");

extern "C" {
int baldur_sleep_arm(const struct baldur_sleep_board *board, uint32_t may);                 // 0130-baldur-s2idle.patch; else -99
int baldur_sleep_run(void (*quiesce)(void), void (*active)(void));
void baldur_sleep_last(struct baldur_sleep_told *out, uint32_t size);
void baldur_sleep_force(bool on);
void clock_wakeup_calendar(void);
void boot_reset_watchdog_ping(void);                                                        // package/BootReset.c
void iceland_gpu_sleep(bool entering);                                                      // package/adreno840
void boot_log_flush_now(void) __attribute__((weak_import));                                 // package/BootLog.c: the log so far, to flash
void baldur_screen_idle(bool dark) __attribute__((weak_import));                            // package/BaldurPlatform
extern volatile int32_t native_audio_stats[16] __attribute__((weak_import));                // package/BaldurAudio: [4] periods sent
_Bool baldur_dp_live(void);
_Bool baldur_usb_sleeps(void);                                                              // package/BaldurUsb: takes its host down for a sleep
}

#define LOG(format, ...) IOLog("BALDUR Sleep: " format "\n", ##__VA_ARGS__)

namespace {

constexpr uint32_t kLookMs = 50, kPatience = 3000 / kLookMs, kPingSeconds = 5, kUnserved = 45;
constexpr uint64_t kDistributor = 0x17000000;           // hwinfo/live.dts, interrupt-controller@17000000
enum Why : int { kStillAsleep = 0, kByKey = 1, kByLimit = 2 };

BaldurPlatformWindow gPon, gCounters, gGic;
bool gKey, gRetain, gNoticed;
volatile int gBoot = -1;                                // the core that looks
bool gShaded;                                           // this file turned the panel off, so it turns it on again
uint32_t gLevel, gMax = 120, gTest, gCount = 1, gGap = 60, gDark, gLines;
uint64_t gHz, gBegan, gPinged;
baldur_idle::SleepKey gSleepKey;
uint32_t gUnread;
volatile uint32_t gRefused;                             // PSCI answers that were not 0: WFI instead
uint32_t gOff[baldur_idle::kLineWords];                 // the interrupt lines this file has switched off
volatile uint32_t gWoken, gSlept;                       // sleeps of macOS that are over, and those in which the cores really stood still
uint32_t gRunsBefore;                                   // the kernel's count of runs when macOS went to sleep
int gTell;                                              // the test waits on its address

// The kernel's clock is set back after a sleep and may not be read while everything stands still: only the counter.
inline uint64_t counter()
{
    uint64_t now;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(now)::"memory");
    return now;
}

bool answered(uint32_t *status)
{
    for (const uint64_t begin = counter(); counter() - begin < gHz / 1000;)
        if ((*status = gPon.rd(0x08)) & 1) return true;
    return false;
}

// The power-on block through the arbiter's observer channel, as package/BaldurPlatform/BaldurButtons.cpp finds and reads it. That driver may
// have been stopped between its command and its answer; it reads the same register, so what it finds is still right.
bool readPon(uint8_t reg, uint8_t *value)
{
    uint32_t status = 0;
    gPon.wr(0x00, 1u << 27 | uint32_t(reg) << 4);
    if (!answered(&status) || status & 0x7e) return false;
    *value = uint8_t(gPon.rd(0x18));
    return true;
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

// ---- what the kernel asks of the board ----

void flush()
{
    if (&boot_log_flush_now) boot_log_flush_now();
}

void before()               // a thread; the last chance to say something
{
    LOG("all cores stop now, waiting in %s; power key %s, limit %u s", gRetain ? "retention" : "WFI", gKey ? "watched" : "NOT readable", gMax);
    flush();
}

// Every device's interrupt line at the distributor, and later exactly those again. The kernel's own interrupts are not among them.
void lines(bool off)
{
    for (uint32_t word = 1; word < gLines; ++word) {
        if (off) {
            const uint32_t on = baldur_idle::deviceLines(word, gGic.rd(0x100 + 4 * word));      // GICD_ISENABLER
            gOff[word] |= on;
            if (on) gGic.wr(0x180 + 4 * word, on);                                              // GICD_ICENABLER
        } else {
            if (gOff[word]) gGic.wr(0x100 + 4 * word, gOff[word]);
            gOff[word] = 0;
        }
    }
    for (unsigned n = 0; n < 10000 && gGic.rd(0) >> 31; ++n) __asm__ volatile("isb");            // GICD_CTLR.RWP: it has arrived
}

// One core, interrupts masked: returns with one pending. Retention comes back like a function, the core's state is whole.
// The boot core only ever takes WFI: with all eight in a PSCI suspend the hypervisor may hold the whole machine for suspended, its own watchdog
// included. A precaution, not a finding: what stopped test 54 was a panic in the kernel's half, before any core stood still.
void wait(int cpu)
{
    __asm__ volatile("dsb sy" ::: "memory");
    if (gRetain && cpu != gBoot) {
        register uint64_t x0 __asm__("x0") = 0xc4000001;                                        // PSCI CPU_SUSPEND
        register uint64_t x1 __asm__("x1") = baldur_idle::kSmallUs.power;
        register uint64_t x2 __asm__("x2") = 0;
        register uint64_t x3 __asm__("x3") = 0;
        __asm__ volatile("smc #0\n\tisb" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)::"x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                         "x13", "x14", "x15", "x16", "x17", "cc", "memory");
        if (!int32_t(x0)) return;
        (void)__atomic_add_fetch(&gRefused, 1, __ATOMIC_RELAXED);
    }
    __asm__ volatile("wfi\n\tisb" ::: "memory");
}

int look(bool first)
{
    const uint64_t now = counter();
    if (first) {
        gBoot = cpu_number();
        gBegan = now;
        gSleepKey.begin();
        gUnread = 0;
    }
    if (first || now - gPinged >= kPingSeconds * gHz) {
        boot_reset_watchdog_ping();
        gPinged = now;
    }
    uint8_t levels = 0;
    if (gKey && !readPon(0x10, &levels)) ++gUnread;
    else if (gKey && gSleepKey.look(levels & 0x80, kPatience)) return kByKey;
    const uint32_t limit = baldur_idle::sleepLimit(gMax, gKey, gUnread, 10000 / kLookMs);
    return limit && now - gBegan >= limit * gHz ? kByLimit : kStillAsleep;
}

void awake(int) { boot_reset_watchdog_ping(); }         // the thread that pings has up to 10 s of its own waiting left

const baldur_sleep_board kBoard = {sizeof kBoard, kLookMs, before, lines, wait, look, awake};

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

int report()
{
    baldur_sleep_told t = {};
    baldur_sleep_last(&t, sizeof t);
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(t.slept, &ns);
    static const char *const kNot[] = {"the kernel has no board or a core no thread", "a core stayed busy", "a core did not answer"};
    if (t.why < 0)
        LOG("sleep %u did NOT happen: %s (cores %#x; %u us, %u us)", t.runs, kNot[t.why >= -3 ? -t.why - 1 : 0], t.missing, t.park_us, t.stop_us);
    else
        LOG("sleep %u over after %llu ms by %s: %u looks (%u unread), %u early (%u strays, last line %u), other cores %u strays, %u refusals; "
            "stopped in %u + %u us, back in %u us%s", t.runs, ns / 1000000, t.why == kByKey ? "the power key" : "the time limit", t.looks, gUnread,
            t.early, t.taken, t.line, t.stray, gRefused, t.park_us, t.stop_us, t.back_us, t.missing ? ", NOT all of them" : "");
    if (t.why >= 0 && t.missing) LOG("cores %#x did not come back", t.missing);
    return t.why;
}

// Level 1: nobody but the board knows. The calendar is told, sockets and programs see a tablet that was slow for a while.
int alone(bool retain)
{
    gRetain = retain;
    counters("before");
    const int why = baldur_sleep_run(nullptr, nullptr);
    clock_wakeup_calendar();
    (void)report();
    counters("after");
    if (why == kByKey) baldur_platform_screen_on();
    flush();
    return why;
}

void shade(bool dark)
{
    if (!&baldur_screen_idle) return;
    if (dark && !gShaded && baldur_screen_lit()) gShaded = true, baldur_screen_idle(true);
    else if (!dark && gShaded) gShaded = false, baldur_screen_idle(false);
}

uint32_t runs()
{
    baldur_sleep_told t = {};
    baldur_sleep_last(&t, sizeof t);
    return t.runs;
}

// Levels 2 and 3: macOS's own sleep. On the power management's thread. "Has powered on" also comes when macOS changed its mind on the way,
// before any core stopped: that is no sleep, and must not look like one in the log.
IOReturn changed(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    switch (message) {
    case kIOMessageSystemWillSleep:
        LOG("macOS goes to sleep");
        shade(true);
        counters("before");
        iceland_gpu_sleep(true);
        gNoticed = true;
        gRunsBefore = runs();
        flush();
        break;
    case kIOMessageSystemWillNotSleep:
        LOG("macOS stays awake after all");
        gNoticed = false;
        iceland_gpu_sleep(false);
        shade(false);
        break;
    case kIOMessageSystemHasPoweredOn:
        if (!gNoticed) break;
        gNoticed = false;
        iceland_gpu_sleep(false);
        shade(false);
        if (runs() == gRunsBefore) {
            LOG("macOS woke up again on its way: the cores were never stopped");
        } else {
            LOG("macOS is awake again");
            const int why = report();
            if (why == kByKey) baldur_platform_screen_on();
            if (why >= 0) (void)__atomic_add_fetch(&gSlept, 1, __ATOMIC_ACQ_REL);
        }
        counters("after");
        (void)__atomic_add_fetch(&gWoken, 1, __ATOMIC_ACQ_REL);
        thread_wakeup(&gTell);
        flush();
        break;
    default: break;
    }
    return kIOReturnSuccess;
}

// Asks macOS to sleep and waits until that is over. FORCED: also if pmset forbids it, for a test. False: it did not sleep.
bool askMacOS(bool forced)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const uint32_t seen = gWoken, slept = gSlept;
    if (!root) return false;
    baldur_sleep_force(forced);
    (void)root->receivePowerNotification(kIOPMSleepNow);
    // Its applications have 30 s to agree, the drivers as long; time asleep does not count here.
    for (unsigned n = 0; n < 240 && gWoken == seen; ++n) {
        assert_wait_timeout(&gTell, THREAD_UNINT, 500, NSEC_PER_MSEC);
        if (gWoken != seen) (void)clear_wait(current_thread(), THREAD_AWAKENED);
        thread_block(THREAD_CONTINUE_NULL);
    }
    baldur_sleep_force(false);
    if (gWoken != seen) return gSlept != slept;
    LOG("macOS did not sleep within 2 min: assertions cpu %u, display %u; pmset -g assertions says who",
        root->getPMAssertionLevel(kIOPMDriverAssertionCPUBit), root->getPMAssertionLevel(kIOPMDriverAssertionPreventDisplaySleepBit));
    flush();
    return false;
}

bool soundRuns()
{
    if (!&native_audio_stats) return false;
    const int32_t sent = native_audio_stats[4];
    IOSleep(300);                                       // a period is 10 ms
    return native_audio_stats[4] != sent;
}

void test()
{
    IOSleep(gTest * 1000);
    unsigned done = 0;
    for (uint32_t n = 0; n < gCount; ++n) {
        if (n) IOSleep(gGap * 1000);
        LOG("test %u of %u", n + 1, gCount);
        if (gLevel >= 2) {
            done += askMacOS(true);
            continue;
        }
        shade(true);
        IOSleep(3000);                                  // the GPU's vote and the clocks follow the panel
        done += alone(n > 0) >= 0;
        shade(false);
    }
    LOG("test over: slept %u of %u times", done, gCount);
    flush();
}

void daily()
{
    unsigned dark = 0;
    bool told = false;
    for (;;) {
        IOSleep(1000);
        dark = baldur_screen_lit() || baldur_dp_live() ? 0 : dark + 1;
        if (dark < gDark) continue;
        dark = 0;
        if (soundRuns()) {
            if (!told) LOG("dark, but sound plays: no sleep");
            told = true;
            continue;
        }
        told = false;
        if (gLevel == 1) (void)alone(true);
        else (void)askMacOS(false);
    }
}

void sleepThread(void *, wait_result_t)
{
    const int answer = baldur_sleep_arm(&kBoard, gLevel >= 2);
    IONotifier *notifier = answer || gLevel < 2 ? nullptr : registerSleepWakeInterest(changed, nullptr, nullptr);
    LOG("level %u: kernel %d (0 is good), %s; limit %u s, %u tests, after %u s of dark (0: never)", gLevel, answer,
        gLevel < 2 ? "macOS is not told" : notifier ? "macOS may sleep" : "no notifications", gMax, gTest ? gCount : 0, gDark);
    if (!answer && gTest) test();
    if (!answer && gDark) daily();
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_sleep_start(void)
{
    if (!PE_parse_boot_argn("baldur-sleep", &gLevel, sizeof gLevel) || !gLevel) return;
    uint32_t usb = 0, sensors = 0;
    (void)PE_parse_boot_argn("baldur-sensors", &sensors, sizeof sensors);
    if (sensors >= 2) gMax = kUnserved;
    if (PE_parse_boot_argn("baldur-sleep-test", &gTest, sizeof gTest) && gTest) gMax = 30;      // nobody is there to press the key
    (void)PE_parse_boot_argn("baldur-sleep-max", &gMax, sizeof gMax);
    (void)PE_parse_boot_argn("baldur-sleep-count", &gCount, sizeof gCount);
    (void)PE_parse_boot_argn("baldur-sleep-gap", &gGap, sizeof gGap);
    (void)PE_parse_boot_argn("baldur-sleep-dark", &gDark, sizeof gDark);
    (void)PE_parse_boot_argn("baldur-usb", &usb, sizeof usb);
    if (gTest && !gMax) gMax = 30;
    if (sensors >= 2 && (!gMax || gMax > kUnserved))
        LOG("limit %u s with baldur-sensors=%u: the audio DSP may crash when nobody serves it for that long", gMax, sensors);
    if (gTest > 3600) gTest = 3600;
    if (gGap > 3600) gGap = 3600;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(gHz));
    findKey();
    (void)gCounters.open(0x0c3f0000, 0x400);
    gRetain = gLevel >= 3;
    if (gGic.open(kDistributor, 0x10000)) gLines = baldur_idle::lineWords(gGic.rd(0x4));         // GICD_TYPER
    LOG("level %u: power key %s, %u interrupt lines", gLevel, gKey ? "readable" : "NOT readable", gLines * 32);
    counters("now");
    if (!gLines || !gHz) return;
    if (gLevel >= 2 && usb >= 2 && !baldur_usb_sleeps()) {
        // Apple's xHCI driver saves and restores the controller around a sleep, which this controller cannot: it would come back dead.
        LOG("the USB host does not stand a sleep of macOS yet: level 1 instead (baldur-usb=0 for level %u)", gLevel);
        gLevel = 1;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(sleepThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
