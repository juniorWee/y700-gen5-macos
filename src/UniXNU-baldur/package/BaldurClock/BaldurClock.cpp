// SPDX-License-Identifier: BSD-2-Clause-Patent
// Date and time for the TB323FU at boot. See ClockMath.h for what the hardware keeps and why the offset is not a constant.
//
// Boot argument baldur-clock:
//   0 or absent  nothing at all: no hook, no register access, the calendar starts at the kernel's build date as before
//   1            look only: a thread reads the counter and Android's stored offset late in the boot and logs what it would do
//   2            first step, when the kernel sets up its calendar (IOKitInitializeTime, before any process): counter + the offset that
//                the image was built with or that baldur-clock-offset gives. Second step, from the thread and still before launchd in
//                the usual order: the offset that Android stored in its persist partition; the calendar only ever moves forward
// Boot argument baldur-clock-offset=<seconds>: UTC seconds at counter 0 (package/BaldurClock/measure.py prints it). It wins over
// every other source.
//
// The PMIC is never written. The counter is read through the observer channel of our own execution environment, which cannot write,
// one command at a time with the other drivers' (package/BaldurQcom/PmicBus.h). When macOS sets the time (network time, System Settings) the
// new offset is kept in memory only.
//
// Registering the hooks from a static initialiser follows the sheng board's BoardClock.cpp; the register facts are in UPSTREAM.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurClockInput.h"       // written by scripts/build-baldur-clock.py from local/clock/rtc-offset.json
#include "ClockMath.h"
#include "Ext4Lite.h"
#include "PmicBus.h"

extern "C" {
// UniXNU drivers/ArmDTPlatform: read returns 0 with the seconds since 1970; the platform never starts before the kernel's build date.
void armdt_platform_clock_register(int (*read)(uint64_t *seconds), void (*set)(uint64_t seconds)) __attribute__((weak_import));
// NativeUfs.cpp: 1 on success, 4096-byte blocks, absolute block numbers.
int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks) __attribute__((weak_import));
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *destination) __attribute__((weak_import));
void baldur_clock_start(void);
}

namespace {

// live.dts arbiter@c400000 "core", "chnl_map", "obsrvr" and its bus 0, spmi@c426000 "chnl_owner".
constexpr uint64_t kCore = 0x0c400000ull, kMap = 0x0c403000ull, kOwner = 0x0c42a000ull, kObserver = 0x0c4c0000ull;
constexpr uint64_t kCoreSize = 0x3000, kMapSize = 0x8000, kOwnerSize = 0x8000;
constexpr uint64_t kObserverSize = 0x40000;                             // the part of execution environment 0, ours (qcom,ee = 0)
constexpr uint32_t kObserverStride = 0x20;
constexpr uint32_t kRtcPeripheral = 0x061;                              // SID 0 (pmk8850@0), rtc@6100
constexpr uint8_t kRtcType = 0x04, kRtcControl = 0x46, kRtcCounter = 0x48;
constexpr uint32_t kRtcRunning = 0x80;
constexpr int64_t kStepMs = 2000;                                       // Android's own offset is only good to a second or so

struct Window {
    IOMemoryMap *map;
    volatile uint32_t *va;
    bool open(uint64_t base, uint64_t size)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        va = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        return va != nullptr;
    }
};

Window gCore, gMap, gOwner, gObserver;
uint32_t gVersion, gPeripherals, gChannelOwner;
int gChannel = -1, gOpenResult = 1;                                     // 1: not tried
uint32_t gLevel;
int64_t gKeptOffsetMs;                                                  // from the last time macOS (or the second step) set the clock
bool gOwnStep;
volatile uint8_t gBusy;
uint32_t gStarted, gReadsLogged, gSetsLogged;

// The callers are the calendar set-up, settimeofday and our thread: rare and short. None of them may sleep on another for long.
bool enter()
{
    for (unsigned i = 0; i < 5000; ++i) {
        if (!__atomic_test_and_set(&gBusy, __ATOMIC_ACQUIRE)) return true;
        IODelay(10);
    }
    return false;
}
void leave() {__atomic_clear(&gBusy, __ATOMIC_RELEASE);}

