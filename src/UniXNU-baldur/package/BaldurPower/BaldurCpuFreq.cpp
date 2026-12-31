// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (SM8850P) CPU clocks for macOS: the firmware leaves both clusters at a low level and nothing else in XNU raises it.
// SCMI performance protocol (0x13) to the power processor, as Linux does it on this tablet (live device tree: qcom,pdp-scmi, tx
// mailbox qcom,pdp0@19980000 channel 0, shared memory pdp-sram@81f08000 + 0x100). Addresses, message layout and temperature sensors
// as in UniXNU-iceland's IcelandCpuFreqProbe.cpp, which runs them on the same SoC; checked against this tablet's own tree.
// Cluster 0 takes the standard LEVEL_SET message; cluster 1 (cpu6-7, its own power processor) accepts that message without following it
// (m3-log17), so it gets its level through the fast channel the firmware describes, as Linux does. A cluster is raised only while its
// temperature sensors answer, gives levels back from 93 C (the chip's own limit is 105 C, the vendor's last one 115) and stays lower while the battery, which is what
// the hand on the back feels, is warm. With the panel off both clusters go to a third of the top, in Low Power Mode to about 2.2 GHz.
// Below what the temperature allows the clocks follow the work (LoadPolicy.h): 50 times a second the busiest core of each cluster decides, a
// finger on the glass or pictures that keep coming hold them higher. Before that they stood at the highest allowed level all the time, 2.9 and
// 3.9 GHz with the cores 90 % idle, and the resting chip had 60 C and more (log 49).
// Boot arguments: baldur-cpu: 0 off, 1 only read, otherwise the ceiling in percent of the top level (default 100). baldur-cpu-load: 0 or absent
// as before, 1 only counts, 2 on (needs baldur-cpuidle, which counts the idle time); sysctl debug.baldur_cpu_load changes it.
// baldur-cpu-boost=1 (sysctl debug.baldur_cpu_boost): while a finger is on the glass or pictures keep coming, both clusters take the highest level
// the temperature allows and the memory its top rung, from the first picture on (the display driver's baldur_cpu_moved); an experiment after
// round 67, where the clocks held high all the time took the small late pictures away. baldur-cpu-ab=<s>: on and off in turns, the GPU's iceland-gpu-burst-busy with it, each with a line about clocks, temperatures and the
// battery's power.
// Each Load line is followed by "BALDUR Heat" lines: how often the temperature took a cluster to level 1, when and for how long (HeatCount.h).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <sys/sysctl.h>
#include "HeatCount.h"
#include "LoadPolicy.h"

extern "C" void baldur_cpufreq_start(void);
extern "C" int32_t iceland_soc_max_temp_deci(void);   // read by the GPU's clock policy
extern "C" int32_t iceland_battery_temp_deci(void) __attribute__((weak_import));
extern "C" void baldur_cpu_rest(bool on);              // the panel is off (true) or on
extern "C" void baldur_cpu_touched(void);              // a finger after a pause (BaldurIdle)
extern "C" void baldur_cpu_moved(void);                // the first picture after a pause (BaldurGopDisplay, PanelPace.cpp)
extern "C" bool baldur_load_follows(void);             // for the GPU's clocks (adreno840): false in the "at the limit" turns of baldur-cpu-ab
extern "C" bool baldur_idle_times(unsigned long long idle[8], unsigned long long *now, unsigned long long *touched) __attribute__((weak_import));   // BaldurIdle
extern "C" unsigned baldur_idle_level(void) __attribute__((weak_import));
extern "C" int baldur_idle_power(void) __attribute__((weak_import));
extern "C" uint32_t baldur_pace_count(void) __attribute__((weak_import));   // BaldurGopDisplay: pictures shown so far
extern "C" void baldur_memory_start(void);              // BaldurMemory.cpp
extern "C" void baldur_memory_look(const uint32_t mhz[2], const uint32_t busy[2], bool lit, bool touched, bool moving, bool saving, bool boost, uint8_t floors);
extern "C" volatile uint32_t iceland_pm_lpm;           // macOS's Low Power Mode (BaldurPlatform; else the GPU driver's stand-in, 0)
extern "C" processor_t cpu_to_processor(int cpu);
extern "C" processor_t thread_bind(processor_t processor);
extern "C" uint32_t y700_gpu_percent(void);
extern "C" void iceland_gpu_telemetry(uint32_t *) __attribute__((weak_import));
extern "C" int32_t baldur_platform_battery_temp_deci(void) __attribute__((weak_import));

