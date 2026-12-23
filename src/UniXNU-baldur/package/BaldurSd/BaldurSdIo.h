// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Register windows, time and cache care. Every wait in this driver ends. tests/sd_model.h replaces what the kernel gives with a model of the
// hardware and its own clock.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef BALDUR_SD_MODEL
#include <stdio.h>
extern bool sd_model_quiet;
#define sd_log(format, ...) do {if (!sd_model_quiet) printf("  | " format "\n", ##__VA_ARGS__);} while (0)
uintptr_t sd_map(uint64_t pa, uint32_t bytes);
uint32_t ld32(uintptr_t at);
uint16_t ld16(uintptr_t at);
uint8_t ld8(uintptr_t at);
void st32(uintptr_t at, uint32_t value);
void st16(uintptr_t at, uint16_t value);
void st8(uintptr_t at, uint8_t value);
void sd_pause(uint32_t us);
uint64_t sd_now(void);                                  // microseconds
void sd_care(const void *from, size_t bytes);           // written back and thrown out of the caches
inline void sd_flush_log(void) {}
#else
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#define sd_log(format, ...) IOLog("BALDUR Sd: " format "\n", ##__VA_ARGS__)
extern "C" void boot_log_flush_now(void) __attribute__((weak_import));  // the log so far, to flash
#endif

namespace {

#ifndef BALDUR_SD_MODEL
uintptr_t sd_map(uint64_t pa, uint32_t bytes)           // for the life of the system
{
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return map ? static_cast<uintptr_t>(map->getVirtualAddress()) : 0;
}

// One plain load or store of the register's own size, a barrier after every store.
inline uint32_t ld32(uintptr_t at)
{
    uint32_t value;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(value) : "r"(at) : "memory");
    return value;
}
inline uint16_t ld16(uintptr_t at)
{
    uint32_t value;
    __asm__ volatile("ldrh %w0, [%1]" : "=r"(value) : "r"(at) : "memory");
    return uint16_t(value);
}
inline uint8_t ld8(uintptr_t at)
{
    uint32_t value;
    __asm__ volatile("ldrb %w0, [%1]" : "=r"(value) : "r"(at) : "memory");
    return uint8_t(value);
}
inline void st32(uintptr_t at, uint32_t value) {__asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(value), "r"(at) : "memory");}
inline void st16(uintptr_t at, uint16_t value) {__asm__ volatile("strh %w0, [%1]\n dsb sy" : : "r"(uint32_t(value)), "r"(at) : "memory");}
inline void st8(uintptr_t at, uint8_t value) {__asm__ volatile("strb %w0, [%1]\n dsb sy" : : "r"(uint32_t(value)), "r"(at) : "memory");}

void sd_pause(uint32_t us)                              // IODelay gives the processor away when the time is worth it
{
    if (us >= 2000) IOSleep((us + 999) / 1000);
    else IODelay(us);
}

uint64_t sd_now(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

// The controller is coherent (dma-coherent, and its translation says cached and shared). This is for the case that it is not.
void sd_care(const void *from, size_t bytes)
{
    const uintptr_t start = reinterpret_cast<uintptr_t>(from) & ~uintptr_t(63), end = reinterpret_cast<uintptr_t>(from) + bytes;
    for (uintptr_t at = start; at < end; at += 64) __asm__ volatile("dc civac, %0" : : "r"(at) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
}

inline void sd_flush_log(void)
{
    if (&boot_log_flush_now) boot_log_flush_now();
}
#endif

struct Window {
    uintptr_t va;

    bool open(uint64_t pa, uint32_t bytes)
    {
        if (!va) va = sd_map(pa, bytes);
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
            sd_pause(stepUs);
        }
        return (get(at) & bits) == value;
    }
};

// Longer steps the longer something takes.
struct Patience {
    uint64_t begin = sd_now(), limit;
    explicit Patience(uint64_t us) : limit(us) {}
    uint64_t spent() const {return sd_now() - begin;}
    bool step() const                                   // false: the time is over
    {
        const uint64_t us = spent();
        if (us >= limit) return false;
        sd_pause(us < 200 ? 10 : us < 5000 ? 50 : us < 100000 ? 250 : 1000);
        return true;
    }
};

}  // namespace
