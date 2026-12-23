// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-ins for what the patches of the kernel and of ArmCpu bring, so that this archive links without them. A real definition wins over these
// (weak, hidden), and the driver then sees the difference: the real hook starts as NULL, the real functions do not answer -99.
#include <stdint.h>

static void nobody(int cpu) { (void)cpu; }
__attribute__((weak, visibility("hidden"))) void (*baldur_cpu_idle_wait)(int cpu) = nobody;      // 0115-baldur-cpuidle-hook.patch

__attribute__((weak, visibility("hidden"))) int armcpu_sleep_poll(uint32_t per_period, int retention)   // 0002-armcpu-sleep-board-poll.patch
{
    (void)per_period; (void)retention;
    return -99;
}
__attribute__((weak, visibility("hidden"))) void armcpu_sleep_wake(void) { }

__attribute__((weak, visibility("hidden"))) _Bool baldur_dp_live(void) { return 0; }    // package/BaldurDp, when board.toml lists it