namespace {
uint32_t limits[2] = {100, 100};
int32_t temps[2] = {-1000, -1000};
struct sysctl_oid controls[7];
int control(struct sysctl_oid *, void *, int i, struct sysctl_req *r)
{
    if (i >= 2) {
        int32_t v = -1000;
        if (i < 4) v = __atomic_load_n(&temps[i - 2], __ATOMIC_RELAXED);
        if ((i == 4 || i == 5) && iceland_gpu_telemetry) {
            uint32_t data[6] = {};
            iceland_gpu_telemetry(data);
            v = (int32_t)data[i == 4 ? 3 : 0];
        }
        if (i == 6 && baldur_platform_battery_temp_deci) v = baldur_platform_battery_temp_deci();
        return SYSCTL_OUT(r, &v, sizeof(v));
    }
    int changed = 0;
    uint32_t v = __atomic_load_n(&limits[i], __ATOMIC_RELAXED);
    const int e = sysctl_io_number(r, v, sizeof v, &v, &changed);
    if (e || !changed) return e;
    if (v < 50 || v > 100) return EINVAL;
    __atomic_store_n(&limits[i], v, __ATOMIC_RELAXED);
    return 0;
}
void registerControls()
{
    static const char *const names[] = {"y700_cpu_cap", "y700_gpu_cap", "y700_cpu0", "y700_cpu1", "y700_gpu", "y700_mhz", "y700_battery"};
    for (int i = 0; i < 7; ++i) {
        auto &o = controls[i];
        o.oid_parent = &sysctl__debug_children;
        o.oid_number = OID_AUTO;
        o.oid_kind = CTLTYPE_INT | (i < 2 ? CTLFLAG_RW : CTLFLAG_RD) | CTLFLAG_LOCKED | CTLFLAG_OID2;
        o.oid_name = names[i];
        o.oid_arg2 = i;
        o.oid_handler = control;
        o.oid_fmt = "I";
        o.oid_descr = "Y700 performance level ceiling (%), temperature (0.1 C) or GPU MHz";
        o.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&o);
    }
}

constexpr uint32_t kTx = 0x100;                          // request area in the shared memory
constexpr uint32_t kDoorbell = 0x104;                    // mailbox channel 0, command word
constexpr uint64_t kSensorBase[2] = {0x0c22a000, 0x0c22c000};   // tsens1: cpu0-5, tsens3: cpu6-7
constexpr uint32_t kSensors[2] = {12, 4};
constexpr int kNoTemp = -1000, kHot = 930, kCool = 880, kCold = 780, kVeryHot = 1000, kEmergency = 1040;   // 0.1 C
constexpr int kWarmBattery = 420, kHotBattery = 445;
static_assert(kVeryHot == baldur_heat::kStep && kEmergency == baldur_heat::kDrop && kNoTemp < baldur_heat::kNothingRead);
constexpr uint32_t kSaving[2] = {62, 52};                // percent of the top level in Low Power Mode, about 2.2 GHz; as UniXNU-iceland

volatile uint32_t *gShared, *gMailbox, *gSensor[2];
uint32_t gToken = 1, gPercent = 100;
volatile uint32_t gMeasured, gMeasuring;   // MHz of cpu6
volatile uint32_t gRest;
struct Fast {
    volatile uint32_t *level, *bell;
    uint32_t set, keep;
} gFast[2];

volatile uint32_t *mapWindow(uint64_t pa, uint64_t size)
{
    IODeviceMemory *m = IODeviceMemory::withRange(pa, size);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(m);
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}
uint32_t rd(volatile uint32_t *w, uint32_t off)
{
    const uint32_t v = w[off / 4];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}
