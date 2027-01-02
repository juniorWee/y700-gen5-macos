// SPDX-License-Identifier: BSD-2-Clause-Patent
// What an idle core does until its next interrupt, and the GPU's memory vote while the panel is dark. docs/baldur-idle.md.
//
// Under Gunyah a WFI only stops the core's clock: the hypervisor waits in the same way on the core itself. The firmware takes a core to its
// retention state (Android's "ret"/"C4") only when the core asks for it with PSCI CPU_SUSPEND. Retention keeps every register, the caches
// stay coherent and CPU_SUSPEND returns like a function: no reset vector, nothing to save, the virtual timer and the interrupt controller
// go on as in a WFI. This SM8850 has no deeper state for one core. The next one is for a whole cluster (CL5), and the one after that
// for everything (SS3), and those two reset this very tablet now and then when Linux used them at run time (joonhoekim, patches
// 0106 and 0118), without saving anything it could measure.
//
//   baldur-cpuidle=0  nothing: cpu_idle()'s own WFI, this file never runs
//                 =1  the WFI, timed: how long cores idle, how often they wake, what a level 2 would have done
//                 =2  retention when the timer and the last idles promise that it pays; not while a finger is on the glass
//                 =3  retention also when only the timer promises it, after a first stretch in WFI; there is no deeper core state
//                 =4  as 3, and CL5 on a dark panel. Needs baldur-cpuidle-cluster=1 as well. DANGEROUS, see above
//   baldur-cpuidle-lit=<us> longest wake-up on a lit panel (500), -touch=<ms> after a touch only WFI (1000; 0: no matter)
//   baldur-cpuidle-ab=<s>   every so many seconds the other way round: level 1 and the wanted level in turns, with the battery's power
//   baldur-gpuidle=1        panel dark: the GPU at its lowest clock and without a memory vote (IcelandGpuPower.cpp, iceland_gpu_sleep)
// sysctl debug.baldur_cpuidle: the level, also to change it while running, up to the boot argument's or 3; debug.baldur_gpuidle: 0 or 1.
//
// Needs patches 0115-baldur-cpuidle-hook. Prior art read for the numbers and the traps: MiaM1ku's and K1ym's PSCI idle for the same chip
// (UPSTREAM); this is written anew.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>

#include "BaldurIdle.h"
#include "BaldurDepth.h"
#include "BaldurWakeLine.h"
#include "BaldurWakers.h"
#include "IdlePolicy.h"
#include "Overslept.h"
#include "Woke.h"
#include "../BaldurPlatform/BaldurSwitch.h"

using namespace baldur_idle;

extern "C" uint64_t baldur_idle_latency(void);                    // patch 0141; else BaldurIdleDefaults.c
extern "C" void baldur_set_idle_latency(uint64_t ticks);
extern "C" {
extern void (*baldur_cpu_idle_wait)(int cpu);                                   // patch 0115, osfmk/arm64/cpu.c; else BaldurIdleDefaults.c
bool baldur_screen_lit(void);                                                   // package/BaldurPlatform; one load
bool baldur_dp_live(void);                                                      // package/BaldurDp, once it has it: an external display is on
void baldur_cpu_touched(void) __attribute__((weak_import));                     // package/BaldurPower
void iceland_gpu_sleep(bool entering);                                          // package/adreno840
int32_t baldur_battery_draw(void) __attribute__((weak_import));                 // package/BaldurPlatform: mW, 0 unknown
int armcpu_timer_line(uint64_t affinity, uint32_t out[3]) __attribute__((weak_import));     // patches/unixnu/0009
}

#define LOG(format, ...) IOLog("BALDUR Idle: " format "\n", ##__VA_ARGS__)

