// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Between the driver's files. Everything here is called from the driver's own thread.
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t interrupts, stray, served, polls;      // of the controller's line; of the two interrupters without one
    uint32_t devices;                               // what macOS has on the USB 2 lines (low, full and high speed), hubs included
    uint32_t storage;                               // of them, storage devices with their driver
    uint32_t hid;                                   // of them, HID devices (keyboards, mice, game pads) with their driver
    uint32_t busy;                                  // of them, interfaces other than a hub's that a driver or a program has: a keyboard, a mouse,
                                                    // a storage device, a network or sound adapter; not a device nothing drives
} BaldurUsbCounts;

// BaldurUsbHost.cpp: Apple's AppleUSBXHCI on the controller. The controller is in its host role, stopped, and its DMA is mapped.
int baldur_usb_host_enter(void);                    // 0, or minus the step that failed; then nothing is left behind
void baldur_usb_host_leave(void);
void baldur_usb_host_tend(uint32_t ms);             // waits up to ms for new ports and gives them their power floor
void baldur_usb_host_counts(BaldurUsbCounts *out);
void baldur_usb_host_report(char *text, size_t size);   // ports with their power state, devices, what drives them

// BaldurUsbHid.cpp: the driver rules for keyboards and pointers this kernel collection lacks.
bool baldur_usb_hid_rules(void);

#ifdef __cplusplus
}
#endif