void wr(volatile uint32_t *w, uint32_t off, uint32_t v)
{
    w[off / 4] = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

bool channelFree()   // at most 50 ms
{
    for (unsigned n = 0; n < 500; ++n) {
        if (rd(gShared, kTx + 4) & 1u) return true;
        IODelay(100);
    }
    return false;
}
// One message; the reply's words after its status go to out. 0, the firmware's (negative) status, or -110 without an answer.
int message(uint32_t protocol, uint32_t id, const uint32_t *args, unsigned count, uint32_t *out, unsigned outMax)
{
    for (unsigned i = 0; i < outMax; ++i) out[i] = 0;
    if (!channelFree()) return -110;
    wr(gShared, kTx + 0x10, 0);   // polled
    wr(gShared, kTx + 0x14, 4 + 4 * count);
    wr(gShared, kTx + 0x18, ((gToken++ & 0x3ffu) << 18) | (protocol << 10) | id);
    for (unsigned i = 0; i < count; ++i) wr(gShared, kTx + 0x1c + 4 * i, args[i]);
    wr(gShared, kTx + 4, 0);
    wr(gMailbox, kDoorbell, 1);
    if (!channelFree()) return -110;
    if (rd(gShared, kTx + 4) & 2u) return -5;
    const uint32_t length = rd(gShared, kTx + 0x14);
    if (length < 8 || length > 0x64) return -22;
    const int status = int(rd(gShared, kTx + 0x1c));
    for (unsigned i = 0; i < outMax && 8 + 4 * i < length; ++i) out[i] = rd(gShared, kTx + 0x20 + 4 * i);
    return status;
}
int levelOf(uint32_t domain)
{
    uint32_t level[1];
    return message(0x13, 8, &domain, 1, level, 1) ? -1 : int(level[0]);
}
// PERFORMANCE_DESCRIBE_FASTCHANNEL for LEVEL_SET: where the level goes and which doorbell says so. Only the two mailbox pages of the
// live device tree (pdp0, pdp1) and the shared memory are accepted.
void findFast(uint32_t domain)
{
    const uint32_t args[2] = {domain, 7};
    uint32_t a[11];
    const int rc = message(0x13, 0xb, args, 2, a, 11);
    const uint64_t level = a[2] | uint64_t(a[3]) << 32, bell = a[5] | uint64_t(a[6]) << 32;
    IOLog("BALDUR Cpu: cluster %u fast channel rc=%d attributes=%#x level %#llx (%u) doorbell %#llx set %#x keep %#x\n", domain, rc, a[0],
          (unsigned long long)level, a[4], (unsigned long long)bell, a[7], a[9]);
    auto known = [](uint64_t pa) {
        return !(pa & 3) && ((pa >= 0x19980000 && pa < 0x19980300) || (pa >= 0x1a980000 && pa < 0x1a980300) || (pa >= 0x81f08000 && pa < 0x81f09000));
    };
    const bool rings = a[0] & 1u;
    if (rc || a[4] != 4 || !known(level) || (rings && (!known(bell) || ((a[0] >> 1) & 3u) != 2 || a[8] || a[10]))) return;
    volatile uint32_t *page = mapWindow(level & ~0xfffull, 0x1000), *bells = rings ? mapWindow(bell & ~0xfffull, 0x1000) : nullptr;
    if (!page || (rings && !bells)) return;
    gFast[domain].bell = rings ? bells + (bell & 0xfff) / 4 : nullptr;
    gFast[domain].set = a[7];
    gFast[domain].keep = a[9];
    gFast[domain].level = page + (level & 0xfff) / 4;
}
bool setLevel(uint32_t domain, uint32_t level)
{
    if (const Fast &f = gFast[domain]; f.level) {
        wr(f.level, 0, level);
        if (f.bell) wr(f.bell, 0, f.set | (f.keep ? rd(f.bell, 0) & f.keep : 0));
        return true;
    }
    const uint32_t args[2] = {domain, level};
    uint32_t none[1];
    return message(0x13, 7, args, 2, none, 1) == 0;
}

int hottest(unsigned domain)   // 0.1 C, or kNoTemp
{
    int best = kNoTemp;
    for (uint32_t i = 0; gSensor[domain] && i < kSensors[domain]; ++i) {
        const uint32_t v = rd(gSensor[domain], 0xa0 + 4 * i);
        const int t = int32_t((v & 0xfffu) << 20) >> 20;
        if ((v & (1u << 21)) && t > best) best = t;
    }
    return best > 0 && best < 1300 ? best : kNoTemp;
}

unsigned measuredMHz(unsigned *cpu)   // of the CPU this runs on: a chain of dependent one-cycle additions
{
    uint64_t best = ~0ull;
    *cpu = 0;
    for (unsigned n = 0; n < 5; ++n) {
        uint64_t x = 1, left = 100000;
        const uint64_t start = mach_absolute_time();
        __asm__ volatile("1: add %0,%0,%0,lsl #0\n add %0,%0,%1\n add %0,%0,%1\n add %0,%0,%1\n add %0,%0,%1\n add %0,%0,%1\n"
                         " add %0,%0,%1\n add %0,%0,%1\n subs %1,%1,#1\n b.ne 1b\n" : "+r"(x), "+r"(left) :: "cc");
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
        if (ns && ns < best) best = ns;
        *cpu = unsigned(cpu_number());
    }
    return unsigned(800000ull * 1000 / best);
}

// ---- as much clock as the work needs ----

volatile uint32_t gLoad;                                 // baldur-cpu-load
uint32_t gLoadAb;
volatile uint32_t gBoost;                                // baldur-cpu-boost
volatile uint32_t gMoved;                                // counted up by baldur_cpu_moved
struct sysctl_oid gBoostOid;

volatile uint32_t gFloors;                              // debug.baldur_cpu_floors
struct sysctl_oid gFloorsOid;

int floorsSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = gFloors;
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > 2) return EINVAL;
    __atomic_store_n(&gFloors, wanted, __ATOMIC_RELAXED);
    return 0;
}

