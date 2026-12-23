// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (SM8850P) CPU clocks for macOS: the firmware leaves both clusters at a low level and nothing else in XNU raises it.
// SCMI performance protocol (0x13) to the power processor, as Linux does it on this tablet (live device tree: qcom,pdp-scmi, tx
// mailbox qcom,pdp0@19980000 channel 0, shared memory pdp-sram@81f08000 + 0x100). Addresses, message layout and temperature sensors
// as in UniXNU-iceland's IcelandCpuFreqProbe.cpp, which runs them on the same SoC; checked against this tablet's own tree.
// Cluster 0 takes the standard LEVEL_SET message; cluster 1 (cpu6-7, its own power processor) accepts that message without following it
// (m3-log17), so it gets its level through the fast channel the firmware describes, as Linux does. A cluster is raised only while its
// temperature sensors answer, gives levels back from 93 C (the chip's own limit is 105 C, the vendor's last one 115) and stays lower while the battery, which is what
// the hand on the back feels, is warm. With the panel off both clusters go to a third of the top, in Low Power Mode to about 2.2 GHz.
// Boot argument baldur-cpu: 0 off, 1 only read, otherwise the ceiling in percent of the top level (default 100).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" void baldur_cpufreq_start(void);
extern "C" int32_t iceland_soc_max_temp_deci(void);   // read by the GPU's clock policy
extern "C" int32_t iceland_battery_temp_deci(void) __attribute__((weak_import));
extern "C" void baldur_cpu_rest(bool on);              // the panel is off (true) or on
extern "C" volatile uint32_t iceland_pm_lpm;           // macOS's Low Power Mode (BaldurPlatform; else the GPU driver's stand-in, 0)
extern "C" processor_t cpu_to_processor(int cpu);
extern "C" processor_t thread_bind(processor_t processor);

namespace {

constexpr uint32_t kTx = 0x100;                          // request area in the shared memory
constexpr uint32_t kDoorbell = 0x104;                    // mailbox channel 0, command word
constexpr uint64_t kSensorBase[2] = {0x0c22a000, 0x0c22c000};   // tsens1: cpu0-5, tsens3: cpu6-7
constexpr uint32_t kSensors[2] = {12, 4};
constexpr int kNoTemp = -1000, kHot = 930, kCool = 880, kCold = 780, kVeryHot = 1000, kEmergency = 1040;   // 0.1 C
constexpr int kWarmBattery = 420, kHotBattery = 445;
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
    IOSleep(1500);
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
    uint32_t failures = 0, moves = 0, battery = 100;   // battery: percent of the top level its temperature allows
    bool rested = false;
    for (unsigned tick = 0;; ++tick) {
        if (tick % 8 == 0 && iceland_battery_temp_deci) {
            const int t = iceland_battery_temp_deci();
            if (t >= kHotBattery) battery = 55;
            else if (t >= kWarmBattery) battery = battery < 78 && t >= kHotBattery - 10 ? battery : 78;
            else if (t < kWarmBattery - 10) battery = 100;
        }
        const bool rest = __atomic_load_n(&gRest, __ATOMIC_ACQUIRE);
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
            lastTemp[d] = t;
            if (want == now[d]) continue;
            if (setLevel(d, want)) {
                now[d] = want;
                ++moves;
            } else if (++failures == 1) {
                IOLog("BALDUR Cpu: cluster %u refused level %u\n", d, want);
            }
        }
        rested = rest;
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
                  top[0], levelOf(1), top[1], now[1], lastTemp[0] / 10, lastTemp[0] % 10, lastTemp[1] / 10, lastTemp[1] % 10, cpu, mhz,
                  __atomic_load_n(&gMeasured, __ATOMIC_RELAXED), moves);
        }
        clock_interval_to_deadline(250, NSEC_PER_MSEC, &deadline);
        if (assert_wait_deadline(event_t(&gRest), THREAD_UNINT, deadline) == THREAD_WAITING) (void)thread_block(THREAD_CONTINUE_NULL);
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

void baldur_cpufreq_start(void)
{
    (void)PE_parse_boot_argn("baldur-cpu", &gPercent, sizeof(gPercent));
    if (!gPercent) return;
    if (gPercent > 100) gPercent = 100;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
