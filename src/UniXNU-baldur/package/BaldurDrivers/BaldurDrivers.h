// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
// Each returns at once and works in its own threads; a stand-in (BaldurDriverDefaults.c) takes the place of one this kernel lacks.
void baldur_idle_start(void);
void baldur_clock_start(void);
void baldur_backlight_start(void);
void baldur_platform_start(void);
void baldur_usb_start(void);
// package/BaldurUsb: what a source sees plugged into connector 0 (bottom) or 1 (side); source 0 the DisplayPort driver, 1 the battery driver's
// UCSI reader; monitor: a DisplayPort monitor; present < 0 withdraws the source's report. Any thread, any time; the USB driver's own thread acts on it.
void baldur_usb_plug(unsigned connector, unsigned source, int present, int monitor);
void baldur_platform_early(void);  // the SysCfg service, which MobileGestalt waits for in every process; touches no hardware
void baldur_bluetooth_early(void); // /dev/cu.BLTH and the address, before bluetoothd looks for them; touches no hardware
void baldur_bluetooth_start(void);
void baldur_wifi_start(void);
bool baldur_wifi_ethernet_start(void);   // early: true when Wi-Fi brings en0 (baldur-wifi=2), else BaldurEthernet does
void baldur_audio_start(void);
void baldur_sensors_start(void);   // before audio: it waits for the DSP that audio starts
void baldur_haptics_start(void);
void baldur_camera_start(void);
void baldur_video_start(void);
void baldur_torch_start(void);
void baldur_sd_start(void);
bool baldur_sd_shutdown(void);      // nothing is being written to the card any more (6 s at most)
void baldur_dp_early(void);        // the external display for macOS, unplugged; touches no hardware
void baldur_charge_early(void);    // macOS's charge limit setting (baldur-charge=2), before powerd writes it; touches no hardware
void baldur_dp_start(void);        // DisplayPort on the bottom connector; needs the battery driver's channel (baldur-battery=2)

void baldur_drivers_start(void);
#ifdef __cplusplus
}
#endif
