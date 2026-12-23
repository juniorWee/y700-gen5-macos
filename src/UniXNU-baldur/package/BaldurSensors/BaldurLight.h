/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the light sensor's values are used for (BaldurLight.cpp). Only the sensors' thread calls this. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
uint32_t baldur_light_level(void);                              /* the boot argument, 0 to 3; 0: do not ask for the sensor */
void baldur_light_sample(int32_t millilux);
void baldur_light_touched(void);                               /* a finger is on the glass: macOS hears of no other light meanwhile */
uint32_t baldur_light_tick(uint64_t ms, bool on);               /* on: screen and stream are; returns after how many ms again, at most */
#ifdef __cplusplus
}
#endif
