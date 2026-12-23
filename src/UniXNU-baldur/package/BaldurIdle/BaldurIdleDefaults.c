// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-ins for what the kernel's patches bring, so that this archive links without them. A real definition wins over these
// (weak, hidden), and the driver then sees the difference: the real hook starts as NULL, the real functions do not answer -99.
#include <stdint.h>

static void nobody(int cpu) { (void)cpu; }
__attribute__((weak, visibility("hidden"))) void (*baldur_cpu_idle_wait)(int cpu) = nobody;      // 0115-baldur-cpuidle-hook.patch

struct baldur_sleep_board;                                                                             // 0130-baldur-s2idle.patch
struct baldur_sleep_told;
__attribute__((weak, visibility("hidden"))) int baldur_sleep_arm(const struct baldur_sleep_board *board, uint32_t may)
{
    (void)board; (void)may;
    return -99;
}
__attribute__((weak, visibility("hidden"))) int baldur_sleep_run(void (*quiesce)(void), void (*active)(void))
{
    (void)quiesce; (void)active;
    return -99;
}
__attribute__((weak, visibility("hidden"))) void baldur_sleep_last(struct baldur_sleep_told *out, uint32_t size) { (void)out; (void)size; }
__attribute__((weak, visibility("hidden"))) void baldur_sleep_force(_Bool on) { (void)on; }

__attribute__((weak, visibility("hidden"))) _Bool baldur_usb_sleeps(void) { return 0; }     // package/BaldurUsb, once it stops for a sleep
__attribute__((weak, visibility("hidden"))) _Bool baldur_dp_live(void) { return 0; }    // package/BaldurDp, when board.toml lists it
