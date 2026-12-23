// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Register windows, time and memory. Every wait ends. tests/camera_model.cpp replaces the functions below with a model of the hardware.
// (The pattern is package/BaldurDp/BaldurDpIo.h's.)
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef BALDUR_CAMERA_MODEL
#include <stdio.h>
#include <stdlib.h>
uintptr_t camera_map(uint64_t pa, uint32_t bytes);
uint32_t ld32(uintptr_t at);
void st32(uintptr_t at, uint32_t value);
void camera_pause(uint32_t us);                 // others may run meanwhile
void camera_spin(uint32_t ns);                  // short, for the hand-driven bus
uint64_t camera_us(void);
uint64_t camera_ticks(void);                    // what programs call mach_absolute_time()
void camera_flush(void);
void camera_fresh(const void *at, size_t bytes);    // out of the caches, both ways
void *camera_buffer(size_t bytes);
void camera_buffer_free(void *at, size_t bytes);
void camera_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
#else
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#define camera_log(format, ...) IOLog("BALDUR Camera: " format "\n", ##__VA_ARGS__)
extern "C" void boot_log_flush_now(void) __attribute__((weak_import));  // the log so far, to flash
#endif

namespace {

#ifndef BALDUR_CAMERA_MODEL
uintptr_t camera_map(uint64_t pa, uint32_t bytes)   // for the life of the system
{
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return map ? static_cast<uintptr_t>(map->getVirtualAddress()) : 0;
}

// One plain load or store each: the hypervisor emulates the SMMU's registers and cannot take apart any other form.
inline uint32_t ld32(uintptr_t at)
{
    uint32_t value;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(value) : "r"(at) : "memory");
    return value;
}

inline void st32(uintptr_t at, uint32_t value) {__asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(value), "r"(at) : "memory");}

inline void camera_pause(uint32_t us) {delay_for_interval(us, 1000);}   // sleeps, unless it is only for a few microseconds
inline uint64_t camera_ticks(void) {return mach_absolute_time();}

inline void camera_spin(uint32_t ns)
{
    uint64_t length = 0;
    nanoseconds_to_absolutetime(ns, &length);
    const uint64_t end = mach_absolute_time() + length;
    while (mach_absolute_time() < end) {}
}

inline uint64_t camera_us(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

inline void camera_flush(void)
{
    if (&boot_log_flush_now) boot_log_flush_now();
}

inline void camera_fresh(const void *at, size_t bytes)
{
    const uintptr_t end = reinterpret_cast<uintptr_t>(at) + bytes;
    for (uintptr_t line = reinterpret_cast<uintptr_t>(at) & ~uintptr_t(63); line < end; line += 64) __asm__ volatile("dc civac, %0" : : "r"(line) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

inline void *camera_buffer(size_t bytes) {return IOMallocData(bytes);}
inline void camera_buffer_free(void *at, size_t bytes) {IOFreeData(at, bytes);}
#endif

// Every step is in the log until a camera has given its first frame; after that only what goes wrong and one summary for each use.
bool gCareful = true;
#define camera_detail(...) do {if (gCareful) camera_log(__VA_ARGS__);} while (0)

// Before the first access to something that may be without clock: when the machine stops there, this is the last line of the log.
inline void next(const char *what)
{
    if (!gCareful) return;
    camera_log("next: %s", what);
    camera_flush();
}

inline uint32_t msSince(uint64_t us) {return uint32_t((camera_us() - us) / 1000);}

struct Window {
    uintptr_t va;

    bool open(uint64_t pa, uint32_t bytes)
    {
        if (!va) va = camera_map(pa, bytes);
        return va != 0;
    }
    uint32_t get(uint32_t at) const {return ld32(va + at);}
    void put(uint32_t at, uint32_t value) const {st32(va + at, value);}
    void change(uint32_t at, uint32_t bits, uint32_t value) const {put(at, (get(at) & ~bits) | value);}
    void set(uint32_t at, uint32_t bits) const {change(at, 0, bits);}
    void clear(uint32_t at, uint32_t bits) const {change(at, bits, 0);}
    bool wait(uint32_t at, uint32_t bits, uint32_t value, uint32_t limitUs, uint32_t stepUs) const
    {
        for (uint32_t spent = 0; spent < limitUs; spent += stepUs) {
            if ((get(at) & bits) == value) return true;
            camera_pause(stepUs);
        }
        return (get(at) & bits) == value;
    }
};

}  // namespace
