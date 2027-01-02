// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB323FU (SM8850P): the system cache's slices. Android switches them on when it starts; under macOS nobody did, so all traffic goes to the memory.
// Boot argument baldur-llcc: 0 or absent nothing at all, 1 only reads and logs them, 2 switches the processors' and the page tables' on, 3 the GPU's as
// well (IcelandGpuPower.cpp then puts the slice's number on the GPU's traffic). 4 what Linux switches on at its start, without the GPU's. They stay on until the next start. BaldurLlcc.h has the registers.
// baldur-llcc-island=1: the audio DSP's slice too, or alone. Needed before the chip's main supply may go off in a sleep (docs/baldur-sleep.md).
// Writes have to happen before the audio DSP runs: afterwards they end in an SError (yzddmr6, SM8750). BaldurDrivers starts it 8 s after macOS at the
// earliest; this here waits 2 s at most for the log and only reads when it is 5 s late. Whether Gunyah lets the writes through on this tablet is not
// known. If it does not, the tablet starts anew, and the last line of the log names the slice.
// Reads go through the kernel's probe first, which survives a refusal, but reads 64 bits at once; baldur-llcc-bare=1 leaves it out, should only that
// be refused.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "BaldurLlcc.h"

extern "C" void baldur_llcc_start(void);
extern "C" uint32_t baldur_llcc_gpu_slice(void);
extern "C" bool baldur_llcc_island(void);
extern "C" bool ml_memory_probe(vm_offset_t va);                // of our kernel (machine_routines.c)
extern "C" volatile uint32_t boot_log_state;                    // BootLog.c: 2 once lines reach the flash
extern "C" void boot_log_flush_now(void);

#define LOG(format, ...) IOLog("BALDUR Llcc: " format "\n", ##__VA_ARGS__)

namespace {

using namespace baldur_llcc;

uint32_t gLevel, gGpuSlice;
volatile bool gIslandReady;                                      // its slice is set up, read back after the writes
bool gIsland;                                                   // baldur-llcc-island: the sound processor's slice, whatever the level
volatile bool gFinished;
uint64_t gStart;

struct Registers {
    volatile uint32_t *base;
    uint32_t read(uint32_t at)
    {
        const uint32_t v = base[at / 4];
        __asm__ volatile("dsb ld" ::: "memory");
        return v;
    }
    void write(uint32_t at, uint32_t value)
    {
        base[at / 4] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void wait(uint32_t microseconds) { IODelay(microseconds); }
} gRegisters;

uint32_t milliseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - gStart, &ns);
    return uint32_t(ns / 1000000);
}

// One load in each page that is read later; the kernel goes on when the hypervisor refuses it.
bool readable(bool bare)
{
    if (bare) return true;
    const auto page = [](uint32_t at) {
        if (ml_memory_probe(reinterpret_cast<vm_offset_t>(gRegisters.base) + at)) return true;
        LOG("%#llx is refused (64 bits at once)", kView + at);
        return false;
    };
    bool all = page(fieldAt(kSlices[0].id, 0)) && page(switchAt(2)) && page(kVersion);
    for (const Slice &s : kSlices) all = all && page(controlAt(s.id));
    return all;
}

void tell(const char *when)
{
    for (const Slice &s : kSlices) {
        const uint32_t status = gRegisters.read(statusAt(s.id));
        LOG("%s: slice %u (%s): status %08x, %s; control %08x, set up as %08x %08x %08x %08x", when, s.id, s.name, status, isOn(status) ? "ON" : "off",
            gRegisters.read(controlAt(s.id)), gRegisters.read(fieldAt(s.id, 0)), gRegisters.read(fieldAt(s.id, 1)), gRegisters.read(fieldAt(s.id, 2)),
            gRegisters.read(fieldAt(s.id, 3)));
    }
    uint32_t v[kSwitches];
    for (uint32_t n = 0; n < kSwitches; ++n) v[n] = gRegisters.read(switchAt(n));
    LOG("%s: switches %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x", when, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]);
}

