// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
void baldur_idle_start(void);          // the entry point: baldur-cpuidle, baldur-gpuidle, baldur-sleep; all 0 or absent: does nothing
// For other drivers, from any thread; each is harmless while the driver is off.
void baldur_idle_touched(void);        // a finger is on the glass (or a key, a pointer): cores wake fast for a while
void baldur_idle_panel(void);          // the panel just went on or off (baldur_screen_lit() says which)
void baldur_idle_hold(bool on);        // while held no core retains: for hardware that cannot bear the longer wake-up. Counted
void baldur_sleep_start(void);         // BaldurSleep.cpp, called by baldur_idle_start
#ifdef __cplusplus
}
#endif
