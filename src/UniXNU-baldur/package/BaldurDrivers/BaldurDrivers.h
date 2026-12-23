// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
// Each returns at once and works in its own threads; a stand-in (BaldurDriverDefaults.c) takes the place of one this kernel lacks.
void baldur_clock_start(void);
void baldur_backlight_start(void);
void baldur_platform_start(void);
void baldur_usb_start(void);
void baldur_bluetooth_start(void);
void baldur_wifi_start(void);
bool baldur_wifi_ethernet_start(void);   // early: true when Wi-Fi brings en0 (baldur-wifi=2), else BaldurEthernet does
void baldur_audio_start(void);
void baldur_sensors_start(void);   // before audio: it waits for the DSP that audio starts

void baldur_drivers_start(void);
#ifdef __cplusplus
}
#endif