int openArbiter()
{
    if (gOpenResult != 1) return gOpenResult;
    gOpenResult = -12;
    if (!gCore.open(kCore, kCoreSize) || !gMap.open(kMap, kMapSize) || !gOwner.open(kOwner, kOwnerSize) ||
        !gObserver.open(kObserver, kObserverSize)) return gOpenResult;
    gVersion = gCore.va[0];
    gPeripherals = gCore.va[1] & 0x1fff;                                // of bus 0, whose channels come first
    gOpenResult = -13;                                                  // not the version 8 layout that these addresses belong to
    if (gVersion < 0x80000000u || gVersion >= 0x90000000u || !gPeripherals || gPeripherals > kMapSize / 4 ||
        gPeripherals * kObserverStride > kObserverSize) return gOpenResult;
    for (uint32_t i = 0; i < gPeripherals; ++i) {
        const uint32_t entry = gMap.va[i];
        if (!entry || (entry & 0x1fff) != kRtcPeripheral) continue;
        const uint32_t owner = gOwner.va[i] & 7;
        if (gChannel < 0 || !owner) {
            gChannel = static_cast<int>(i);
            gChannelOwner = owner;
        }
    }
    gOpenResult = gChannel < 0 ? -19 : 0;
    return gOpenResult;
}

// One to four bytes of the RTC, least significant first.
int observe(uint8_t reg, unsigned bytes, uint32_t *value)
{
    struct Channel {
        volatile uint32_t *va;
        uint32_t get(uint32_t at) const {return va[at / 4];}
        void put(uint32_t at, uint32_t put) const
        {
            va[at / 4] = put;
            __asm__ volatile("dsb sy" ::: "memory");
        }
        static void microsecond() {IODelay(1);}
    };
    const baldur_pmic::Answer answer = baldur_pmic::exchange(Channel{gObserver.va + static_cast<uint32_t>(gChannel) * kObserverStride / 4},
                                                             baldur_pmic::read(reg, bytes));
    if (!answer.ok()) return answer.status & baldur_pmic::Done ? -5 : -110;
    *value = bytes >= 4 ? answer.data : answer.data & ((1u << (8 * bytes)) - 1);
    return 0;
}

int readCounter(uint32_t *counter)
{
    int result = openArbiter();
    uint32_t control = 0, previous = 0, next = 0;
    if (!result) result = observe(kRtcControl, 1, &control);
    if (result) return result;
    if (!(control & kRtcRunning)) return -61;
    result = observe(kRtcCounter, 4, &previous);
    for (unsigned i = 0; i < 4 && !result; ++i) {                       // the four bytes are not latched: two reads must agree
        result = observe(kRtcCounter, 4, &next);
        if (!result && next - previous <= 1) {
            *counter = next;
            return 0;
        }
        previous = next;
    }
    return result ? result : -11;
}

struct Text {char bytes[24];};
// "2026-12-22 08:36:51" (UTC)
Text calendarText(int64_t utcMs)
{
    Text text = {"?"};
    if (utcMs < 0) return text;
    const uint64_t seconds = static_cast<uint64_t>(utcMs) / 1000, days = seconds / 86400, rest = seconds % 86400;
    const uint64_t shifted = days + 719468, era = shifted / 146097, doe = shifted % 146097;
    const uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const uint64_t mp = (5 * doy + 2) / 153, day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    snprintf(text.bytes, sizeof text.bytes, "%04u-%02u-%02u %02u:%02u:%02u", static_cast<unsigned>(yoe + era * 400 + (month <= 2)) % 10000,
             static_cast<unsigned>(month), static_cast<unsigned>(day), static_cast<unsigned>(rest / 3600),
             static_cast<unsigned>(rest / 60 % 60), static_cast<unsigned>(rest % 60));
    return text;
}

bool argumentSample(baldur_clock_sample *sample)
{
    int64_t seconds = 0;
    if (!PE_parse_boot_argn("baldur-clock-offset", &seconds, sizeof seconds) || seconds <= 0 || seconds > kBaldurClockLatestMs / 1000) return false;
    *sample = {seconds * 1000, 0};
    return true;
}

// The time without the flash: what macOS set since, the boot argument, or the offset of the image.
int64_t earlyTime(uint32_t counter, const char **source)
{
    int64_t now = 0;
    baldur_clock_sample sample = {};
    if (gKeptOffsetMs) {
        *source = "set in this boot";
        return static_cast<int64_t>(counter) * 1000 + gKeptOffsetMs;
    }
    if (argumentSample(&sample) && baldur_clock_evaluate(&sample, counter, &now)) {
        *source = "baldur-clock-offset";
        return now;
    }
    sample = {BALDUR_CLOCK_INPUT_OFFSET_MS, BALDUR_CLOCK_INPUT_LEARNED_MS};
    const int state = baldur_clock_evaluate(&sample, counter, &now);
    *source = state == BALDUR_CLOCK_RESTARTED ? "image offset, but the counter restarted since" : state ? "image offset" : "none";
    return state ? now : 0;
}