namespace {

constexpr unsigned kCores = 8, kLengths = 7;
constexpr uint32_t kLengthUs[kLengths - 1] = {50, 200, 600, 2000, 9000, 50000};
enum Kind { kWfi, kRet, kCluster, kKinds };

enum : uint32_t {
    kPsciVersion = 0x84000000, kPsciFeatures = 0x8400000a, kPsciSuspendMode = 0x8400000f,
    kPsciSuspend = 0xc4000001, kPsciSystemSuspend = 0xc400000e, kPsciStatResidency = 0xc4000010, kPsciStatCount = 0xc4000011
};
enum : int32_t { kNotSupported = -1, kInvalid = -2, kDenied = -3 };

// Written by its own core only, with interrupts masked; the reporting thread reads it while it changes, which costs a report a little truth.
struct alignas(128) Core {
    Learned learned;
    uint32_t bit, all;              // in its cluster
    bool known, large, off, deeper;
    int32_t refusal;
    uint64_t count[kKinds], ticks[kKinds];
    uint64_t lengths[kLengths], lengthTicks[kLengths];
    uint64_t shorts;                // retention that ended before it paid
    uint64_t promoted, denied, refused, quick;
    uint64_t would, wouldShort;     // level 1: what level 2 would have done
    uint64_t late[2], lateTicks[2], lateMost[2];   // woken by the timer: how long after its time; [0] from WFI, [1] from retention
    volatile uint64_t timer;        // while it waits
    volatile uint64_t since;        // when the present idle began, 0 between two
    uint64_t overslept, oversleptSince;                         // the last wait that went on past its timer: how long, and which
    uint32_t oversleptKind, oversleptLine;
    volatile uint32_t oversleeps;
};

struct Times {
    State small, large, cluster;
    uint64_t lengths[kLengths - 1], touchHold, touchLimit, litLimit, quick;
};

Core *gCores;
Times gTimes;
uint64_t gHz;
uint32_t gBoot, gTop, gAb;
volatile uint32_t gGpu;
bool gOsi, gMayOsi;
volatile uint32_t gLevel, gHolds, gWaiting[2];
volatile uint64_t gTouched;
volatile bool gPanelTold;           // baldur_idle_panel is called, the panel need not be looked at
int gWake;                          // the thread sleeps on its address
volatile uint32_t gEvents;          // counts what it should look at, so that nothing is lost while it is on its way to sleep

void wake()
{
    (void)__atomic_add_fetch(&gEvents, 1, __ATOMIC_ACQ_REL);
    thread_wakeup(&gWake);
}

inline uint64_t counter()
{
    uint64_t now;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(now)::"memory");
    return now;
}

// This core's next timer as the hardware has it: XNU's clock is scaled to 24 MHz here, the counter is not.
inline uint64_t nextTimer()
{
    uint64_t control, at;
    __asm__ volatile("mrs %0, cntv_ctl_el0\n\tmrs %1, cntv_cval_el0" : "=r"(control), "=r"(at));
    return (control & 3) == 1 ? at : kNever;
}

inline void setTimer(uint64_t at) { __asm__ volatile("msr cntv_cval_el0, %0\n\tisb" ::"r"(at) : "memory"); }

inline bool interruptPending()
{
    uint64_t pending;
    __asm__ volatile("mrs %0, isr_el1" : "=r"(pending));
    return pending & 0x1c0;
}

// Which interrupt line ended each wait (sysctl debug.baldur_woke, tools/live/rest.sh of the notes; BaldurPowerLab.cpp). Counted once somebody has asked.
uint32_t gWoke[kLines];
bool gCountWakes;
uint64_t gCountedFrom;
inline void countWake()
{
    if (!__atomic_load_n(&gCountWakes, __ATOMIC_RELAXED)) return;
    uint64_t line;
    __asm__ volatile("mrs %0, S3_0_C12_C12_2" : "=r"(line));                    // ICC_HPPIR1_EL1: what is pending; interrupts are masked here
    if ((line &= 0xffffff) < kLines) (void)__atomic_add_fetch(&gWoke[line], 1, __ATOMIC_RELAXED);
}

inline void waitForInterrupt() { __asm__ volatile("dsb sy\n\twfi\n\tisb" ::: "memory"); }

int64_t smc(uint32_t function, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0)
{
    register uint64_t x0 __asm__("x0") = function;
    register uint64_t x1 __asm__("x1") = a;
    register uint64_t x2 __asm__("x2") = b;
    register uint64_t x3 __asm__("x3") = c;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)::"x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
                     "x15", "x16", "x17", "cc", "memory");
    return int64_t(x0);
}
inline int32_t suspend(uint32_t power)
{
    __asm__ volatile("dsb sy" ::: "memory");
    const int32_t answer = int32_t(smc(kPsciSuspend, power));      // no entry point: retention comes back here
    __asm__ volatile("isb" ::: "memory");
    return answer;
}

void meet(Core &core)
{
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    core.large = (mpidr >> 16) & 0xff;                              // 0x10000 and 0x10100 are the two big cores
    core.bit = 1u << ((mpidr >> 8) & 7);
    core.all = core.large ? 0x03 : 0x3f;
    core.known = true;
}

// Retention, or the cluster's state when this is the last core of a cluster to go. Returns what it was.
Kind retain(Core &core, unsigned cpu, uint64_t timer, bool lit)
{
    const State &own = core.large ? gTimes.large : gTimes.small;
    volatile uint32_t &waiting = gWaiting[core.large];
    Kind kind = kRet;
    int32_t answer = kDenied;
    if (gOsi) {
        const uint32_t now = __atomic_or_fetch(&waiting, core.bit, __ATOMIC_SEQ_CST);
        if (!lit && gLevel >= 4 && !core.deeper && (now & core.all) == core.all) {
            uint64_t earliest = timer;
            for (unsigned n = core.large ? 6 : 0; n < (core.large ? 8 : 6); ++n)
                if (const uint64_t other = __atomic_load_n(&gCores[n].timer, __ATOMIC_RELAXED); n != cpu && other < earliest) earliest = other;
            if (wholeCluster(now, core.all, earliest, counter(), gTimes.cluster)) {
                answer = suspend(kClusterUs.power);
                if (!answer) kind = kCluster;
                else if (answer == kDenied) ++core.denied;          // another core of the cluster is on its way up
                else core.deeper = true, core.refusal = answer;     // never again
            }
        }
    }
    if (kind != kCluster) answer = suspend(own.power);
    if (gOsi) (void)__atomic_and_fetch(&waiting, ~core.bit, __ATOMIC_SEQ_CST);
    if (!answer) return kind;
    ++core.refused;
    core.refusal = answer;
    // The state's number is fixed, so the firmware would refuse it again. A DENIED may be different next time.
    if (answer == kInvalid || answer == kNotSupported) core.off = true;
    waitForInterrupt();
    return kWfi;
}

