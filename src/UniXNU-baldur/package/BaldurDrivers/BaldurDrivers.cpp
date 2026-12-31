// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starts the board's other drivers one after another once the desktop had time to come up. Each one is announced in the log on UFS first, so
// when the machine stops the log names the driver. A driver whose switches are all 0 or absent is not touched.
// Boot arguments: baldur-drivers=<s>: seconds after macOS's start when the first one starts (default 45; 0: none starts).
// baldur-drivers-late=<s>: the ones from Bluetooth on not before that time, so a test of the rest comes first.
// baldur-drivers-gap=<s>: at most this long from one to the next (default: the table's times, meant for tests). For daily use
// baldur-drivers=8 baldur-drivers-gap=2, without baldur-drivers-late: the network is there about when the desktop is (10 s), Bluetooth before
// bluetoothd asks for it (17 s), sound after 20 s.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurDrivers.h"

extern "C" void boot_log_flush_now(void) __attribute__((weak_import));
extern "C" int32_t baldur_platform_battery_temp_deci(void);

namespace {

struct Driver {
    const char *name;
    void (*start)(void);
    const char *switches[8];
    unsigned seconds;   // until the next one: time for its first steps, which are the ones that can stop the machine
    bool late;
};

const Driver kDrivers[] = {
    {"idle", baldur_idle_start, {"baldur-cpuidle", "baldur-gpuidle", "baldur-sleep"}, 2, false},
    {"wifi", baldur_wifi_start, {"baldur-wifi"}, 15, true},   // 3 s from here to an address, and the desktop shows "connecting" until then
    {"backlight", baldur_backlight_start, {"baldur-backlight"}, 4, false},
    {"platform", baldur_platform_start, {"baldur-platform", "baldur-poweroff", "baldur-battery", "baldur-buttons", "baldur-syscfg", "baldur-thermal", "acm"}, 6, false},
    {"bluetooth", baldur_bluetooth_start, {"baldur-bt"}, 10, true},   // the first of these: bluetoothd waits for it
    {"usb", baldur_usb_start, {"baldur-usb"}, 10, true},
    {"sensors", baldur_sensors_start, {"baldur-sensors"}, 3, true},   // waits for audio, which starts the DSP
    {"audio", baldur_audio_start, {"baldur-audio", "baldur-adsp"}, 10, true},
    {"haptics", baldur_haptics_start, {"baldur-haptics"}, 3, true},   // after audio: both take the same wrapper's clocks
    {"dp", baldur_dp_start, {"baldur-dp"}, 5, true},
    {"camera", baldur_camera_start, {"baldur-camera"}, 5, true},
    {"sd", baldur_sd_start, {"baldur-sd"}, 10, true},
    {"video", baldur_video_start, {"baldur-video"}, 5, true},
    {"torch", baldur_torch_start, {"baldur-torch"}, 2, true},
    {"ring", baldur_ring_start, {"baldur-ring"}, 2, true},   // after dp, whose switch sits on the same two pins (baldur_side_bus_take)
    {"pointer", baldur_pointer_start, {"baldur-usb", "baldur-bt", "baldur-mouse"}, 1, true},   // a mouse's movement handed on evenly; baldur-pointer-smooth=0: not
    {"mouse", baldur_mouse_start, {"baldur-mouse"}, 1, true},   // a mouse the kernel pretends, for a drag nobody makes (package/BaldurTouch/BaldurMouse.cpp)
};

uint32_t gBegin = 45, gLate, gGap = 60;
uint64_t gStart;

unsigned seconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - gStart, &ns);   // the counter itself also ran while the tablet sat in fastboot
    return unsigned(ns / 1000000000ull);
}

void note(const char *what, const char *name, uint32_t level)
{
    IOLog("BALDUR Drivers: %s %s (%u) at %u s\n", what, name, level, seconds());
    if (&boot_log_flush_now) boot_log_flush_now();
}

uint32_t level(const Driver &driver)
{
    uint32_t highest = 0;
    for (const char *name : driver.switches) {
        uint32_t value = 0;
        if (name && PE_parse_boot_argn(name, &value, sizeof value) && value > highest) highest = value;
    }
    return highest;
}

void startThread(void *, wait_result_t)
{
    while (seconds() < gBegin) IOSleep(500);
    for (const Driver &driver : kDrivers) {
        const uint32_t wanted = level(driver);
        if (!wanted) continue;
        while (driver.late && seconds() < gLate) IOSleep(500);
        note("starting", driver.name, wanted);
        driver.start();
        IOSleep((driver.seconds < gGap ? driver.seconds : gGap) * 1000);
        note("alive after", driver.name, wanted);
    }
    note("done with", "all of them", 0);
    (void)thread_terminate(current_thread());
}

}  // namespace

// What the GPU driver's temperature control asks for (tenths of a degree); 25.0 is its own value for "not known".
extern "C" int32_t iceland_battery_temp_deci(void)
{
    const int32_t t = baldur_platform_battery_temp_deci();
    return t > -1000 ? t : 250;
}

static uint32_t gSideBus;               // 1: somebody moves the pins

bool baldur_side_bus_take(unsigned ms)
{
    for (unsigned waited = 0;; ++waited) {
        uint32_t free = 0;
        if (__atomic_compare_exchange_n(&gSideBus, &free, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
        if (waited >= ms) return false;
        IOSleep(1);
    }
}
void baldur_side_bus_give(void) {__atomic_store_n(&gSideBus, 0u, __ATOMIC_RELEASE);}

void baldur_drivers_start(void)
{
    gStart = mach_absolute_time();
    uint32_t clock = 0;
    if (PE_parse_boot_argn("baldur-clock", &clock, sizeof clock) && clock) {   // before user space takes the time from it
        note("starting", "clock", clock);
        baldur_clock_start();
    }
    (void)PE_parse_boot_argn("baldur-drivers", &gBegin, sizeof gBegin);
    if (!gBegin) return;
    baldur_charge_early();
    baldur_dp_early();   // with baldur-dp=2 only: an unplugged second display, there before the window server looks for displays
    baldur_platform_early();
    baldur_bluetooth_early();
    (void)PE_parse_boot_argn("baldur-drivers-late", &gLate, sizeof gLate);
    (void)PE_parse_boot_argn("baldur-drivers-gap", &gGap, sizeof gGap);
    if (!gGap) gGap = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(startThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