// For the kernel, when it sets up its calendar and at a wake.
int readHook(uint64_t *seconds)
{
    if (!seconds) return 1;
    const bool log = __atomic_fetch_add(&gReadsLogged, 1u, __ATOMIC_RELAXED) < 3;
    if (log && gOpenResult == 1) printf("BALDUR Clock: the kernel asks for the time; reading pmk8850 rtc@6100 through 0x%llx\n", kObserver);
    if (!enter()) return 1;
    uint32_t counter = 0;
    const char *source = "none";
    const int result = readCounter(&counter);
    const int64_t now = result ? 0 : earlyTime(counter, &source);
    leave();
    if (log) printf("BALDUR Clock: early: result %d counter %u -> %s UTC (%s)\n", result, counter, now ? calendarText(now).bytes : "no time", source);
    if (result || !now) return 1;
    *seconds = static_cast<uint64_t>(now) / 1000;
    return 0;
}

// The system set the calendar. Nothing is written to the PMIC.
void setHook(uint64_t seconds)
{
    if (!enter()) return;
    uint32_t counter = 0;
    const char *source = "none";
    const int result = readCounter(&counter);
    const int64_t wanted = static_cast<int64_t>(seconds) * 1000, ours = result ? 0 : earlyTime(counter, &source);
    if (!result) gKeptOffsetMs = wanted - static_cast<int64_t>(counter) * 1000;
    const bool own = __atomic_load_n(&gOwnStep, __ATOMIC_ACQUIRE);
    leave();
    if (own || __atomic_fetch_add(&gSetsLogged, 1u, __ATOMIC_RELAXED) >= 6) return;
    IOLog("BALDUR Clock: macOS set the time to %s UTC, %lld ms from ours (%s; result %d counter %u); kept in memory only\n",
          calendarText(wanted).bytes, ours ? wanted - ours : 0, source, result, counter);
}

struct Persist {uint32_t lun; uint64_t first, blocks;};
int readPersistBlock(void *context, uint64_t block, uint8_t *destination)
{
    const Persist *persist = static_cast<const Persist *>(context);
    return block < persist->blocks ? native_ufs_part_read(persist->lun, persist->first + block, 1, destination) : 0;
}

// Android's time_daemon keeps wall time minus counter, in ms, in /time/ats_2 of the persist partition.
bool androidSample(baldur_clock_sample *sample)
{
    if (!&native_ufs_part_find || !&native_ufs_part_read) {
        IOLog("BALDUR Clock: no UFS driver to read Android's offset with\n");
        return false;
    }
    Persist persist = {};
    uint8_t *buffer = static_cast<uint8_t *>(IOMalloc(E4_BLOCK));
    if (!buffer) return false;
    e4_volume volume = {};
    volume.read = readPersistBlock;
    volume.context = &persist;
    volume.buffer = buffer;
    uint8_t bytes[8] = {};
    uint32_t mtime = 0;
    IOLog("BALDUR Clock: reading Android's offset (persist: /time/ats_2)\n");
    int result = native_ufs_part_find("persist", &persist.lun, &persist.first, &persist.blocks) == 1 ? 0 : -19;
    if (!result) {
        volume.blocks = persist.blocks;
        result = e4_read_file(&volume, "time", "ats_2", bytes, sizeof bytes, &mtime);
    }
    IOFree(buffer, E4_BLOCK);
    sample->offset_ms = static_cast<int64_t>(e4_u32(bytes) | static_cast<uint64_t>(e4_u32(bytes + 4)) << 32);
    sample->learned_ms = static_cast<int64_t>(mtime) * 1000;
    IOLog("BALDUR Clock: persist lun %u block %llu+%llu: result %d offset %lld ms, stored %s UTC%s\n", persist.lun, persist.first, persist.blocks, result,
          sample->offset_ms, calendarText(sample->learned_ms).bytes, volume.dirty ? "; the volume was not unmounted cleanly, it may be older than Android knew" : "");
    return !result;
}