// ---- the cores look after each other (Overslept.h) ----
uint64_t gGrace;                                                    // 100 ms
volatile uint64_t gNextLook = kNever;                               // four times a second, by whichever core wakes then
Incident gIncidents[kCores];
uint64_t mpidrOf(unsigned cpu) { return cpu < 6 ? uint64_t(cpu) << 8 : 0x10000u | uint64_t(cpu - 6) << 8; }
struct Others {
    Nap nap(unsigned n) const
    {
        const uint64_t since = __atomic_load_n(&gCores[n].since, __ATOMIC_ACQUIRE), timer = __atomic_load_n(&gCores[n].timer, __ATOMIC_ACQUIRE);
        return {__atomic_load_n(&gCores[n].since, __ATOMIC_ACQUIRE) == since ? since : 0, timer};
    }
    Lines line(unsigned n) const
    {
        uint32_t out[3] = {};
        const bool known = &armcpu_timer_line && armcpu_timer_line(mpidrOf(n), out);
        return {known, bool(out[0]), bool(out[1]), bool(out[2])};
    }
    void call(unsigned n) const { __asm__ volatile("dsb ishst\n\tmsr S3_0_C12_C11_5, %0\n\tisb" ::"r"(callOf(mpidrOf(n))) : "memory"); }       // ICC_SGI1R_EL1
};
__attribute__((noinline)) void lookAfterOthers(unsigned self, uint64_t now)
{
    uint64_t due = __atomic_load_n(&gNextLook, __ATOMIC_ACQUIRE);
    if (now < due || !__atomic_compare_exchange_n(&gNextLook, &due, now + gHz / 4, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    Others others;
    (void)lookAfter(others, gIncidents, self, now, gGrace);
}
__attribute__((noinline)) void noteOversleep(Core &core, uint64_t since, uint64_t late, Kind kind)
{
    uint64_t line;
    __asm__ volatile("mrs %0, S3_0_C12_C12_2" : "=r"(line));                    // ICC_HPPIR1_EL1: what woke it
    core.overslept = late, core.oversleptSince = since, core.oversleptKind = kind, core.oversleptLine = uint32_t(line & 0xffffff);
    (void)__atomic_add_fetch(&core.oversleeps, 1, __ATOMIC_RELEASE);
}
void tellOversleeps()
{
    static uint32_t told[kCores], calls[kCores];
    static uint64_t open[kCores];
    static const char *const kinds[kKinds] = {"WFI", "retention", "the cluster's state"};
    for (unsigned n = 0; n < kCores; ++n) {
        const Incident i = gIncidents[n];
        const Core &core = gCores[n];
        if (i.calls && (i.since != open[n] || i.calls / 16 != calls[n] / 16)) {
            LOG("core %u SLEEPS PAST ITS TIMER: called %u times; before that its timer line was%s%s%s%s", n, i.calls, i.line.known ? "" : " not to be read",
                i.line.known && !i.line.enabled ? " off" : "", i.line.pending ? " pending" : "", i.line.active ? " active" : i.line.known && !i.line.pending ? " silent" : "");
            open[n] = i.since, calls[n] = i.calls;
        }
        if (const uint32_t times = __atomic_load_n(&core.oversleeps, __ATOMIC_ACQUIRE); times != told[n]) {
            LOG("core %u woke %llu ms after its timer, from %s, by line %u, after %u calls; %u times since the start", n, core.overslept * 1000 / gHz,
                kinds[core.oversleptKind], core.oversleptLine, i.since == core.oversleptSince ? i.calls : 0, times);
            told[n] = times;
        }
    }
}

void idleWait(int cpu)
{
    const uint32_t level = gLevel;
    if (unsigned(cpu) >= kCores || !level) {
        waitForInterrupt();
        return;
    }
    Core &core = gCores[cpu];
    if (!core.known) meet(core);
    const State &ret = core.large ? gTimes.large : gTimes.small;
    const uint64_t begin = counter(), timer = nextTimer(), until = timer == kNever ? kNever : timer > begin ? timer - begin : 0;
    const uint64_t touched = gTouched;
    const bool lit = baldur_screen_lit();
    const Ask ask = {core.off || gHolds ? 1 : level, until, allowed(lit, begin > touched ? begin - touched : 0, gTimes.touchHold,
                     gTimes.litLimit, gTimes.touchLimit), lit};
    Wait how = choose(ask, ret, core.learned);
    if (how == Wait::WfiThenRet && timer == kNever) how = Wait::Ret;    // no timer to borrow
    __atomic_store_n(&core.timer, timer, __ATOMIC_RELAXED);
    __atomic_store_n(&core.since, begin, __ATOMIC_RELEASE);
    uint64_t asleep = begin;                                            // when retention began
    Kind kind = kWfi;
    if (how == Wait::WfiThenRet) {
        // The core's timer rings early, for this function only. Interrupts are masked: whoever is pending afterwards is taken by the kernel.
        setTimer(begin + ret.residency);
        waitForInterrupt();
        setTimer(timer);
        asleep = counter();
        for (unsigned tries = 0; tries < 8 && interruptPending(); ++tries) __asm__ volatile("isb");     // the line needs a moment to fall
        if (asleep >= begin + ret.residency) {
            if (interruptPending()) {
                // Either a real one, or the hypervisor has already passed the early ring on. XNU takes it as a timer that came too soon,
                // sets it again and is back here in a moment: then straight down.
                core.learned = {1024, 0};
            } else {
                ++core.promoted;
                kind = retain(core, unsigned(cpu), timer, lit);
            }
        }
    } else if (how == Wait::Ret) kind = retain(core, unsigned(cpu), timer, lit);
    else waitForInterrupt();

    countWake();
    const uint64_t end = counter(), lasted = end - begin, retained = kind == kWfi ? 0 : end - asleep;
    const bool wasLong = lasted >= ret.residency;
    if (kind != kWfi) {
        if (retained < ret.residency) ++core.shorts;
        if (retained < gTimes.quick) ++core.quick;
    }
    if (level == 1 && choose({2, until, ask.allowed, lit}, ret, core.learned) == Wait::Ret) {
        ++core.would;
        if (!wasLong) ++core.wouldShort;
    }
    if (until >= ret.residency) core.learned.add(wasLong);
    ++core.count[kind];
    core.ticks[kWfi] += lasted - retained;
    if (kind != kWfi) core.ticks[kind] += retained;
    __atomic_store_n(&core.since, 0, __ATOMIC_RELAXED);
    unsigned length = 0;
    while (length < kLengths - 1 && lasted >= gTimes.lengths[length]) ++length;
    ++core.lengths[length];
    core.lengthTicks[length] += lasted;
    if (timer != kNever && until && end >= timer) {
        const unsigned from = kind != kWfi;
        const uint64_t late = end - timer;
        ++core.late[from];
        core.lateTicks[from] += late;
        if (late > core.lateMost[from]) core.lateMost[from] = late;
    }
    if (overslept({begin, timer}, end, gGrace)) noteOversleep(core, begin, end - timer, kind);
    if (end >= __atomic_load_n(&gNextLook, __ATOMIC_RELAXED)) lookAfterOthers(unsigned(cpu), end);
}

// ---- the reports ----

struct Sum {
    uint64_t at, count[kKinds], ticks[kKinds], lengths[kLengths], lengthTicks[kLengths];
    uint64_t shorts, promoted, denied, refused, quick, would, wouldShort, late[2], lateTicks[2], psci, psciUs;
    uint64_t each[kCores][2];                                       // per core: ticks idle, ticks retained
    uint64_t wakes[kCores];
};
Sum gBefore, gNow;
bool gStat;                                                         // the firmware counts too (PSCI_STAT)

void collect(Sum &s)
{
    s = {};
    s.at = counter();
    for (unsigned n = 0; n < kCores; ++n) {
        const Core &c = gCores[n];
        for (unsigned k = 0; k < kKinds; ++k) {
            s.count[k] += c.count[k], s.ticks[k] += c.ticks[k];
            s.each[n][0] += c.ticks[k], s.wakes[n] += c.count[k];
            if (k != kWfi) s.each[n][1] += c.ticks[k];
        }
        for (unsigned k = 0; k < kLengths; ++k) s.lengths[k] += c.lengths[k], s.lengthTicks[k] += c.lengthTicks[k];
        for (unsigned k = 0; k < 2; ++k) s.late[k] += c.late[k], s.lateTicks[k] += c.lateTicks[k];
        s.shorts += c.shorts, s.promoted += c.promoted, s.denied += c.denied, s.refused += c.refused, s.quick += c.quick;
        s.would += c.would, s.wouldShort += c.wouldShort;
        if (gStat) {
            s.psci += uint64_t(smc(kPsciStatCount, mpidrOf(n), kSmallUs.power));
            s.psciUs += uint64_t(smc(kPsciStatResidency, mpidrOf(n), kSmallUs.power));
        }
    }
}

uint64_t us(uint64_t ticks) { return gHz ? ticks * 1000000 / gHz : 0; }
unsigned percent(uint64_t part, uint64_t whole) { return whole ? unsigned((part * 100 + whole / 2) / whole) : 0; }

// Milliwatts the tablet takes; when that is not known, those out of the published battery (negative while it charges); 0: unknown.
int32_t batteryPower()
{
    if (baldur_battery_draw)
        if (const int32_t draw = baldur_battery_draw()) return draw;
    static IOService *found;
    IOService *battery = __atomic_load_n(&found, __ATOMIC_ACQUIRE);
    if (!battery) {
        OSDictionary *match = IOService::serviceMatching("AppleSmartBattery");
        battery = match ? IOService::copyMatchingService(match) : nullptr;
        OSSafeReleaseNULL(match);
        IOService *none = nullptr;                                  // two threads ask; it stays for good, so a second reference does no harm
        if (battery) (void)__atomic_compare_exchange_n(&found, &none, battery, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }
    if (!battery) return 0;
    OSObject *current = battery->copyProperty("InstantAmperage"), *voltage = battery->copyProperty("Voltage");
    const OSNumber *ma = OSDynamicCast(OSNumber, current), *mv = OSDynamicCast(OSNumber, voltage);
    const int64_t power = ma && mv ? -int64_t(int32_t(ma->unsigned32BitValue())) * mv->unsigned32BitValue() / 1000 : 0;
    OSSafeReleaseNULL(current);
    OSSafeReleaseNULL(voltage);
    return int32_t(power);
}

int64_t gPower;
unsigned gPowerSamples;

void report(uint32_t level)
{
    static char line[512];
    collect(gNow);
    const uint64_t span = gNow.at - gBefore.at;
    if (span < gHz) return;
    const uint64_t seconds = span / gHz;
#define D(field) (gNow.field - gBefore.field)
    const uint64_t wakes = D(count[kWfi]) + D(count[kRet]) + D(count[kCluster]);
    const uint64_t idle = D(ticks[kWfi]) + D(ticks[kRet]) + D(ticks[kCluster]);
    int at = scnprintf(line, sizeof line, "%llu s level %u %s: idle %u%% = wfi %u%% ret %u%% cluster %u%%, %llu wakes/s", seconds, level,
                       baldur_screen_lit() ? "lit" : "dark", percent(idle, span * kCores), percent(D(ticks[kWfi]), span * kCores),
                       percent(D(ticks[kRet]), span * kCores), percent(D(ticks[kCluster]), span * kCores), wakes / seconds);
    if (level == 1)
        at += scnprintf(line + at, sizeof line - at, "; level 2 would retain %llu/s, too short %u%%", D(would) / seconds,
                        percent(D(wouldShort), D(would)));
    else
        at += scnprintf(line + at, sizeof line - at, "; retained %llu/s, too short %u%%, at once %llu, late down %llu/s, denied %llu, refused %llu",
                        (D(count[kRet]) + D(count[kCluster])) / seconds, percent(D(shorts), D(count[kRet]) + D(count[kCluster])), D(quick),
                        D(promoted) / seconds, D(denied), D(refused));
    if (gPowerSamples) at += scnprintf(line + at, sizeof line - at, "; the tablet takes %lld mW", gPower / int64_t(gPowerSamples));
    LOG("%s", line);
    if (IOService *platform = IOService::getPlatform()) platform->setProperty("BaldurIdle", line);

    at = scnprintf(line, sizeof line, "per core idle/retained %% wakes/s:");
    for (unsigned n = 0; n < kCores; ++n)
        at += scnprintf(line + at, sizeof line - at, " %u/%u %llu", percent(D(each[n][0]), span), percent(D(each[n][1]), span), D(wakes[n]) / seconds);
    at += scnprintf(line + at, sizeof line - at, "; lengths <50us <200us <600us <2ms <9ms <50ms more, %% of idles/of time:");
    for (unsigned k = 0; k < kLengths; ++k)
        at += scnprintf(line + at, sizeof line - at, " %u/%u", percent(D(lengths[k]), wakes), percent(D(lengthTicks[k]), idle));
    LOG("%s", line);

    uint64_t most[2] = {};
    for (unsigned n = 0; n < kCores; ++n)
        for (unsigned k = 0; k < 2; ++k) {
            const uint64_t core = __atomic_exchange_n(&gCores[n].lateMost[k], 0, __ATOMIC_RELAXED);
            if (core > most[k]) most[k] = core;
        }
    at = scnprintf(line, sizeof line, "timers late after wfi %llu us (most %llu), after retention %llu us (most %llu)",
                   D(late[0]) ? us(D(lateTicks[0])) / D(late[0]) : 0, us(most[0]), D(late[1]) ? us(D(lateTicks[1])) / D(late[1]) : 0, us(most[1]));
    if (gStat) at += scnprintf(line + at, sizeof line - at, "; firmware counted %llu/s, %llu ms of it per core and second", D(psci) / seconds,
                               D(psciUs) / (seconds * kCores * 1000));
    LOG("%s", line);
#undef D
    gBefore = gNow;
    gPower = 0, gPowerSamples = 0;
    static uint32_t told;
    for (unsigned n = 0; n < kCores; ++n)
        if (const Core &c = gCores[n]; (c.off || c.deeper) && !(told & 1u << n)) {
            told |= 1u << n;
            LOG("cpu %u: the firmware refused %s (%d), it stays with %s", n, c.off ? "retention" : "the cluster's state", c.refusal, c.off ? "WFI" : "retention");
        }
}

void setLevel(uint32_t level)
{
    __atomic_store_n(&gLevel, level, __ATOMIC_RELEASE);
    __atomic_store_n(&baldur_cpu_idle_wait, level ? &idleWait : nullptr, __ATOMIC_RELEASE);
}

int levelSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    int changed;
    uint32_t wanted;
    const int error = baldur_switch::number(oid, request, gTop, 0, gBoot > 3 ? gBoot : 3, &wanted, &changed);
    if (error || !changed) return error;
    __atomic_store_n(&gTop, wanted, __ATOMIC_RELEASE);
    wake();
    return 0;
}
// What baldur-gpuidle says at the start, while macOS runs.
int gpuSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    int changed;
    uint32_t wanted;
    const int error = baldur_switch::number(oid, request, gGpu, 0, 1, &wanted, &changed);
    if (error || !changed) return error;
    __atomic_store_n(&gGpu, wanted, __ATOMIC_RELEASE);
    wake();
    return 0;
}
// How long the kernel takes a core to need for leaving idle, in microseconds (armcpu-idle-latency-us at the start; patch 0141): a thread's delay shorter
// than that spins, a longer one blocks on a timer.
int latencySysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    int changed;
    uint32_t wanted;
    uint64_t ns = 0, latency = 0;
    absolutetime_to_nanoseconds(baldur_idle_latency(), &ns);        // the kernel's clock, which is not the counter this file measures with
    const int error = baldur_switch::number(oid, request, uint32_t((ns + 500) / 1000), 0, 200, &wanted, &changed);
    if (error || !changed) return error;
    nanoseconds_to_absolutetime(wanted * 1000ull, &latency);
    baldur_set_idle_latency(latency);
    return 0;
}
struct sysctl_oid gOid, gGpuOid, gLatencyOid;

