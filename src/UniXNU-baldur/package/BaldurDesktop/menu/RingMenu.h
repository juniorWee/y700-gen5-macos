// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light ring around the rear camera (package/BaldurRing), the menu's side: what is kept, and what the kernel is told. The kernel checks every
// value again.
#pragma once
#import <Foundation/Foundation.h>

enum { kRingOff, kRingOne, kRingBattery, kRingHeat, kRingCycle, kRingTurn, kRingModes };
typedef struct { uint32_t rgb; __unsafe_unretained NSString *en, *zh; } RingColour;
static const RingColour kRingColours[] = {
    {0xffffff, @"White", @"白"}, {0xff0000, @"Red", @"红"}, {0xff5000, @"Orange", @"橙"}, {0xffb000, @"Yellow", @"黄"}, {0x00ff00, @"Green", @"绿"},
    {0x00c0ff, @"Cyan", @"青"}, {0x0000ff, @"Blue", @"蓝"}, {0x8000ff, @"Purple", @"紫"},
};
enum { kRingColourCount = sizeof kRingColours / sizeof kRingColours[0] };

// What was kept, or the standard where nothing or nonsense was: off, white, not only on the cable.
static inline NSInteger ring_mode(id kept) {
    const double n = [kept isKindOfClass:NSNumber.class] ? [kept doubleValue] : 0;
    return n >= 0 && n < kRingModes && n == (NSInteger)n ? (NSInteger)n : kRingOff;
}
static inline uint32_t ring_colour(id kept) {
    const double n = [kept isKindOfClass:NSNumber.class] ? [kept doubleValue] : -1;
    for (int i = 0; i < kRingColourCount; ++i)
        if (n == kRingColours[i].rgb) return kRingColours[i].rgb;
    return kRingColours[0].rgb;
}
static inline BOOL ring_only_on_cable(id kept) { return [kept isKindOfClass:NSNumber.class] && [kept boolValue]; }
static inline NSDictionary *ring_wish(id mode, id colour, id onlyOnCable) {
    return @{@"BaldurRingMode": @(ring_mode(mode)), @"BaldurRingColour": @(ring_colour(colour)), @"BaldurRingOnlyOnCable": ring_only_on_cable(onlyOnCable) ? @YES : @NO};
}