// debug.baldur_cpu_as_touched, for trying things out over SSH (anybody may write it, nothing is kept over a start): 1: the clocks behave as if a finger were
// on the glass all the time, 2: and as with the boost. A mouse does not count as a finger, and this shows whether it should.
volatile uint32_t gAsTouched;
struct sysctl_oid gAsTouchedOid;
int asTouchedSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = gAsTouched;
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > 2) return EINVAL;
    __atomic_store_n(&gAsTouched, wanted, __ATOMIC_RELAXED);
    return 0;
}

int boostSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = gBoost;
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > 1) return EINVAL;
    __atomic_store_n(&gBoost, wanted, __ATOMIC_RELAXED);
    return 0;
}

int loadSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = gLoad;
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > 2) return EINVAL;
    __atomic_store_n(&gLoad, wanted, __ATOMIC_RELAXED);
    return 0;
}
struct sysctl_oid gLoadOid;

struct Load {
    baldur_load::Governor governor[2];
    unsigned long long idle[8], at, counted;             // of the last look; counted: when the pictures were
    uint32_t pictures, movedSeen;                        // movedSeen: gMoved at the last look
    unsigned long long movingUntil;                      // a first picture after a pause counts as moving until then
    bool known, moving, governed, fresh;                 // fresh: a finger within the last second
    uint32_t most[2];                                    // per mille of the busiest core of each cluster in that look
    // since the last report: weighted with the time of each look; temperatures and powers: how many there are, and their sums
    uint64_t span, levels[2], busy[2], top, powers, begun, warm[2];
    uint32_t moves, lines, boosted;                      // boosted: looks in which the boost set the floor
    uint32_t looks, fingers, pictured;                   // looks since the last report, and those with a finger / with pictures coming
    int64_t milliwatts;

