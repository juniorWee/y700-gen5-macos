// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <stdbool.h>

// The Adreno's Metal driver is published. With the software GPU every frame takes seconds: the tablet tools then leave the desktop alone.
static bool hardwareGpu(void) {
    io_iterator_t it = 0;
    bool found = false;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &it) != KERN_SUCCESS) return false;
    for (io_service_t s; (s = IOIteratorNext(it)); IOObjectRelease(s)) {
        CFTypeRef name = IORegistryEntryCreateCFProperty(s, CFSTR("MetalPluginName"), kCFAllocatorDefault, 0);
        if (!name) continue;
        if (CFGetTypeID(name) == CFStringGetTypeID() && CFStringCompare((CFStringRef)name, CFSTR("NMAdrenoMetal"), 0) == kCFCompareEqualTo) found = true;
        CFRelease(name);
    }
    IOObjectRelease(it);
    return found;
}
