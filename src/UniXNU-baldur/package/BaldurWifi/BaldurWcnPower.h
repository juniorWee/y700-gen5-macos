/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The shared power sequencer of the WCN7860 (Wi-Fi + Bluetooth) and the USB and PCIe PHY votes (BaldurWcnPower.cpp).
 * Thread context only: every function takes a mutex and sleeps (up to about 0.4 s). Rules for callers: docs/baldur-wifi.md. */
#ifndef BALDUR_WCN_POWER_H
#define BALDUR_WCN_POWER_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {ICELAND_WCN_WLAN = 0, ICELAND_WCN_BT = 1};

int iceland_wcn_power_get(unsigned radio);
int iceland_wcn_bt_reset(bool high);
void iceland_wcn_power_dump(const char *tag);
int iceland_pcie0_phy_power_get(void);
int iceland_pcie0_memory_path(bool on);                         /* the vote for the way from PCIe 0 to the memory */
int iceland_usb_power_get(void);
int iceland_eusb2_repeater_mode(bool host);

/* One request in the application processor's name, for a resource of the command database (offset: 4 enable, 8 mode of a regulator). It takes the place of the
 * request that stood there, whoever sent it: this driver, another one or the bootloader. 0, -2 not in the database, -5 no answer. */
int baldur_rpmh_send(const char *resource, uint32_t offset, uint32_t value);

/* Wi-Fi's own use: BT_EN low before the first power-up, unless Bluetooth has already used the pin. */
int baldur_wifi_bluetooth_pin_low_once(void);

#ifdef __cplusplus
}
#endif
#endif
