// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-ins for what the kernel's patches bring, so that this archive links without them. A real definition wins over these
// (weak, hidden), and the driver then sees the difference: the real hook starts as NULL, the real functions do not answer -99.
#include <stdbool.h>
#include <stdint.h>

static void nobody(int cpu) { (void)cpu; }
__attribute__((weak, visibility("hidden"))) void (*baldur_cpu_idle_wait)(int cpu) = nobody;      // 0115-baldur-cpuidle-hook.patch

struct thread;
__attribute__((weak, visibility("hidden"))) void (*baldur_waker)(uint32_t kind, struct thread *thread, void *function);             // 0140-baldur-who-wakes.patch
__attribute__((weak, visibility("hidden"))) bool baldur_waiting_stack(struct thread *thread, uintptr_t *low, uintptr_t *high, uintptr_t *frame)
{
    (void)thread, (void)low, (void)high, (void)frame;
    return false;
}

__attribute__((weak, visibility("hidden"))) uint64_t baldur_idle_latency(void) { return 0; }                                          // 0141-baldur-idle-latency.patch
__attribute__((weak, visibility("hidden"))) void baldur_set_idle_latency(uint64_t ticks) { (void)ticks; }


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
__attribute__((weak, visibility("hidden"))) _Bool baldur_usb_used(void) { return 1; }       // and knows whether somebody uses it
__attribute__((weak, visibility("hidden"))) _Bool baldur_dp_live(void) { return 0; }    // package/BaldurDp, when board.toml lists it
