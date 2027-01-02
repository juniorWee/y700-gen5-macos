// SPDX-License-Identifier: BSD-2-Clause-Patent
// The platform power functions of BALDUR (Lenovo Legion Y700 Gen 5, TB323FU, SM8850P) under macOS 27.3. Shared by the files of this
// package only; the symbols other drivers may use are the extern "C" ones at the end.
#pragma once
#include "../BaldurQcom/PlainIo.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#define BP_LOG(format, ...) IOLog("BALDUR Platform: " format "\n", ##__VA_ARGS__)

static inline uint64_t baldur_platform_ms(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000u;
}

static inline bool baldur_platform_thread(void (*body)(void *, wait_result_t), const char *name)
{
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(body, nullptr, &thread) != KERN_SUCCESS) {
        BP_LOG("no thread %s", name);
        return false;
    }
    thread_set_thread_name(thread, name);
    thread_deallocate(thread);
    return true;
}

// A register block or a piece of shared memory, mapped uncached. Every access is an aligned 32-bit one.
struct BaldurPlatformWindow {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *va = nullptr;

    bool open(uint64_t base, uint64_t size)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(memory);
        va = map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) : nullptr;
        return va != nullptr;
    }
    void close()
    {
        va = nullptr;
        OSSafeReleaseNULL(map);
    }
    uint32_t rd(uint64_t at) const { return baldur_io::load32(reinterpret_cast<uintptr_t>(va + at)); }
    void wr(uint64_t at, uint32_t value) const { baldur_io::store32(reinterpret_cast<uintptr_t>(va + at), value); }
};

// A block of a power chip, for package/BaldurQcom/PmicBus.h: its channel in a window of the arbiter.
struct BaldurPmicChannel {
    const BaldurPlatformWindow &window;
    uint32_t block;
    uint32_t get(uint32_t at) const {return window.rd(block + at);}
    void put(uint32_t at, uint32_t value) const {window.wr(block + at, value);}
    static void microsecond() {IODelay(1);}
};

// What BaldurBattery.cpp read from the battery manager, for BaldurSmartBattery.cpp to publish.
struct BaldurBatterySnapshot {
    bool present, external, externalKnown, charging, statusKnown, full, critical, temperatureKnown;
    int32_t percent, voltageMv, currentMa;              // current: positive while the battery takes charge
    int32_t temperatureCenti;                           // hundredths of a degree Celsius
    int32_t cycles, healthPercent, designMah, fullMah, remainingMah;
    int32_t toEmptyMin, toFullMin;                      // -1: unknown
    uint32_t adapterFamily;
    int32_t adapterMv, adapterMa, adapterWatts;         // what the charger offers
    int32_t inputMv, inputMa;                           // what comes in now; 0: not known
    bool limitKnown, held, holdWanted;                  // the charge limit (baldur-charge=2); held: the battery rests at it
    int32_t limit;                                      // 0: none, else what the firmware was told
    const char *limitState;
};
bool baldur_platform_smart_battery_publish(const BaldurBatterySnapshot &snapshot);

// The charge limit (BaldurCharge.h). Everything here only notes a wish; the battery's thread acts on it.
bool baldur_charge_ask(uint32_t percent, uint8_t policy, const char *who);     // 0 (none) or 55 to 100; false: no such limit
void baldur_charge_asked(uint8_t *percent, uint8_t *policy);
bool baldur_charge_hold(bool on);                                              // rest at the present charge; false: not with this boot argument
bool baldur_charge_fallback(uint32_t percent, const char *who);                // the limit while macOS asks for none (boot argument, sysctl); 0: none
bool baldur_platform_smc_publish(void);                                        // BaldurSmc.cpp
extern "C" void baldur_charge_early(void);                                     // package/BaldurDrivers, before user space

// Runs the deferred constructors of a file whose IOKit classes have Apple's names, unless one of these names is taken already.
bool baldur_platform_late_classes(const char *const *names, unsigned count, void (*constructors)(void));

// One function each. level: 1 looks and logs, 2 works (see docs/baldur-platform.md); never called with 0.
void baldur_platform_poweroff(uint32_t level);
bool baldur_platform_leaving(void);       // a restart or power off has begun: seconds are left
bool baldur_platform_ending(void);        // the same from its first word on, while the programs are still being ended
struct BaldurBatteryWeight {int32_t uah, mv, ma, full;};             // charge left, voltage, current (positive: taken out), what it calls full
extern "C" bool baldur_battery_weigh(uint32_t wait_ms, BaldurBatteryWeight *out) __attribute__((weak_import));
void baldur_platform_battery(uint32_t level);
void baldur_platform_buttons(uint32_t level);
void baldur_platform_syscfg(uint32_t level);
void baldur_platform_thermal(uint32_t level);
bool baldur_platform_screen_key(void);                  // BaldurScreen.cpp: a short press; true: macOS's display is asleep, tell it
void baldur_platform_screen_on(void);
bool baldur_screen_closed(void);                         // by the key, a cover, or by itself when nobody was there for long
void baldur_screen_open(const char *who);
void baldur_screen_lid(uint32_t level);                 // is dark by the key a closed lid? 0 no, 1 with a monitor, 2 always
void baldur_screen_cover_switch(bool on);               // debug.baldur_cover
void baldur_platform_lid(void);                         // BaldurLid.cpp: its switch, and telling macOS
bool baldur_platform_screen_wake_asked(void);           // a touch on a display that macOS turned off, once
void baldur_platform_start_counter(uint32_t level);      // BaldurStartCounter.cpp: tells stage0 that this start was fine
void baldur_platform_acm(uint32_t mode);                // acm/: the software Apple Credential Manager, boot argument acm only

extern "C" {
void baldur_platform_start(void);                       // the entry point
void baldur_platform_early(void);                       // before user space: the SysCfg service, no hardware
// Tenths of a degree Celsius; -1000 while unknown.
int32_t baldur_platform_battery_temp_deci(void);
// 1 a charger or a powered port is attached, 0 none, -1 unknown.
int baldur_platform_usb_online(void);
// The charge in percent (bits 0 to 7), 0x100 charging (not when full or held at a limit), 0x200 a charger is attached; -1 while unknown.
int baldur_platform_battery_charge(void);
// The screen (BaldurScreen.cpp): is it lit; may macOS have this touch.
bool baldur_screen_lit(void);
const char *baldur_screen_state(void);
bool baldur_screen_touch(void);
// The cover with a magnet: does anybody want to know where it is; it is on the glass or off.
bool baldur_screen_cover_wanted(void);
void baldur_screen_cover(bool near);
// For tests: the power key as if held for so long (BaldurButtons.cpp); false: not with this boot argument, or longer than 5 s.
bool baldur_platform_press(uint32_t ms);
// Called by reboot_kernel() at its start when the kernel has the optional patch 0114-baldur-shutdown; halt: 1 power off, 0 restart.
void baldur_platform_shutdown_begin(int halt);
}