void switchOn(uint32_t banks)
{
    for (const Slice &s : kSlices) {
        if (!isWanted(s, gLevel, gIsland)) continue;
        LOG("writing slice %u (%s, %u KiB)", s.id, s.name, s.kib);
        boot_log_flush_now();                                   // on the flash before the first write: a refusal starts the tablet anew
        const Result r = activate(gRegisters, s, banks);
        switch (r.outcome) {
        case Outcome::on:
        case Outcome::wasOn:
            LOG("slice %u is ON%s: status %08x, before %08x, after %u us", s.id, r.outcome == Outcome::wasOn ? " already" : "", r.after, r.before, r.polls);
            if (s.id == kGpuSlice) gGpuSlice = s.id;
            break;
        case Outcome::setUp:
            LOG("slice %u is set up for its owner, who switches it on: status %08x", s.id, r.before);
            __atomic_store_n(&gIslandReady, true, __ATOMIC_RELEASE);
            break;
        case Outcome::inUse:
            LOG("slice %u is on already, somebody uses it: left alone, status %08x", s.id, r.before);
            break;
        case Outcome::notTaken:
            LOG("slice %u: %#x holds %08x and not %08x: writes have no effect here, no more of them", s.id, r.at, r.got, r.want);
            return;
        case Outcome::noAnswer:
            LOG("slice %u gives no answer: status %08x, before %08x, after %u us; no more writes", s.id, r.after, r.before, r.polls);
            return;
        }
    }
}

void worker(void *, wait_result_t)
{
    uint32_t bare = 0;
    (void)PE_parse_boot_argn("baldur-llcc-bare", &bare, sizeof bare);
    while (boot_log_state != 2 && milliseconds() < 2000) IOSleep(5);
    IODeviceMemory *memory = IODeviceMemory::withRange(kView, kViewBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(memory);
    gRegisters.base = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
    LOG("level %u%s at %u ms, the log is %s", gLevel, gIsland ? " and sound's island" : "", milliseconds(), boot_log_state == 2 ? "on the flash" : "not on the flash yet");
    boot_log_flush_now();
    const bool there = gRegisters.base && readable(bare != 0);
    if (there) {
        const uint32_t version = gRegisters.read(kVersion), status0 = gRegisters.read(kStatus0), banks = banksFrom(status0), now = milliseconds();
        LOG("version %08x, status %08x: %u banks said, %u used", version, status0, status0 >> 28, banks);
        tell("before");
        if (gLevel < 2 && !gIsland) LOG("only read, nothing written");
        else if (!banks) LOG("not the %u banks of the device tree: nothing written", kBanks);
        else if (now > 5000) LOG("%u ms after the start the audio DSP may run: nothing written", now);
        else switchOn(banks), tell("after");
    } else LOG("%s: nothing read, nothing written", gRegisters.base ? "not readable" : "could not be mapped");
    boot_log_flush_now();
    __atomic_store_n(&gFinished, true, __ATOMIC_RELEASE);
    if (there) {                                                // the DSP, the codecs and the camera have started by then: did anybody change them?
        IOSleep(90000);
        if (readable(false)) tell("90 s later");
    }
    (void)thread_terminate(current_thread());
}

}  // namespace

// Before the GPU's bring-up, which asks for its slice.
void baldur_llcc_start(void)
{
    uint32_t level = 0, island = 0;
    if (gStart) return;
    (void)PE_parse_boot_argn("baldur-llcc", &level, sizeof level);
    (void)PE_parse_boot_argn("baldur-llcc-island", &island, sizeof island);
    if (level > 4) LOG("there is no level %u: nothing done", level), level = 0;
    if (!level && !island) return;
    gStart = mach_absolute_time();
    gLevel = level;
    gIsland = island != 0;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else gLevel = 0, gIsland = false;
}

// The number the GPU's traffic has to carry, 0 for none. In a thread only: the slices are ready long before the GPU's registers are, but this waits
// for them, 3 s at most.
uint32_t baldur_llcc_gpu_slice(void)
{
    if (gLevel < 3) return 0;
    for (unsigned n = 0; n < 600 && !__atomic_load_n(&gFinished, __ATOMIC_ACQUIRE); ++n) IOSleep(5);
    return __atomic_load_n(&gFinished, __ATOMIC_ACQUIRE) ? gGpuSlice : 0;
}
// For the sleep, any core: whether the main supply may go as far as the cache is concerned.
bool baldur_llcc_island(void) { return __atomic_load_n(&gIslandReady, __ATOMIC_ACQUIRE); }