void worker(void *, wait_result_t)
{
    IOLog("BALDUR Clock: level %u; reading pmk8850 rtc@6100 through the arbiter's observer channels at 0x%llx\n", gLevel, kObserver);
    uint32_t counter = 0, type = 0;
    int result = enter() ? readCounter(&counter) : -16;
    if (result != -16) {
        if (!result) (void)observe(kRtcType, 2, &type);
        leave();
    }
    IOLog("BALDUR Clock: arbiter %08x, %u peripherals, rtc channel %d owner %u, type %04x: result %d counter %u\n", gVersion, gPeripherals, gChannel,
          gChannelOwner, type, result, counter);
    if (result) {
        IOLog("BALDUR Clock: no counter, the calendar stays as it is\n");
        thread_terminate(current_thread());
        return;
    }

    struct {const char *name; baldur_clock_sample sample; bool present;} source[3] = {};
    source[0].name = "baldur-clock-offset";
    source[0].present = argumentSample(&source[0].sample);
    source[1].name = "image";
    source[1].sample = {BALDUR_CLOCK_INPUT_OFFSET_MS, BALDUR_CLOCK_INPUT_LEARNED_MS};
    source[1].present = BALDUR_CLOCK_INPUT_OFFSET_MS > 0;
    source[2].name = "Android";
    source[2].present = androidSample(&source[2].sample);

    if (enter()) {                                                      // reading the flash took a while
        (void)readCounter(&counter);
        leave();
    }
    int64_t best = 0;
    const char *from = "";
    for (const auto &s : source) {
        if (!s.present) continue;
        int64_t now = 0;
        const int state = baldur_clock_evaluate(&s.sample, counter, &now);
        IOLog("BALDUR Clock: %s: offset %lld ms -> %s UTC%s\n", s.name, s.sample.offset_ms, state ? calendarText(now).bytes : "not believable",
              state == BALDUR_CLOCK_RESTARTED ? " at the earliest: the counter restarted since" : "");
        if (now > best) {
            best = now;
            from = s.name;
        }
        if (state && &s == &source[0]) break;                           // the argument wins
    }

    clock_sec_t seconds = 0;
    clock_usec_t micros = 0;
    clock_get_calendar_microtime(&seconds, &micros);
    const int64_t calendar = static_cast<int64_t>(seconds) * 1000 + micros / 1000, behind = best - calendar;
    if (!best) {
        IOLog("BALDUR Clock: no offset gives a believable time, the calendar stays at %s UTC\n", calendarText(calendar).bytes);
    } else if (behind < kStepMs) {
        IOLog("BALDUR Clock: calendar %s UTC is %lld ms ahead of \"%s\": left alone\n", calendarText(calendar).bytes, -behind, from);
    } else if (gLevel < 2) {
        IOLog("BALDUR Clock: calendar %s UTC is %lld s behind \"%s\"; level 1 changes nothing\n", calendarText(calendar).bytes, behind / 1000, from);
    } else {
        IOLog("BALDUR Clock: moving the calendar from %s UTC forward by %lld s to \"%s\"\n", calendarText(calendar).bytes, behind / 1000, from);
        __atomic_store_n(&gOwnStep, true, __ATOMIC_RELEASE);
        clock_set_calendar_microtime(static_cast<clock_sec_t>(best / 1000), static_cast<clock_usec_t>(best % 1000 * 1000));
        __atomic_store_n(&gOwnStep, false, __ATOMIC_RELEASE);
        clock_get_calendar_microtime(&seconds, &micros);
        IOLog("BALDUR Clock: the calendar is now %s UTC\n", calendarText(static_cast<int64_t>(seconds) * 1000).bytes);
    }
    thread_terminate(current_thread());
}

// Runs with the kernel's other static initialisers, before the kernel reads the time. No register is touched here.
struct Registration {
    Registration()
    {
        if (!PE_parse_boot_argn("baldur-clock", &gLevel, sizeof gLevel)) gLevel = 0;
        if (gLevel >= 2 && &armdt_platform_clock_register) armdt_platform_clock_register(readHook, setHook);
    }
} gRegistration;

}  // namespace

extern "C" void baldur_clock_start(void)
{
    if (!gLevel || __atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    const kern_return_t result = kernel_thread_start(worker, nullptr, &thread);
    if (result == KERN_SUCCESS) thread_deallocate(thread);
    else IOLog("BALDUR Clock: no thread (%d)\n", result);
}