// One thread for both: the level in force with its reports, and the GPU's vote.
void idleThread(void *, wait_result_t)
{
    uint64_t next = counter() + 10 * gHz, turn = next, sample = next;   // the first report covers the ten seconds after the start
    unsigned reports = 0;
    bool other = false, parked = false;
    uint64_t darkSince = 0;
    uint32_t inForce = gLevel, seen = 0;
    for (;;) {
        // The GPU wants to know of the panel at once. Told of it (baldur_idle_panel) this can sleep long; else it looks, and while the GPU is
        // parked it looks often, because somebody would see a slow GPU.
        uint32_t ms = inForce ? 5000 : 60000;
        const bool gpu = gGpu || parked;                // switched off while parked: it still has to come back
        if (gpu && !gPanelTold) ms = parked ? 100 : 1000;
        else if (gGpu && !parked && !baldur_screen_lit()) ms = 1000;
        assert_wait_timeout(&gWake, THREAD_UNINT, ms, NSEC_PER_MSEC);
        if (__atomic_load_n(&gEvents, __ATOMIC_ACQUIRE) != seen) (void)clear_wait(current_thread(), THREAD_AWAKENED);
        thread_block(THREAD_CONTINUE_NULL);
        seen = __atomic_load_n(&gEvents, __ATOMIC_ACQUIRE);
        const uint64_t now = counter();
        const bool lit = baldur_screen_lit() || (gGpu && baldur_dp_live());

        if (gGpu || parked) {
            if (lit) darkSince = 0;
            else if (!darkSince) darkSince = now;
            const bool want = gGpu && !lit && now - darkSince >= 2 * gHz;
            if (want != parked) {
                iceland_gpu_sleep(want);
                parked = want;
                static unsigned told;
                if (++told <= 20) LOG("panel %s: GPU %s", lit ? "lit" : "dark", want ? "parked, no memory vote" : "back");
            }
        }

        if (inForce) tellOversleeps();
        const uint32_t top = __atomic_load_n(&gTop, __ATOMIC_ACQUIRE);
        if (gAb && now >= turn) {
            if (inForce) report(inForce);
            other = !other;
            turn = now + uint64_t(gAb) * gHz;
        }
        const uint32_t want = gAb && other && top > 1 ? 1 : top;
        if (want != inForce) {
            if (!gAb && inForce) report(inForce);
            setLevel(want);
            inForce = want;
            collect(gBefore);
            gPower = 0, gPowerSamples = 0;
            next = now + 60 * gHz;
        }
        if (now >= sample && inForce) {
            if (const int32_t power = batteryPower()) gPower += power, ++gPowerSamples;
            sample = now + 5 * gHz;
        }
        if (!gAb && inForce && now >= next) {
            report(inForce);
            next = now + (++reports < 15 ? 60 : 600) * gHz;
        }
    }
}

