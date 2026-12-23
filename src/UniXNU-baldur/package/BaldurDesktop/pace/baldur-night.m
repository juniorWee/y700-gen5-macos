// SPDX-License-Identifier: BSD-2-Clause-Patent
// Asks and sets macOS's own Night Shift, for a test without hands: night status | on | off | strength <0..1>
// Build: xcrun clang -fobjc-arc -Wall -Wextra -framework Foundation night.m -o night
// CBBlueLightClient is Apple's private class behind the switch in System Settings; its methods as the Objective-C runtime of macOS 27.2 lists them.
// Run it in the session of the user who is logged in. "status" changes nothing.
#import <Foundation/Foundation.h>
#import <dlfcn.h>

typedef struct {BOOL active, enabled, sunSchedule; int mode; struct {struct {int hour, minute;} from, to;} schedule; unsigned long long disable; BOOL available;} Status;
@interface NSObject (CBBlueLightClient)
+ (BOOL)supportsBlueLightReduction;
- (BOOL)supported;
- (BOOL)getBlueLightStatus:(Status *)status;
- (BOOL)getStrength:(float *)strength;
- (BOOL)getCCT:(float *)kelvin;
- (BOOL)setEnabled:(BOOL)on;
- (BOOL)setStrength:(float)strength commit:(BOOL)commit;
@end

int main(int argc, const char **argv)
{
    @autoreleasepool {
        dlopen("/System/Library/PrivateFrameworks/CoreBrightness.framework/CoreBrightness", RTLD_NOW);
        Class type = NSClassFromString(@"CBBlueLightClient");
        NSObject *client = [type new];
        if (!client) return fputs("no CBBlueLightClient\n", stderr), 2;
        const char *what = argc > 1 ? argv[1] : "status";
        BOOL ok = YES;
        if (!strcmp(what, "on") || !strcmp(what, "off")) ok = [client setEnabled:!strcmp(what, "on")];
        else if (!strcmp(what, "strength") && argc > 2) ok = [client setStrength:(float)atof(argv[2]) commit:YES];
        else if (strcmp(what, "status")) return fputs("night status | on | off | strength <0..1>\n", stderr), 2;
        Status s = {0};
        float strength = -1, kelvin = -1;
        const BOOL known = [client getBlueLightStatus:&s];
        [client getStrength:&strength];
        [client getCCT:&kelvin];
        printf("%s: %s; class supports %d, client supports %d, status %d: available %d enabled %d active %d mode %d disable %#llx strength %.2f, %.0f K\n", what,
               ok ? "ok" : "REFUSED", [type supportsBlueLightReduction], [client supported], known, s.available, s.enabled, s.active, s.mode, s.disable, strength, kelvin);
        return ok && known ? 0 : 1;
    }
}
