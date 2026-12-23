// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Register windows and time. Every wait ends. tests/dp_model.cpp replaces the functions below with a model of the hardware.
// (The pattern is package/BaldurUsb/BaldurUsbIo.h's.)
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef BALDUR_DP_MODEL
#include <stdio.h>
#include <stdlib.h>
uintptr_t dp_map(uint64_t pa, uint32_t bytes);
uint32_t ld32(uintptr_t at);
void st32(uintptr_t at, uint32_t value);
void dp_pause(uint32_t us);
uint64_t dp_ms(void);
void dp_flush(void);
void dp_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
#else
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#define dp_log(format, ...) IOLog("BALDUR Dp: " format "\n", ##__VA_ARGS__)
extern "C" void boot_log_flush_now(void) __attribute__((weak_import));  // the log so far, to flash
#endif

namespace {

#ifndef BALDUR_DP_MODEL
uintptr_t dp_map(uint64_t pa, uint32_t bytes)       // for the life of the system
{
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return map ? static_cast<uintptr_t>(map->getVirtualAddress()) : 0;
}

inline uint32_t ld32(uintptr_t at)
{
    uint32_t value;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(value) : "r"(at) : "memory");
    return value;
}

inline void st32(uintptr_t at, uint32_t value) {__asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(value), "r"(at) : "memory");}

void dp_pause(uint32_t us)
{
    if (us >= 1000) IOSleep((us + 999) / 1000);
    else IODelay(us);
}

uint64_t dp_ms(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

inline void dp_flush(void)
{
    if (&boot_log_flush_now) boot_log_flush_now();
}
#endif

// Before the first access to something that may be without clock: when the machine stops there, this is the last line of the log.
inline void next(const char *what)
{
    dp_log("next: %s", what);
    dp_flush();
}

struct Window {
    uintptr_t va;

    bool open(uint64_t pa, uint32_t bytes)
    {
        if (!va) va = dp_map(pa, bytes);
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
            dp_pause(stepUs);
        }
        return (get(at) & bits) == value;
    }
};

// What was found in a register before the first write to it, to put it back later.
template <unsigned N>
struct Journal {
    struct Entry {const Window *window; uint32_t at, value;} entry[N];
    unsigned count, lost;

    void put(const Window &window, uint32_t at, uint32_t value)
    {
        unsigned i = 0;
        while (i < count && !(entry[i].window == &window && entry[i].at == at)) ++i;
        if (i == count) {
            if (count == N) {
                if (!lost++) dp_log("journal is full, a register is left alone");
                return;
            }
            entry[count++] = {&window, at, window.get(at)};
        }
        window.put(at, value);
    }
    void change(const Window &window, uint32_t at, uint32_t bits, uint32_t value) {put(window, at, (window.get(at) & ~bits) | value);}
    // Newest first, the entries of one window; write: false forgets them only (the block has lost its clock).
    unsigned undo(const Window &window, bool write, uint32_t from = 0, uint32_t bytes = 0xffffffffu)
    {
        unsigned done = 0;
        for (unsigned i = count; i-- > 0;) {
            if (entry[i].window != &window || entry[i].at < from || entry[i].at - from >= bytes) continue;
            if (write) window.put(entry[i].at, entry[i].value);
            for (unsigned k = i; k + 1 < count; ++k) entry[k] = entry[k + 1];
            --count;
            ++done;
        }
        return done;
    }
};

}  // namespace