uint64_t ticks(uint64_t time, uint64_t per) { return time * gHz / per; }
State inTicks(const State &s) { return {s.power, ticks(s.entry, 1000000), ticks(s.exit, 1000000), ticks(s.residency, 1000000)}; }

bool startIdle()
{
    if (baldur_cpu_idle_wait) {
        LOG("this kernel lacks patch 0115-baldur-cpuidle-hook: every core keeps its WFI");
        return false;
    }
    const uint32_t version = uint32_t(smc(kPsciVersion));
    const int32_t suspendable = int32_t(smc(kPsciFeatures, kPsciSuspend)), mode = int32_t(smc(kPsciFeatures, kPsciSuspendMode));
    const int32_t stat = int32_t(smc(kPsciFeatures, kPsciStatResidency)), counts = int32_t(smc(kPsciFeatures, kPsciStatCount));
    LOG("PSCI %u.%u: CPU_SUSPEND %d (bit 0 the OS may coordinate, bit 1 extended state numbers), SET_SUSPEND_MODE %d, statistics %d/%d, "
        "SYSTEM_SUSPEND %d", version >> 16, version & 0xffff, suspendable, mode, stat, counts, int32_t(smc(kPsciFeatures, kPsciSystemSuspend)));
    if (suspendable < 0 && gBoot > 1) {
        LOG("no CPU_SUSPEND: only measuring");
        gBoot = 1;
    }
    uint32_t cluster = 0, lit = 500, touch = 1000;
    (void)PE_parse_boot_argn("baldur-cpuidle-cluster", &cluster, sizeof cluster);
    (void)PE_parse_boot_argn("baldur-cpuidle-lit", &lit, sizeof lit);
    (void)PE_parse_boot_argn("baldur-cpuidle-touch", &touch, sizeof touch);
    (void)PE_parse_boot_argn("baldur-cpuidle-ab", &gAb, sizeof gAb);
    if (gAb && gAb < 20) gAb = 20;
    if (gBoot > 4) gBoot = 4;
    if (gBoot == 4 && !cluster) {
        LOG("level 4 resets this tablet at random under Linux and saved nothing there: baldur-cpuidle-cluster=1 is needed too. Level 3 instead");
        gBoot = 3;
    }
    gMayOsi = suspendable & 1 && !mode;
    if (gBoot == 4) {                    // before any core has used CPU_SUSPEND, as PSCI wants it
        const int32_t answer = gMayOsi ? int32_t(smc(kPsciSuspendMode, 1)) : kNotSupported;
        gOsi = !answer;
        LOG("the OS coordinates the cluster's state: %d%s", answer, gOsi ? "" : ", so there is none");
        if (!gOsi && gBoot == 4) gBoot = 3;
    }
    gStat = !stat && !counts;
    gTimes = {inTicks(kSmallUs), inTicks(kLargeUs), inTicks(kClusterUs), {}, ticks(touch, 1000), ticks(100, 1000000), ticks(lit, 1000000), ticks(10, 1000000)};
    for (unsigned k = 0; k < kLengths - 1; ++k) gTimes.lengths[k] = ticks(kLengthUs[k], 1000000);
    gCores = static_cast<Core *>(IOMallocAligned(kCores * sizeof(Core), alignof(Core)));
    if (!gCores) return false;
    bzero(gCores, kCores * sizeof(Core));
    for (unsigned n = 0; n < kCores; ++n) gCores[n].timer = kNever;
    gTop = gBoot;
    gGrace = gHz / 10;
    __atomic_store_n(&gNextLook, counter() + gHz / 4, __ATOMIC_RELEASE);
    setLevel(gBoot);
    collect(gBefore);
    baldur_switch::publish(gOid, "baldur_cpuidle", levelSysctl, "BaldurIdle: 0 the kernel's WFI, 1 measure, 2 retention, 3 more of it", baldur_switch::Who::Screen);
    LOG("level %u, lit limit %u us, touch %u ms%s", gBoot, lit, touch, gAb ? ", in turns with level 1" : "");
    return true;
}

