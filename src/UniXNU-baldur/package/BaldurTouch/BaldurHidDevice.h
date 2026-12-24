// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reusable runtime-adopted IOHIDDevice factory for BALDUR macOS 27.3 static kernel archives.
// Zero IOHIDFamily link symbols; usable by both BaldurInput (buttons) and BaldurTouch.
#pragma once
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <stdint.h>

struct BaldurHidConfig {
    const char *transport;
    const char *manufacturer;
    const char *product;
    uint32_t vendorId;
    uint32_t productId;
    uint32_t locationId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    const uint8_t *reportDescriptor;
    uint32_t reportDescriptorLen;
    bool digitizer;               // a touch screen: display-integrated, one collection event per report
    const char *displayUUID;      // with digitizer: the UUID of the display it belongs to
    bool builtIn;                 // a keyboard of the machine's own: macOS does not ask what kind of keyboard it is
};

extern "C" bool baldur_hid_ensure_ready(void);
extern "C" bool baldur_hid_register_event_driver_match(uint32_t vendorId, uint32_t productId, bool digitizer);
extern "C" IOService *baldur_hid_create_device(IOService *provider, const BaldurHidConfig *cfg);
extern "C" IOReturn baldur_hid_handle_report(IOService *dev, IOMemoryDescriptor *report,
                                              uint32_t reportType = 0, IOOptionBits options = 0);
