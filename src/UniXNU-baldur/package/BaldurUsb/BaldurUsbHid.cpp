// SPDX-License-Identifier: BSD-2-Clause-Patent
// Keyboards and pointers: which driver takes a USB HID interface. macOS leaves that to a driver extension in user space, and the kernel's own
// rules are fall-backs that are not in our reduced kernel collection. The kernel drivers themselves are, so their rules are added here with
// a score above the extension's: a keyboard then works without user space. The rules are Apple's, read at build time from the pinned kernel
// collection (scripts/build-baldur-usb.py) and changed in two points: no "defer to user space" and the score.
#include <IOKit/IOCatalogue.h>
#include <IOKit/IOLib.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSUnserialize.h>

#include "BaldurUsbHidRules.h"      // generated: baldur_usb_hid_rules_xml, BALDUR_USB_HID_RULES
#include "BaldurUsbHost.h"
#include "BaldurUsbIo.h"

extern "C" bool baldur_usb_hid_rules(void)
{
    static bool done;
    if (done) return true;
    // Loaded first: when user space hands over its own list of rules, only those of drivers that are not loaded are replaced.
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.usb.IOUSBHostHIDDevice");
    OSString *error = nullptr;
    OSObject *parsed = OSUnserializeXML(baldur_usb_hid_rules_xml, &error);
    OSArray *rules = OSDynamicCast(OSArray, parsed);
    const unsigned count = rules ? rules->getCount() : 0;
    done = gIOCatalogue && count == BALDUR_USB_HID_RULES && gIOCatalogue->addDrivers(rules, true);
    usb_log("%u of %u keyboard and pointer rules %s%s%s, driver %s (%#x)", count, BALDUR_USB_HID_RULES, done ? "added" : "NOT ADDED",
            error ? ": " : "", error ? error->getCStringNoCopy() : "", loaded == kOSReturnSuccess ? "loaded" : "NOT loaded", loaded);
    OSSafeReleaseNULL(parsed);
    OSSafeReleaseNULL(error);
    return done;
}
