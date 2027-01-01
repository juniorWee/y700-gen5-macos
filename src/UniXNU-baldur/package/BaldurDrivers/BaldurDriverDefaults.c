// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-ins for board drivers whose archive board.toml does not list. A real definition wins over these (weak, hidden).
#include <stdint.h>
#include "BaldurDrivers.h"
extern void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define STAND_IN(name) \
    __attribute__((weak, visibility("hidden"))) void baldur_##name##_start(void) { IOLog("BALDUR Drivers: %s is not in this kernel\n", #name); }
STAND_IN(idle)
STAND_IN(clock)
STAND_IN(backlight)
STAND_IN(platform)
STAND_IN(usb)
STAND_IN(pointer)
STAND_IN(mouse)
__attribute__((weak, visibility("hidden"))) void baldur_platform_early(void) { }
__attribute__((weak, visibility("hidden"))) void baldur_bluetooth_early(void) { }
STAND_IN(bluetooth)
STAND_IN(wifi)
STAND_IN(audio)
STAND_IN(sensors)
STAND_IN(dp)
STAND_IN(haptics)
STAND_IN(camera)
STAND_IN(sd)
STAND_IN(video)
STAND_IN(torch)
STAND_IN(ring)
__attribute__((weak, visibility("hidden"))) void baldur_ring_panel(void) { }
__attribute__((weak, visibility("hidden"))) void baldur_ring_battery(void) { }
__attribute__((weak, visibility("hidden"))) bool baldur_sd_shutdown(void) { return true; }
__attribute__((weak, visibility("hidden"))) _Bool baldur_haptics_click(unsigned kind) { (void)kind; return 0; }
__attribute__((weak, visibility("hidden"))) _Bool baldur_audio_effect(unsigned which) { (void)which; return 0; }
__attribute__((weak, visibility("hidden"))) void baldur_dp_early(void) { }
__attribute__((weak, visibility("hidden"))) void baldur_charge_early(void) { }
__attribute__((weak, visibility("hidden"))) void baldur_dp_pan_state(int up) { (void)up; }
__attribute__((weak, visibility("hidden"))) void baldur_dp_pan_receive(const unsigned char *message, unsigned bytes) { (void)message; (void)bytes; }
__attribute__((weak, visibility("hidden"))) int baldur_dp_pan_next(unsigned message[6]) { (void)message; return 0; }
__attribute__((weak, visibility("hidden"))) void baldur_dp_pan_sent(int ok) { (void)ok; }
__attribute__((weak, visibility("hidden"))) unsigned baldur_dp_pan_pace(unsigned ms) { return ms; }
__attribute__((weak, visibility("hidden"))) void baldur_usb_plug(unsigned connector, unsigned source, int present, int monitor) { (void)connector; (void)source; (void)present; (void)monitor; }
__attribute__((weak, visibility("hidden"))) void baldur_sensors_link(void *link, void (*wake)(void)) { (void)link; (void)wake; }
__attribute__((weak, visibility("hidden"))) void baldur_sensors_service(unsigned state) { (void)state; }
__attribute__((weak, visibility("hidden"))) unsigned baldur_sensors_pace(unsigned ms) { return ms; }
__attribute__((weak, visibility("hidden"))) bool baldur_wifi_ethernet_start(void) { return false; }
__attribute__((weak, visibility("hidden"))) int baldur_platform_battery_temp_deci(void) { return -1000; }   // "not known"
__attribute__((weak, visibility("hidden"))) int baldur_platform_battery_charge(void) { return -1; }         // the same
__attribute__((weak, visibility("hidden"))) uint32_t y700_gpu_percent(void) { return 100; }               // no user cap when BaldurPower is absent