    // False: nobody counts the idle time, or nothing happened since the last look.
    bool look(const uint32_t top_[2], const uint32_t allow[2], const uint32_t now[2], bool lit, uint32_t want[2])
    {
        unsigned long long idleNow[8], t, touched;
        if (!baldur_idle_times || !baldur_idle_times(idleNow, &t, &touched)) return known = false;
        constexpr uint64_t kSecond = 19200000;
        const uint64_t passed = t - at;
        const bool usable = known && passed > kSecond / 1000 && passed < kSecond;
        most[0] = most[1] = 0;
        const uint32_t asTouched = __atomic_load_n(&gAsTouched, __ATOMIC_RELAXED);
        fresh = asTouched || t - touched < kSecond;
        if (known && !usable && passed < kSecond) return false;
        for (unsigned n = 0; n < 8; ++n) {
            if (const uint32_t b = baldur_load::busyOf(idle[n], idleNow[n], passed); b > most[n >= 6]) most[n >= 6] = b;
            idle[n] = idleNow[n];
        }
        at = t;
        known = true;
        if (baldur_pace_count && t - counted >= kSecond / 5) {
            const uint32_t p = baldur_pace_count();
            moving = uint64_t(p - pictures) * kSecond >= 30 * (t - counted);        // 30 a second or more
            pictures = p;
            counted = t;
        }
        if (const uint32_t m = __atomic_load_n(&gMoved, __ATOMIC_RELAXED); m != movedSeen) movedSeen = m, movingUntil = t + kSecond / 4;
        if (t < movingUntil) moving = true;
        if (!usable) return false;
        span += passed;
        const bool boost = asTouched == 2 || __atomic_load_n(&gBoost, __ATOMIC_RELAXED) != 0;
        if (boost && lit && (fresh || moving)) ++boosted;
        const uint8_t floors = uint8_t(__atomic_load_n(&gFloors, __ATOMIC_RELAXED));
        ++looks;
        if (fresh) ++fingers;
        if (moving) ++pictured;
        for (unsigned d = 0; d < 2; ++d) {
            levels[d] += passed * now[d];
            busy[d] += passed * most[d];
            want[d] = governor[d].next(baldur_load::kShape[d], now[d], {top_[d], allow[d], most[d], lit, fresh, moving, boost, floors});
        }
        if (now[1] >= allow[1]) top += passed;
        return true;
    }
    void report(const uint32_t top_[2], const int temperature[2])
    {
        if (!span) return;
        const uint32_t l0 = uint32_t(levels[0] * 10 / span), l1 = uint32_t(levels[1] * 10 / span);
        IOLog("BALDUR Load: %llu s %s, idle level %u: levels %u.%u/%u and %u.%u/%u on average, cluster 1 at its limit %llu%% of the time, busiest core %llu and %llu per mille, "
              "now %d.%d and %d.%d C, on average %llu and %llu, the tablet takes %lld mW, %u changes, boost %u in %u looks, floors %u, a finger in %u%% of the looks, pictures in %u%%\n",
              span / 19200000, governed ? "by the work" : "at the limit",
              baldur_idle_level ? baldur_idle_level() : 0, l0 / 10, l0 % 10, top_[0], l1 / 10, l1 % 10, top_[1], top * 100 / span, busy[0] / span, busy[1] / span,
              temperature[0] / 10, temperature[0] % 10, temperature[1] / 10, temperature[1] % 10, warm[0] / (begun ? begun : 1) / 10,
              warm[1] / (begun ? begun : 1) / 10, powers ? milliwatts / int64_t(powers) : 0, moves, __atomic_load_n(&gBoost, __ATOMIC_RELAXED), boosted,
              __atomic_load_n(&gFloors, __ATOMIC_RELAXED), looks ? fingers * 100 / looks : 0, looks ? pictured * 100 / looks : 0);
        ++lines;
        boosted = 0;
        looks = fingers = pictured = 0;
        span = levels[0] = levels[1] = busy[0] = busy[1] = top = powers = warm[0] = warm[1] = begun = 0;
        milliwatts = 0;
        moves = 0;
    }
} gLoads;

baldur_heat::Watch gHeat;                                // counts only, nothing reads it but its report

uint64_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
void heatLine()                                          // one line of the report that is waiting, if one is
{
    static char line[480];                               // only the governor's thread comes here
    if (gHeat.next(line, sizeof line)) IOLog("%s", line);
}

void measureBig(void *, wait_result_t)   // in its own thread: temperature control must not wait for a big core
{
    unsigned cpu;
    (void)thread_bind(cpu_to_processor(6));
    (void)thread_block(THREAD_CONTINUE_NULL);
    const unsigned mhz = measuredMHz(&cpu);
    if (cpu == 6) __atomic_store_n(&gMeasured, mhz, __ATOMIC_RELAXED);
    (void)thread_bind(PROCESSOR_NULL);
    __atomic_store_n(&gMeasuring, 0, __ATOMIC_RELEASE);
    (void)thread_terminate(current_thread());
}