// false: the counting begins with this call.
bool countFromNow()
{
    uint64_t none = 0;
    (void)__atomic_compare_exchange_n(&gCountedFrom, &none, counter(), false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    return __atomic_exchange_n(&gCountWakes, true, __ATOMIC_ACQ_REL);
}

struct sysctl_oid gWokeOid;
int wokeSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[900];
    (void)countFromNow();
    return SYSCTL_OUT(request, text, wokeText(text, sizeof text, gWoke, us(counter() - gCountedFrom) / 1000, scnprintf) + 1);
}

}  // namespace

extern "C" {

// Any core, any context.
void baldur_idle_touched(void)
{
    const uint64_t now = counter(), before = __atomic_exchange_n(&gTouched, now, __ATOMIC_RELAXED);
    if (baldur_cpu_touched && now - before > gHz / 4) baldur_cpu_touched();     // the first for a while: the clocks go up now, not with the next look
}

bool baldur_idle_times(unsigned long long idle[8], unsigned long long *now, unsigned long long *touched)
{
    if (!gCores || !gLevel) return false;
    *now = counter();
    *touched = __atomic_load_n(&gTouched, __ATOMIC_RELAXED);
    for (unsigned n = 0; n < kCores; ++n) {
        const Core &c = gCores[n];
        for (unsigned tries = 0; tries < 3; ++tries) {
            const uint64_t since = __atomic_load_n(&c.since, __ATOMIC_ACQUIRE);
            uint64_t sum = 0;
            for (unsigned k = 0; k < kKinds; ++k) sum += __atomic_load_n(&c.ticks[k], __ATOMIC_ACQUIRE);
            idle[n] = since && *now > since ? sum + (*now - since) : sum;
            if (__atomic_load_n(&c.since, __ATOMIC_ACQUIRE) == since) break;
        }
    }
    return true;
}
unsigned baldur_idle_level(void) { return gLevel; }
bool baldur_idle_may_coordinate(void) { return gMayOsi; }
bool baldur_idle_coordinate(bool ours)
{
    if (ours == gOsi) return true;
    if (!gMayOsi || (!ours && gBoot == 4)) return false;
    struct : Others {
        uint64_t now() const { return counter(); }
        void pause() const { IOSleep(1); }
    } board;
    baldur_idle_hold(true);
    const uint32_t in = stillIn(board, kCores, 100);
    const int32_t answer = in ? kDenied : int32_t(smc(kPsciSuspendMode, ours));
    if (!answer) gOsi = ours;
    baldur_idle_hold(false);
    if (in) LOG("the cores' coordination stays as it was: cores %#x do not come out of their wait", in);
    else if (answer) LOG("the firmware does not %s: %d", ours ? "leave the cores' coordination to us" : "take the cores' coordination back", answer);
    return !answer;
}
int baldur_idle_power(void) { return batteryPower(); }

void baldur_idle_hold(bool on)
{
    if (on) (void)__atomic_add_fetch(&gHolds, 1, __ATOMIC_ACQ_REL);
    else if (__atomic_sub_fetch(&gHolds, 1, __ATOMIC_ACQ_REL) == UINT32_MAX) __atomic_store_n(&gHolds, 0, __ATOMIC_RELEASE);
}

void baldur_idle_panel(void)
{
    __atomic_store_n(&gPanelTold, true, __ATOMIC_RELAXED);
    if (gGpu) wake();
}

void baldur_idle_start(void)
{
    static bool started;
    if (started) return;
    started = true;
    (void)PE_parse_boot_argn("baldur-cpuidle", &gBoot, sizeof gBoot);
    uint32_t gpu = 0;
    if (PE_parse_boot_argn("baldur-gpuidle", &gpu, sizeof gpu)) gGpu = gpu != 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(gHz));
    if (!gHz) gHz = 19200000;
    if (gBoot && !startIdle()) gBoot = 0, gAb = 0;
    if (gBoot || gGpu) {
        thread_t thread = nullptr;
        if (kernel_thread_start(idleThread, nullptr, &thread) == KERN_SUCCESS) {
            thread_set_thread_name(thread, "baldur-idle");
            baldur_switch::publish(gGpuOid, "baldur_gpuidle", gpuSysctl, "Panel dark for 2 s: the GPU at its lowest clock and without a memory vote",
                                   baldur_switch::Who::Screen);
            thread_deallocate(thread);
        } else LOG("no thread, no reports");
    }
    baldur_switch::publish(gLatencyOid, "baldur_idle_latency", latencySysctl, "microseconds a core needs to leave idle: a driver's delay shorter than that spins, a longer one sleeps",
                           baldur_switch::Who::Screen);
    baldur_switch::publishText(gWokeOid, "baldur_woke", wokeSysctl, "which interrupt lines ended the cores' waits, line:times; the first look starts the counting");
    baldur_wakers::publish();
    baldur_wake::publish();
    baldur_depth::start();
    baldur_sleep_start();
}

}

// The lines that woke a core since this was last asked, the busiest first, with their number a second. For one caller, the lab's.
extern "C" size_t baldur_idle_wakes(char *out, size_t size)
{
    static uint64_t before;
    static WokeSince since;
    const bool counting = countFromNow();
    const uint64_t now = counter(), passed = now - before;
    since.look(gWoke);
    before = now;
    out[0] = 0;
    if (!counting) return scnprintf(out, size, "counting from now on\n");
    size_t at = 0;
    uint32_t times;
    for (unsigned n = 0, line; n < 24 && (line = since.busiest(times)) < kLines; ++n) {
        const uint64_t tenths = times * 10ull * gHz / passed;
        at += scnprintf(out + at, size - at, "line %u: %llu.%llu/s\n", line, tenths / 10, tenths % 10);
    }
    return at;
}
