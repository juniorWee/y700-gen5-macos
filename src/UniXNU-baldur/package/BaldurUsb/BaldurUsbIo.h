// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Register windows. Every access is one plain ldr or str of a word (the hypervisor decodes nothing else where it emulates a block), every
// write is followed by a barrier, every wait ends. tests/usb_model.cpp replaces the four functions below with a model of the hardware.
#include <stdint.h>

#ifdef BALDUR_USB_MODEL
#include <stdio.h>
uintptr_t usb_map(uint64_t pa, uint32_t bytes);
uint32_t ld32(uintptr_t at);
void st32(uintptr_t at, uint32_t value);
void usb_pause(uint32_t us);
void usb_flush(void);
#define usb_log(format, ...) printf("  | " format "\n", ##__VA_ARGS__)
#else
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#define usb_log(format, ...) IOLog("BALDUR Usb: " format "\n", ##__VA_ARGS__)
extern "C" void boot_log_flush_now(void) __attribute__((weak_import));  // the log so far, to flash
#endif

namespace {

#ifndef BALDUR_USB_MODEL
uintptr_t usb_map(uint64_t pa, uint32_t bytes)      // for the life of the system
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

void usb_pause(uint32_t us)
{
    if (us >= 1000) IOSleep((us + 999) / 1000);
    else IODelay(us);
}

inline void usb_flush(void)
{
    if (&boot_log_flush_now) boot_log_flush_now();
}
#endif

struct Window {
    uintptr_t va;

    bool open(uint64_t pa, uint32_t bytes)
    {
        if (!va) va = usb_map(pa, bytes);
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
            usb_pause(stepUs);
        }
        return (get(at) & bits) == value;
    }
};

}  // namespace
