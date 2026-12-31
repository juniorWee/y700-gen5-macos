// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void baldur_ring_start(void);           // package/BaldurDrivers; returns at once
void baldur_ring_panel(void);           // package/BaldurPlatform/BaldurScreen.cpp: the panel went dark or lit
void baldur_ring_battery(void);         // package/BaldurPlatform/BaldurBattery.cpp: new readings, every 20 s
#ifdef __cplusplus
}
#endif
