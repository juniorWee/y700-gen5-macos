// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-ins for what the GPU driver imports weakly from drivers this kernel may not have: the kernel link refuses undefined weak
// imports. A real definition wins over these (weak, hidden).
#include <stdint.h>

#define STAND_IN __attribute__((weak, visibility("hidden")))

STAND_IN volatile uint32_t iceland_pm_lpm;                                   // low power mode: off
STAND_IN int32_t iceland_battery_temp_deci(void) { return 250; }            // the driver's own value for "no battery driver"
STAND_IN int32_t baldur_platform_battery_temp_deci(void) { return -1000; }  // the same, "not known"
STAND_IN int32_t iceland_soc_max_temp_deci(void) { return 0; }              // as above, "no CPU temperature"
STAND_IN uint32_t baldur_llcc_gpu_slice(void) { return 0; }                 // the system cache: no slice for the GPU
STAND_IN void iceland_gpu_activity_notify(uint32_t busy) { (void)busy; }    // CPU boost while the GPU is busy
STAND_IN void sheng_sched_note_gpu_client_thread(void) {}
