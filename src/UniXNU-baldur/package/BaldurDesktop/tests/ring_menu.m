// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the menu tells the kernel about the light ring, also from settings that make no sense:
// clang -fobjc-arc -I../menu -o /tmp/t ring_menu.m -framework Foundation && /tmp/t
#import <Foundation/Foundation.h>
#include "RingMenu.h"
static int bad;
static void is(const char *what, BOOL ok) { if (!ok) { printf("BAD %s\n", what); ++bad; } }
int main(void) { @autoreleasepool {
    NSDictionary *standard = @{@"BaldurRingMode": @0, @"BaldurRingColour": @0xffffff, @"BaldurRingOnlyOnCable": @NO};
    is("nothing kept: off", [ring_wish(nil, nil, nil) isEqual:standard]);
    for (id nonsense in @[@"3", @-1, @6, @4294967297, @2.5, @(NAN), @(INFINITY), @[], NSNull.null, NSDate.date]) {
        is("mode", ring_mode(nonsense) == kRingOff);
        is("colour", ring_colour(nonsense) == 0xffffff);
    }
    is("flag", !ring_only_on_cable(@"yes") && !ring_only_on_cable(NSNull.null) && ring_only_on_cable(@YES));
    for (int i = 0; i < kRingModes; ++i) is("each mode", ring_mode(@(i)) == i);
    for (int i = 0; i < kRingColourCount; ++i) is("each colour", ring_colour(@(kRingColours[i].rgb)) == kRingColours[i].rgb && kRingColours[i].rgb <= 0xffffff && kRingColours[i].en.length && kRingColours[i].zh.length);
    NSDictionary *wish = ring_wish(@5, @0xff0000, @YES);
    is("all three", [wish isEqual:@{@"BaldurRingMode": @5, @"BaldurRingColour": @0xff0000, @"BaldurRingOnlyOnCable": @YES}]);
    is("the kernel wants a real boolean", CFGetTypeID((__bridge CFTypeRef)wish[@"BaldurRingOnlyOnCable"]) == CFBooleanGetTypeID());
    puts(bad ? "FAILED" : "ring menu: all passed");
    return bad != 0;
} }