void worker(void *, wait_result_t)
{
    unsigned fast = 0;                                   // baldur-fast bit 1: the cores leave the boot loader's level 1.4 s earlier
    (void)PE_parse_boot_argn("baldur-fast", &fast, sizeof(fast));
    IOSleep(fast & 2 ? 50 : 1500);
    gShared = mapWindow(0x81f08000, 0x1000);
    gMailbox = mapWindow(0x19980000, 0x1000);
    for (unsigned d = 0; d < 2; ++d) gSensor[d] = mapWindow(kSensorBase[d], 0x1000);
    uint32_t base[1], perf[1], attributes[1];
    int rc = -12;
    if (!gShared || !gMailbox || rd(gShared, kTx + 4) == ~0u || (rc = message(0x10, 0, nullptr, 0, base, 1)) ||
        (rc = message(0x13, 0, nullptr, 0, perf, 1)) || (rc = message(0x13, 1, nullptr, 0, attributes, 1)) ||
        (attributes[0] & 0xffffu) < 2) {
        IOLog("BALDUR Cpu: no performance protocol (%d)\n", rc);
        (void)thread_terminate(current_thread());
        return;
    }
    unsigned cpu, mhz = measuredMHz(&cpu);
    IOLog("BALDUR Cpu: SCMI %#x performance %#x domains=%u; cpu%u runs at %u MHz\n", base[0], perf[0], attributes[0] & 0xffffu, cpu, mhz);

    uint32_t top[2] = {}, ceiling[2] = {}, now[2] = {}, topKHz[2] = {};
    int lastTemp[2] = {kNoTemp, kNoTemp};
    uint64_t deadline = 0;
    for (uint32_t d = 0; d < 2; ++d) {
        uint32_t a[8];
        const int before = levelOf(d);
        if (message(0x13, 3, &d, 1, a, 8) || !a[3] || a[3] > 64) {
            IOLog("BALDUR Cpu: cluster %u has no usable levels (%u)\n", d, a[3]);
            continue;
        }
        topKHz[d] = a[2];
        top[d] = a[3];
        ceiling[d] = top[d] * gPercent / 100;
        now[d] = before > 0 ? uint32_t(before) : 1;
        IOLog("BALDUR Cpu: cluster %u flags=%#x level %d of %u (%u MHz), ceiling %u, %d.%d C\n", d, a[0], before, top[d], topKHz[d] / 1000,
              ceiling[d], hottest(d) / 10, hottest(d) % 10);
    }
    if (top[1]) findFast(1);
    if (gPercent < 2) {
        (void)thread_terminate(current_thread());
        return;
    }
    baldur_memory_start();
    uint32_t failures = 0, refusals = 0, moves = 0, battery = 100;   // battery: percent of the top level its temperature allows
    bool rested = false;
    uint32_t set[2] = {now[0], now[1]};                  // now: what the temperature allows; set: what the cluster was given
    uint64_t turn = 0;                                   // ticks until the reports or the turns of baldur-cpu-ab
    gLoads.governed = gLoad == 2;
    for (unsigned tick = 0;; ++tick) {
        if (tick % 8 == 0 && iceland_battery_temp_deci) {
            const int t = iceland_battery_temp_deci();
            if (t >= kHotBattery) battery = 55;
            else if (t >= kWarmBattery) battery = battery < 78 && t >= kHotBattery - 10 ? battery : 78;
            else if (t < kWarmBattery - 10) battery = 100;
        }
        const bool rest = __atomic_load_n(&gRest, __ATOMIC_ACQUIRE);
        const uint64_t ms = milliseconds();
        for (unsigned d = 0; d < 2; ++d) {
            if (!top[d]) continue;
            const int t = hottest(d);
            const uint32_t low = top[d] / 3 ? top[d] / 3 : 1, half = low + low / 2;   // half: a page that opens in between must not take a second
            uint32_t want = now[d];
            if (t == kNoTemp) want = now[d] < low ? now[d] : low;
            else if (t >= kEmergency) want = 1;
            else if (t >= kVeryHot) want = now[d] > half + 3 ? now[d] - 3 : now[d] < half ? now[d] : half;
            else if (t >= kHot) want = t > lastTemp[d] && now[d] > half ? now[d] - 1 : now[d];
            else if (t < kCool || tick < 4) want = tick < 4 ? ceiling[d] : now[d] + (t < kCold ? 4 : 1);   // a short peak must not be felt for long
            const uint32_t warm = top[d] * battery / 100;
            if (rested && !rest && t != kNoTemp && t < kHot) want = ceiling[d];   // the panel is on again: at once
            if (want > ceiling[d]) want = ceiling[d];
            if (want > warm && want > low) want = warm > low ? warm : low;
            if (const uint32_t cap = top[d] * kSaving[d] / 100; __atomic_load_n(&iceland_pm_lpm, __ATOMIC_RELAXED) && want > cap) want = cap;
            if (rest && want > low) want = low;
            __atomic_store_n(&temps[d], t, __ATOMIC_RELAXED);
            lastTemp[d] = t;
            now[d] = want;
            gHeat.look(d, {ms, t, set[d], want, baldur_heat::without(ceiling[d], warm, low, __atomic_load_n(&iceland_pm_lpm, __ATOMIC_RELAXED) ? top[d] * kSaving[d] / 100 : top[d], rest), top[d]});
            if (t > 0) gLoads.warm[d] += unsigned(t);
        }
        ++gLoads.begun;
        rested = rest;
        // The first 40 s belong to the start, which wants all there is.
        const uint32_t load = tick < 160 ? 0 : __atomic_load_n(&gLoad, __ATOMIC_RELAXED);
        if (gLoadAb && load == 2) {
            if (++turn >= 4 * gLoadAb) gLoads.report(top, lastTemp), gLoads.governed = !gLoads.governed, turn = 0;
        } else {
            gLoads.governed = load == 2;
            if (load && ++turn >= (gLoads.lines < 40 ? 240 : 2400)) gLoads.report(top, lastTemp), turn = 0;   // every minute for 40 minutes (the heat test), then every ten
        }
        if (load && !turn) gHeat.take();                 // the same minute as the Load line's
        if (load && tick % 20 == 7 && baldur_idle_power)
            if (const int power = baldur_idle_power()) gLoads.milliwatts += power, ++gLoads.powers;
        clock_interval_to_deadline(250, NSEC_PER_MSEC, &deadline);
        for (;;) {
            uint32_t want[2] = {now[0], now[1]}, wanted[2];
            const bool seen = load && gLoads.look(top, now, set, !rest, wanted);
            if (seen || !load) {                         // without a look at the cores (the start, baldur-cpu-load=0) they count as busy
                constexpr uint32_t kAll[2] = {1000, 1000};
                const uint32_t mhz[2] = {baldur_load::kShape[0].mhz(set[0]), baldur_load::kShape[1].mhz(set[1])};
                baldur_memory_look(mhz, seen ? gLoads.most : kAll, !rest, seen && gLoads.fresh, seen && gLoads.moving,
                                   __atomic_load_n(&iceland_pm_lpm, __ATOMIC_RELAXED) || now[1] < top[1] / 2, __atomic_load_n(&gBoost, __ATOMIC_RELAXED) != 0,
                                   uint8_t(__atomic_load_n(&gFloors, __ATOMIC_RELAXED)));
            }
            if (seen && gLoads.governed) want[0] = wanted[0], want[1] = wanted[1];
            else if (load && gLoads.known && gLoads.governed)                       // too soon after the last look: as it is, but never above what is allowed
                for (unsigned d = 0; d < 2; ++d) want[d] = set[d] < now[d] ? set[d] : now[d];
            for (unsigned d = 0; d < 2; ++d) {
                const uint32_t maxUser = top[d] * __atomic_load_n(&limits[0], __ATOMIC_RELAXED) / 100;
                if (maxUser && want[d] > maxUser) want[d] = maxUser;
                if (!top[d] || want[d] == set[d]) continue;
                if (setLevel(d, want[d])) {
                    set[d] = want[d];
                    ++moves, ++gLoads.moves;
                    if (!gFast[d].level) failures = 0;   // refusals in a row count; the fast channel never answers
                } else if (++failures == 1 && refusals++ < 5) {
                    IOLog("BALDUR Cpu: cluster %u refused level %u\n", d, want[d]);
                }
            }
            if (failures > 20 || __atomic_load_n(&gRest, __ATOMIC_ACQUIRE) != rest) break;
            uint64_t next = deadline;
            if (load) {
                const bool calm = set[0] <= top[0] / 3 && set[1] <= top[1] / 3;
                clock_interval_to_deadline(calm && !gLoads.moving ? 40 : 20, NSEC_PER_MSEC, &next);
            }
            heatLine();                                  // the levels are set and the time to wait for is fixed: the log takes nothing but waiting
            const bool last = next >= deadline;
            if (assert_wait_deadline(event_t(&gRest), THREAD_UNINT, last ? deadline : next) == THREAD_WAITING) (void)thread_block(THREAD_CONTINUE_NULL);
            if (last && mach_absolute_time() >= deadline) break;
        }
        if (failures > 20) {
            IOLog("BALDUR Cpu: stopped after %u refusals\n", failures);
            (void)thread_terminate(current_thread());
            return;
        }
        if (tick % 80 == 2 && !__atomic_exchange_n(&gMeasuring, 1, __ATOMIC_ACQUIRE)) {
            thread_t thread = nullptr;
            if (kernel_thread_start(measureBig, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
            else gMeasuring = 0;
        }
        if (tick == 4 || (tick % 80 == 4 && tick)) {   // 1 s after the start, then every 20 s
            mhz = measuredMHz(&cpu);
            IOLog("BALDUR Cpu: levels %d/%u %d/%u (asked %u) at %d.%d and %d.%d C, cpu%u runs at %u MHz, cpu6 at %u MHz, %u changes\n", levelOf(0),
                  top[0], levelOf(1), top[1], set[1], lastTemp[0] / 10, lastTemp[0] % 10, lastTemp[1] / 10, lastTemp[1] % 10, cpu, mhz,
                  __atomic_load_n(&gMeasured, __ATOMIC_RELAXED), moves);
        }
    }
}

}  // namespace

int32_t iceland_soc_max_temp_deci(void)
{
    const int a = hottest(0), b = hottest(1);
    return a > b ? a : b;
}

void baldur_cpu_rest(bool on)
{
    __atomic_store_n(&gRest, on ? 1u : 0u, __ATOMIC_RELEASE);
    (void)thread_wakeup(event_t(&gRest));
}

void baldur_cpu_touched(void)
{
    if (__atomic_load_n(&gLoad, __ATOMIC_RELAXED) == 2) (void)thread_wakeup(event_t(&gRest));
}

void baldur_cpu_moved(void)
{
    (void)__atomic_add_fetch(&gMoved, 1, __ATOMIC_RELAXED);
    if (__atomic_load_n(&gLoad, __ATOMIC_RELAXED) == 2 && __atomic_load_n(&gBoost, __ATOMIC_RELAXED)) (void)thread_wakeup(event_t(&gRest));
}

bool baldur_load_follows(void) { return !gLoadAb || gLoads.governed; }

uint32_t y700_gpu_percent(void) { return __atomic_load_n(&limits[1], __ATOMIC_RELAXED); }

void baldur_cpufreq_start(void)
{
    (void)PE_parse_boot_argn("baldur-cpu", &gPercent, sizeof(gPercent));
    if (!gPercent) return;
    if (gPercent > 100) gPercent = 100;
    uint32_t load = 0;
    (void)PE_parse_boot_argn("baldur-cpu-load", &load, sizeof(load));
    (void)PE_parse_boot_argn("baldur-cpu-ab", &gLoadAb, sizeof(gLoadAb));
    uint32_t boost = 0;
    (void)PE_parse_boot_argn("baldur-cpu-boost", &boost, sizeof(boost));
    gBoost = boost ? 1 : 0;
    gBoostOid.oid_parent = &sysctl__debug_children;
    gBoostOid.oid_number = OID_AUTO;
    gBoostOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gBoostOid.oid_name = "baldur_cpu_boost";
    gBoostOid.oid_handler = boostSysctl;
    gBoostOid.oid_fmt = "IU";
    gBoostOid.oid_descr = "BaldurCpuFreq: 1 the highest clocks allowed while a finger or pictures are there";
    gBoostOid.oid_version = SYSCTL_OID_VERSION;                // without it the kernel drops an OID2 entry: "unknown oid" (round 71)
    sysctl_register_oid(&gBoostOid);
    registerControls();
    gAsTouchedOid = gBoostOid;
    gAsTouchedOid.oid_link = {};
    gAsTouchedOid.oid_number = OID_AUTO;
    gAsTouchedOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gAsTouchedOid.oid_name = "baldur_cpu_as_touched";
    gAsTouchedOid.oid_handler = asTouchedSysctl;
    gAsTouchedOid.oid_descr = "BaldurCpu: 1: the clocks as with a finger on the glass, 2: and as with the boost";
    sysctl_register_oid(&gAsTouchedOid);
    uint32_t floors = 0;
    (void)PE_parse_boot_argn("baldur-cpu-floors", &floors, sizeof(floors));
    gFloors = floors > 2 ? 2 : floors;
    gFloorsOid.oid_parent = &sysctl__debug_children;
    gFloorsOid.oid_number = OID_AUTO;
    gFloorsOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gFloorsOid.oid_name = "baldur_cpu_floors";
    gFloorsOid.oid_handler = floorsSysctl;
    gFloorsOid.oid_fmt = "IU";
    gFloorsOid.oid_descr = "BaldurCpuFreq: the clocks kept however little there is to do: 0 as always, 1 lower, 2 hardly any";
    gFloorsOid.oid_version = SYSCTL_OID_VERSION;                // without it the kernel drops an OID2 entry: "unknown oid" (round 71)
    sysctl_register_oid(&gFloorsOid);
    gLoad = load > 2 ? 2 : load;
    if (gLoadAb && gLoadAb < 10) gLoadAb = 10;
    gLoadOid.oid_parent = &sysctl__debug_children;
    gLoadOid.oid_number = OID_AUTO;
    gLoadOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gLoadOid.oid_name = "baldur_cpu_load";
    gLoadOid.oid_handler = loadSysctl;
    gLoadOid.oid_fmt = "IU";
    gLoadOid.oid_descr = "BaldurCpuFreq: 0 the highest clock the temperature allows, 1 the same and count, 2 as much as the work needs";
    gLoadOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gLoadOid);
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
