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
// For the cores' clocks (BaldurPower): each core's idle time so far, the present one included, and when it was read and a finger was last
// seen, all in ticks of the 19.2 MHz counter. False: nobody counts.
bool baldur_idle_times(unsigned long long idle[8], unsigned long long *now, unsigned long long *touched);
unsigned baldur_idle_level(void);      // in force now
// Which core takes its cluster or the chip along: the firmware decides (as at the start), or it leaves it to us (PSCI's OS-initiated mode; the chip's deepest state needs it).
bool baldur_idle_may_coordinate(void); // it can leave it to us
bool baldur_idle_coordinate(bool ours);     // a thread; false: it is not so. Ours only around a sleep: with it always on, core 5 went to retention now and then and never came out (Overslept.h)
int baldur_idle_power(void);           // mW the tablet takes; not from a driver's own thread that must not wait
void baldur_sleep_start(void);         // BaldurSleep.cpp, called by baldur_idle_start
#ifdef __cplusplus
}
#endif
