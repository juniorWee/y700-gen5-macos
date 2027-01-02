// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS turned its display off or on: package/BaldurPlatform/BaldurScreen.cpp has to know, or the power key only switches the light on over a
// display that sleeps. macOS 27.3 says it in two ways, and NativeLegacyDisplay.cpp passes both on here:
//   a picture without layers over black   its display sleep. Nothing else comes with it (m3-log16: three times, no power command)
//   a power state                         IOMobileFramebuffer's setPowerState and applyStateRequest
#include <IOKit/IOLib.h>

extern "C" {
bool baldur_backlight_power(bool on);
void native_legacy_power_transition(bool on);
void sheng_display_standby_notify(bool off);        // the name that NativeLegacyDisplay.cpp calls
}

void native_legacy_power_transition(bool on)
{
    static int last = -1;                           // the callers hold the display's work loop
    if (last == int(on)) return;
    last = on;
    IOLog("BALDUR GopDisplay: macOS turned the display %s\n", on ? "on" : "off");
    (void)baldur_backlight_power(on);
}

void sheng_display_standby_notify(bool off) {native_legacy_power_transition(!off);}
