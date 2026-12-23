// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-ins for board drivers whose archive board.toml does not list. A real definition wins over these (weak, hidden).
#include "BaldurDrivers.h"
extern void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define STAND_IN(name) \
    __attribute__((weak, visibility("hidden"))) void baldur_##name##_start(void) { IOLog("BALDUR Drivers: %s is not in this kernel\n", #name); }
STAND_IN(clock)
STAND_IN(backlight)
STAND_IN(platform)
STAND_IN(usb)
STAND_IN(bluetooth)
STAND_IN(wifi)
STAND_IN(audio)
STAND_IN(sensors)
__attribute__((weak, visibility("hidden"))) void baldur_sensors_link(void *link, void (*wake)(void)) { (void)link; (void)wake; }
__attribute__((weak, visibility("hidden"))) void baldur_sensors_service(unsigned state) { (void)state; }
__attribute__((weak, visibility("hidden"))) unsigned baldur_sensors_pace(unsigned ms) { return ms; }
__attribute__((weak, visibility("hidden"))) bool baldur_wifi_ethernet_start(void) { return false; }
__attribute__((weak, visibility("hidden"))) int baldur_platform_battery_temp_deci(void) { return -1000; }   // "not known"
