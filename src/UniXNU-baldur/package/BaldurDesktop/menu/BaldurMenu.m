// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700.app: a menu bar item for what a tablet without keyboard and mouse needs at hand: the screen's angle (baldur-rotated) and the
// on-screen keyboard (baldur-osk). Both tools are in the same addon and do the work; this only tells them.
#import <AppKit/AppKit.h>
#import <ColorSync/ColorSync.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <notify.h>
#include <sys/sysctl.h>
#include <errno.h>
#include "HardwareGpu.h"
#include "MenuIcons.h"
#include "PanelLiftMessage.h"
#include "PanelProfile.h"
#include "RingMenu.h"
#include "TorchSwitch.h"
#include "rotate/Portrait.h"

static NSString *say(NSString *en, NSString *zh) {
    return [NSLocale.preferredLanguages.firstObject hasPrefix:@"zh"] ? zh : en;
}

// macOS's default wallpaper is a video: its first picture shows, then the video layer covers it, white where nothing can play the video.
// Replaced once by a still picture; a wallpaper chosen later stays.
static void stillWallpaper(void) {
    NSUserDefaults *own = NSUserDefaults.standardUserDefaults;
    NSURL *picture = [NSURL fileURLWithPath:@"/System/Library/Desktop Pictures/Mac Blue.heic"];
    if ([own boolForKey:@"StillWallpaperSet"] || ![NSFileManager.defaultManager fileExistsAtPath:picture.path]) return;
    BOOL set = NSScreen.screens.count > 0;
    for (NSScreen *screen in NSScreen.screens) {
        NSError *error = nil;
        BOOL ok = [NSWorkspace.sharedWorkspace setDesktopImageURL:picture forScreen:screen
            options:@{NSWorkspaceDesktopImageScalingKey: @(NSImageScaleProportionallyUpOrDown), NSWorkspaceDesktopImageAllowClippingKey: @YES} error:&error];
        if (!ok) NSLog(@"BaldurMenu: wallpaper: %@", error);
        set = set && ok;
    }
    if (set) [own setBool:YES forKey:@"StillWallpaperSet"];
}

// A round button above every window that shows or hides the on-screen keyboard: always in reach, without macOS having to say where the text
// cursor is. A tap presses it, a drag moves it. It never takes the focus from the field being typed into.
// The primaries the display driver tells for the panel itself (DisplayAttributes, 16.16 fixed point); nil: there is none.
static NSDictionary *panelChromaticity(void) {
    NSDictionary *found = nil;
    io_iterator_t all = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceNameMatching("IOMobileFramebuffer"), &all) != KERN_SUCCESS) return nil;
    for (io_service_t one; (one = IOIteratorNext(all)); IOObjectRelease(one)) {
        id external = CFBridgingRelease(IORegistryEntryCreateCFProperty(one, CFSTR("external"), NULL, 0));
        NSDictionary *attributes = CFBridgingRelease(IORegistryEntryCreateCFProperty(one, CFSTR("DisplayAttributes"), NULL, 0));
        if (found || [external isEqual:@YES] || ![attributes isKindOfClass:NSDictionary.class]) continue;
        NSDictionary *colours = attributes[@"Chromaticity"];
        if ([colours isKindOfClass:NSDictionary.class]) found = colours;
    }
    IOObjectRelease(all);
    return found;
}
// Gives macOS the panel's real primaries (PanelProfile.h says why the driver cannot). Once for each set of primaries: a profile chosen later in
// System Settings, Displays, stays.
static void panelProfile(void) {
    NSDictionary *told = panelChromaticity();
    PanelColours c = {.gamma = 2.2};
    double *at[3][2] = {{&c.rx, &c.ry}, {&c.gx, &c.gy}, {&c.bx, &c.by}};
    NSArray *names = @[@"Red", @"Green", @"Blue"];
    for (NSUInteger i = 0; i < 3; ++i) {
        NSDictionary *point = told[names[i]];
        if (![point isKindOfClass:NSDictionary.class]) return;
        *at[i][0] = [point[@"X"] doubleValue] / 65536;
        *at[i][1] = [point[@"Y"] doubleValue] / 65536;
    }
    if (!panel_colours_plausible(&c)) return;
    NSString *key = [NSString stringWithFormat:@"1 %.4f %.4f %.4f %.4f %.4f %.4f %.2f", c.rx, c.ry, c.gx, c.gy, c.bx, c.by, c.gamma];
    NSUserDefaults *kept = NSUserDefaults.standardUserDefaults;
    NSURL *folder = [NSURL fileURLWithPath:[NSHomeDirectory() stringByAppendingPathComponent:@"Library/ColorSync/Profiles"]];
    NSURL *file = [folder URLByAppendingPathComponent:@"Y700 Panel.icc"];
    if ([[kept stringForKey:@"PanelProfile"] isEqual:key] && [file checkResourceIsReachableAndReturnError:nil]) return;
    CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(CGMainDisplayID());
    if (!uuid) return;
    NSDateComponents *day = [[NSCalendar calendarWithIdentifier:NSCalendarIdentifierGregorian] components:NSCalendarUnitYear | NSCalendarUnitMonth | NSCalendarUnitDay fromDate:NSDate.date];
    uint8_t icc[kPanelProfileBytes];
    panel_profile_write(icc, &c, (int)day.year, (int)day.month, (int)day.day);
    [NSFileManager.defaultManager createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:nil error:nil];
    bool set = [[NSData dataWithBytes:icc length:sizeof icc] writeToURL:file atomically:YES];
    if (set) {
        NSDictionary *profiles = @{(__bridge id)kColorSyncDeviceDefaultProfileID: file, (__bridge id)kColorSyncProfileUserScope: (__bridge id)kCFPreferencesCurrentUser};
        set = ColorSyncDeviceSetCustomProfiles(kColorSyncDisplayDeviceClass, uuid, (__bridge CFDictionaryRef)profiles);
    }
    CFRelease(uuid);
    NSLog(@"BaldurColour: panel profile %@: %@", key, set ? @"set" : @"NOT set");
    if (set) [kept setObject:key forKey:@"PanelProfile"];
}

@interface KeyboardButton : NSView
@property(copy) void (^pressed)(void);
@property NSPoint grabbed;
@property BOOL dragged;
@end

@implementation KeyboardButton
- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    [[NSColor colorWithWhite:0.15 alpha:0.75] setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSInsetRect(self.bounds, 1, 1)] fill];
    NSImageSymbolConfiguration *look = [[NSImageSymbolConfiguration configurationWithPointSize:20 weight:NSFontWeightRegular]
        configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithPaletteColors:@[NSColor.whiteColor]]];
    NSImage *symbol = [[NSImage imageWithSystemSymbolName:@"keyboard" accessibilityDescription:say(@"Keyboard", @"键盘")] imageWithSymbolConfiguration:look];
    const NSSize size = symbol.size;
    [symbol drawInRect:NSMakeRect(NSMidX(self.bounds) - size.width / 2, NSMidY(self.bounds) - size.height / 2, size.width, size.height)];
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)mouseDown:(NSEvent *)event {
    self.grabbed = event.locationInWindow;
    self.dragged = NO;
    self.alphaValue = 0.6;
}
- (void)mouseDragged:(NSEvent *)event {
    (void)event;
    const NSPoint at = NSEvent.mouseLocation, home = self.window.frame.origin;
    const NSPoint to = NSMakePoint(at.x - self.grabbed.x, at.y - self.grabbed.y);
    if (!self.dragged && fabs(to.x - home.x) < 8 && fabs(to.y - home.y) < 8) return;     // a finger is never quite still
    self.dragged = YES;
    const NSRect room = self.window.screen.visibleFrame;
    const NSSize size = self.window.frame.size;
    [self.window setFrameOrigin:NSMakePoint(fmin(fmax(to.x, NSMinX(room)), NSMaxX(room) - size.width),
                                            fmin(fmax(to.y, NSMinY(room)), NSMaxY(room) - size.height))];
}
- (void)mouseUp:(NSEvent *)event {
    (void)event;
    self.alphaValue = 1;
    if (!self.dragged) self.pressed();
    else [NSUserDefaults.standardUserDefaults setObject:NSStringFromPoint(self.window.frame.origin) forKey:@"KeyboardButtonOrigin"];
}
@end

static NSPanel *keyboardButton(void (^pressed)(void)) {
    enum { kSize = 48 };
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, kSize, kSize)
        styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel backing:NSBackingStoreBuffered defer:NO];
    panel.level = CGWindowLevelForKey(kCGAssistiveTechHighWindowLevelKey);
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary |
        NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;
    panel.opaque = NO;
    panel.backgroundColor = NSColor.clearColor;
    panel.hasShadow = YES;
    panel.hidesOnDeactivate = NO;
    panel.becomesKeyOnlyIfNeeded = YES;
    KeyboardButton *button = [[KeyboardButton alloc] initWithFrame:NSMakeRect(0, 0, kSize, kSize)];
    button.pressed = pressed;
    panel.contentView = button;
    const NSRect room = NSScreen.mainScreen.visibleFrame;
    NSPoint origin = NSMakePoint(NSMaxX(room) - kSize - 10, NSMidY(room));       // above where the keyboard comes up
    NSString *kept = [NSUserDefaults.standardUserDefaults stringForKey:@"KeyboardButtonOrigin"];
    if (kept && NSContainsRect(room, (NSRect){NSPointFromString(kept), {kSize, kSize}})) origin = NSPointFromString(kept);
    [panel setFrameOrigin:origin];
    return panel;
}

// The light ring's service (package/BaldurRing), or 0: not in this kernel, not asked for (baldur-ring), or ended after a fault.
static io_service_t ringService(void) {
    const io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("BaldurRing"));
    id ready = service ? CFBridgingRelease(IORegistryEntryCreateCFProperty(service, CFSTR("BaldurRingReady"), kCFAllocatorDefault, 0)) : nil;
    if ([ready isEqual:@YES]) return service;
    if (service) IOObjectRelease(service);
    return 0;
}
static BOOL tellRing(NSDictionary *wish) {
    const io_service_t service = ringService();
    const kern_return_t result = service ? IORegistryEntrySetCFProperties(service, (__bridge CFDictionaryRef)wish) : KERN_FAILURE;
    if (service && result) NSLog(@"BaldurMenu: ring -> %x", result);
    if (service) IOObjectRelease(service);
    return result == KERN_SUCCESS;
}

// The kernel drivers of this board listen at the backlight's service (package/BaldurBacklight).
static BOOL tellKernel(NSString *name, id value) {
    if ([name hasPrefix:@"BaldurRing"]) return tellRing(@{name: value});
    if ([name isEqual:@"BaldurClick"] || [name isEqual:@"BaldurHapticStrength"]) {     // package/BaldurHaptics has a service of its own
        const io_service_t motors = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("BaldurHaptics"));
        const kern_return_t result = motors ? IORegistryEntrySetCFProperties(motors, (__bridge CFDictionaryRef)@{name: value}) : KERN_FAILURE;
        if (motors) IOObjectRelease(motors);
        return result == KERN_SUCCESS;
    }
    static io_service_t service;
    if (!service) service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleARMBacklight"));
    if (!service) service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("BaldurBacklight"));
    const kern_return_t result = service ? IORegistryEntrySetCFProperties(service, (__bridge CFDictionaryRef)@{name: value}) : KERN_FAILURE;
    if (result) NSLog(@"BaldurMenu: %@ -> %x (service %d)", name, result, service != 0);
    return result == KERN_SUCCESS;
}

// Whether the kernel can tell four directions (baldur-portrait=1, package/BaldurGopDisplay/PanelHold.cpp).
static BOOL portraitPossible(void) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleARMBacklight"));
    if (!service) service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("BaldurBacklight"));
    id there = service ? CFBridgingRelease(IORegistryEntryCreateCFProperty(service, CFSTR("BaldurPortrait"), kCFAllocatorDefault, 0)) : nil;
    if (service) IOObjectRelease(service);
    return [there isEqual:@YES];
}

// Whether the kernel can put the keyboard below a lifted picture (docs/baldur-keyboard.md): -1 no, else whether it does so until somebody has chosen.
static int liftIsStandard(void) {
    struct BaldurLiftReady ready;
    size_t bytes = sizeof ready;
    return sysctlbyname("debug.baldur_lift", &ready, &bytes, NULL, 0) || bytes != sizeof ready ? -1 : ready.standard != 0;
}

// The battery's service (package/BaldurPlatform). Its charge limit is macOS's own setting; "rest at this charge" is ours.
static NSDictionary *battery(void) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    CFMutableDictionaryRef found = NULL;
    if (service) (void)IORegistryEntryCreateCFProperties(service, &found, kCFAllocatorDefault, 0);
    if (service) IOObjectRelease(service);
    return CFBridgingRelease(found);
}
static BOOL tellBattery(NSString *name, id value) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    const kern_return_t result = service ? IORegistryEntrySetCFProperties(service, (__bridge CFDictionaryRef)@{name: value}) : KERN_FAILURE;
    if (service) IOObjectRelease(service);
    if (result) NSLog(@"BaldurMenu: %@ -> %x", name, result);
    return result == KERN_SUCCESS;
}

// Dark when nobody has touched anything for a while. Not macOS's own display sleep: that locks the screen, and there is no keyboard to type
// the password on. A film or a call keeps the panel lit, as it does on every Mac.
static BOOL somethingPlays(void) {
    CFDictionaryRef found = NULL;
    if (IOPMCopyAssertionsStatus(&found) != kIOReturnSuccess || !found) return NO;
    NSDictionary *status = CFBridgingRelease(found);
    return [status[(__bridge NSString *)kIOPMAssertPreventUserIdleDisplaySleep] intValue] > 0 || [status[(__bridge NSString *)kIOPMAssertionTypeNoDisplaySleep] intValue] > 0;
}

@interface BaldurMenu : NSObject <NSApplicationDelegate, NSMenuDelegate>
@property(strong) NSStatusItem *item;
@property(strong) NSMenuItem *gpuBudget;
@property(strong) NSMenu *angles;
@property(strong) NSMenuItem *automatic, *floating, *apple, *lift, *bySensor, *portrait, *white, *torch, *ring, *ringOnCable;
@property(strong) NSMenu *sounds, *clicks, *ringColours;
@property(strong) NSMenuItem *charge, *chargeState, *rest;
@property(strong) NSMenu *minutes;
@property(strong) NSTimer *watch;
@property BOOL dark, told, clicksTold, ringTold;
@property(strong) NSPanel *button;
@end

@implementation BaldurMenu
- (void)run:(NSString *)tool args:(NSArray<NSString *> *)args {
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:[@"/private/var/ngpu/bin/" stringByAppendingString:tool]];
    task.arguments = args;
    NSError *error = nil;
    if (![task launchAndReturnError:&error]) NSLog(@"BaldurMenu: %@: %@", tool, error);
}
// A choice closes the menu, as in every macOS menu; by touch the user often sets several things in a row (the owner, 28 December), so after a choice that only
// switches something the menu comes back. Entries that open something else (the keyboard, the settings, pairing) or turn the picture over close it as before.
- (void)keep { dispatch_async(dispatch_get_main_queue(), ^{ [self.item.button performClick:nil]; }); }
- (void)turn:(NSMenuItem *)sender { [self run:@"baldur-rotated" args:@[@"--set", @(sender.tag).stringValue]]; [self keep]; }
- (void)keyboard:(id)sender { (void)sender; notify_post("org.baldur.osk.toggle"); }     // it runs already: at once
- (BOOL)keyboardSetting:(NSString *)name otherwise:(BOOL)otherwise {
    CFPreferencesAppSynchronize(CFSTR("org.baldur.osk"));
    Boolean known = false, on = CFPreferencesGetAppBooleanValue((__bridge CFStringRef)name, CFSTR("org.baldur.osk"), &known);
    return known ? on : otherwise;
}
- (BOOL)keyboardIsAutomatic { return [self keyboardSetting:@"AutoShow" otherwise:YES]; }
- (BOOL)keyboardIsApple { return [self keyboardSetting:@"AppleKeyboard" otherwise:NO]; }
- (void)apple:(id)sender { (void)sender; [self run:@"baldur-osk" args:@[@"--keyboard", self.keyboardIsApple ? @"own" : @"apple"]]; [self keep]; }
- (BOOL)keyboardLifts { return [self keyboardSetting:@"Lift" otherwise:liftIsStandard() > 0]; }
- (void)lift:(id)sender { (void)sender; [self run:@"baldur-osk" args:@[@"--lift", self.keyboardLifts ? @"off" : @"on"]]; [self keep]; }
- (void)automatic:(id)sender { (void)sender; [self run:@"baldur-osk" args:@[@"--auto", self.keyboardIsAutomatic ? @"off" : @"on"]]; [self keep]; }
- (BOOL)buttonWanted { return ![NSUserDefaults.standardUserDefaults boolForKey:@"KeyboardButtonHidden"]; }
- (void)showButton {
    if (!self.buttonWanted) {
        [self.button orderOut:nil];
        return;
    }
    if (!self.button) {
        __weak BaldurMenu *menu = self;
        self.button = keyboardButton(^{ [menu keyboard:nil]; });
    }
    [self.button orderFrontRegardless];
}
- (void)floating:(id)sender {
    (void)sender;
    [NSUserDefaults.standardUserDefaults setBool:self.buttonWanted forKey:@"KeyboardButtonHidden"];
    [self showButton];
    [self keep];
}
- (NSInteger)darkAfter {                                         // minutes; 0: never
    NSNumber *kept = [NSUserDefaults.standardUserDefaults objectForKey:@"DarkAfterMinutes"];
    return kept ? kept.integerValue : 5;
}
- (void)chooseMinutes:(NSMenuItem *)sender { [NSUserDefaults.standardUserDefaults setInteger:sender.tag forKey:@"DarkAfterMinutes"]; [self keep]; }
- (void)look:(NSTimer *)timer {
    (void)timer;
    const double idle = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGAnyInputEventType);
    const NSInteger minutes = self.darkAfter;
    if (!self.clicksTold) self.clicksTold = tellKernel(@"BaldurHapticStrength", @(self.click));
    if (!self.ringTold) self.ringTold = tellRing(self.ringWish);
    if (!self.told) {
        [self sensor:nil];
        if (self.told && !self.whiteIsD65) tellKernel(@"BaldurWhiteD65", @NO);
        if (self.told && self.sound != 2) tellKernel(@"BaldurSound", @(self.sound));
    }
    // The kernel lights the panel itself at a touch; this is for keyboards and mice, which it does not see.
    const BOOL dark = minutes && idle >= minutes * 60 && (self.dark || !somethingPlays());
    if (dark != self.dark && tellKernel(@"BaldurIdleDark", @(dark))) self.dark = dark;
    self.watch = [NSTimer scheduledTimerWithTimeInterval:self.dark ? 0.5 : 5 target:self selector:@selector(look:) userInfo:nil repeats:NO];
    self.watch.tolerance = self.dark ? 0.1 : 2;
}
- (void)portrait:(id)sender { (void)sender; [self run:@"baldur-rotated" args:@[@"--portrait", portraitAllowed() ? @"off" : @"on"]]; [self keep]; }
- (void)turnOver:(id)sender { (void)sender; tellKernel(@"BaldurTurn", @0); }
- (BOOL)turnsBySensor { return ![NSUserDefaults.standardUserDefaults boolForKey:@"TurnLocked"]; }
- (void)sensor:(id)sender {
    if (sender) [NSUserDefaults.standardUserDefaults setBool:self.turnsBySensor forKey:@"TurnLocked"];
    self.told = tellKernel(@"BaldurTurnBySensor", @(self.turnsBySensor));      // the backlight's service comes half a minute after the desktop
    if (sender) [self keep];
}
// D65, what pictures and the web are made for; without it the panel's own, bluer white.
- (BOOL)whiteIsD65 { return ![NSUserDefaults.standardUserDefaults boolForKey:@"PanelWhite"]; }
- (void)white:(id)sender {
    (void)sender;
    [NSUserDefaults.standardUserDefaults setBool:self.whiteIsD65 forKey:@"PanelWhite"];
    tellKernel(@"BaldurWhiteD65", @(self.whiteIsD65));
    [self keep];
}
// What the built-in speakers do with the sound (package/BaldurAudio/hal/SpeakerEffect.h).
- (NSInteger)sound {
    NSNumber *kept = [NSUserDefaults.standardUserDefaults objectForKey:@"Sound"];
    return [kept isKindOfClass:NSNumber.class] && kept.integerValue >= 0 && kept.integerValue <= 3 ? kept.integerValue : 2;
}
- (void)chooseSound:(NSMenuItem *)sender {
    [NSUserDefaults.standardUserDefaults setInteger:sender.tag forKey:@"Sound"];
    tellKernel(@"BaldurSound", @(sender.tag));
    [self keep];
}
- (void)restBattery:(id)sender { (void)sender; tellBattery(@"BaldurHoldCharge", @(self.rest.state != NSControlStateValueOn)); [self keep]; }
- (void)chargeLimit:(id)sender {
    (void)sender;
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.Battery-Settings.extension"]];
}
- (void)showCharge {
    NSDictionary *b = battery();
    self.charge.hidden = !b[@"BaldurChargeLimit"];                              // the kernel has no charge limit (baldur-charge)
    if (self.charge.hidden) return;
    const int limit = [b[@"BaldurChargeLimit"] intValue], percent = [b[@"CurrentCapacity"] intValue];
    const double watts = [b[@"PowerTelemetryData"][@"BatteryPower"] doubleValue] / 1000;
    NSString *doing = [b[@"BaldurChargeState"] isEqual:@"holding"] ? say(@"on the cable, the battery rests", @"外接供电，电池不充不放") :
        [b[@"IsCharging"] boolValue] ? say(@"charging", @"充电中") : [b[@"ExternalConnected"] boolValue] ? say(@"on the cable", @"外接供电") : say(@"on the battery", @"电池供电");
    NSString *line = [NSString stringWithFormat:@"%d %%, %@, %+.1f W", percent, doing, watts];
    self.chargeState.title = limit ? [line stringByAppendingFormat:say(@", limit %d %%", @"，上限 %d %%"), limit] : line;
    self.rest.state = [b[@"BaldurHoldCharge"] boolValue] ? NSControlStateValueOn : NSControlStateValueOff;
}
// The motors behind the on-screen keyboard's keys: 0 off, 1 light, 2 medium, 3 strong.
- (NSInteger)click {
    NSNumber *kept = [NSUserDefaults.standardUserDefaults objectForKey:@"Click"];
    return [kept isKindOfClass:NSNumber.class] && kept.integerValue >= 0 && kept.integerValue <= 3 ? kept.integerValue : 2;
}
- (void)chooseClick:(NSMenuItem *)sender {
    [NSUserDefaults.standardUserDefaults setInteger:sender.tag forKey:@"Click"];
    self.clicksTold = tellKernel(@"BaldurHapticStrength", @(sender.tag));
    tellKernel(@"BaldurClick", @1);      // to feel it
    [self keep];
}
- (void)chooseTorch:(NSMenuItem *)sender {
    const int error = torch_set((int)sender.tag);
    [self keep];
    if (!error) return;
    NSLog(@"BaldurMenu: torch %ld -> %s", (long)sender.tag, strerror(error));
    NSBeep();
}
// Not kept: the kernel switches it off by itself, after ten minutes at the latest.
- (void)showTorch {
    const int level = torch_level();
    self.torch.hidden = level < 0;                                             // no torch in this kernel (baldur-torch)
    self.torch.state = level > 0 ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSMenuItem *entry in self.torch.submenu.itemArray) entry.state = entry.tag == level ? NSControlStateValueOn : NSControlStateValueOff;
}
// The light ring around the rear camera (package/BaldurRing): off until somebody chooses; kept.
- (NSDictionary *)ringWish {
    NSUserDefaults *own = NSUserDefaults.standardUserDefaults;
    return ring_wish([own objectForKey:@"RingMode"], [own objectForKey:@"RingColour"], [own objectForKey:@"RingOnlyOnCable"]);
}
- (void)tellRingChoice {
    self.ringTold = tellRing(self.ringWish);
    [self keep];
}
- (void)chooseRing:(NSMenuItem *)sender { [NSUserDefaults.standardUserDefaults setInteger:sender.tag forKey:@"RingMode"]; [self tellRingChoice]; }
- (void)chooseRingColour:(NSMenuItem *)sender {
    [NSUserDefaults.standardUserDefaults setInteger:sender.tag forKey:@"RingColour"];
    [NSUserDefaults.standardUserDefaults setInteger:kRingOne forKey:@"RingMode"];
    [self tellRingChoice];
}
- (void)ringOnCable:(id)sender {
    (void)sender;
    [NSUserDefaults.standardUserDefaults setBool:self.ringOnCable.state != NSControlStateValueOn forKey:@"RingOnlyOnCable"];
    [self tellRingChoice];
}
- (void)showRing {
    const io_service_t service = ringService();
    self.ring.hidden = !service;
    if (service) IOObjectRelease(service);
    NSDictionary *wish = self.ringWish;
    const NSInteger mode = [wish[@"BaldurRingMode"] integerValue], colour = [wish[@"BaldurRingColour"] integerValue];
    self.ring.state = mode ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSMenuItem *entry in self.ring.submenu.itemArray)
        if (entry != self.ringOnCable) entry.state = !entry.separatorItem && entry.tag == mode ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSMenuItem *entry in self.ringColours.itemArray) entry.state = mode == kRingOne && entry.tag == colour ? NSControlStateValueOn : NSControlStateValueOff;
    self.ringOnCable.state = [wish[@"BaldurRingOnlyOnCable"] boolValue] ? NSControlStateValueOn : NSControlStateValueOff;
}
// Restarts the tablet and leaves the start menu a mark that Android is wanted: in the power chip, so that it outlives a lost supply (BaldurLab/NextStart.h).
// An app may stop a restart (an unsaved text): then the mark goes again, or the next ordinary restart would surprise somebody.
static BOOL androidNext(int on) { return !sysctlbyname("debug.baldur_next_android", NULL, NULL, &on, sizeof on); }
- (void)toAndroid:(id)sender {
    (void)sender;
    NSAlert *ask = [NSAlert new];
    ask.messageText = say(@"Restart into Android?", @"重启到 Android？");
    ask.informativeText = say(@"macOS closes all apps and restarts. The start menu then chooses Android by itself, this one time; it takes about a minute and a half.",
                              @"macOS 会关闭所有 App 并重启。开机菜单会自动选 Android，只有这一次，之后照常。大约需要一分半钟。");
    [ask addButtonWithTitle:say(@"Restart", @"重启")];
    [ask addButtonWithTitle:say(@"Cancel", @"取消")];
    [NSApp activateIgnoringOtherApps:YES];
    if ([ask runModal] != NSAlertFirstButtonReturn) return;
    NSError *error = nil;
    if (androidNext(1)) {
        NSAppleEventDescriptor *to = [NSAppleEventDescriptor descriptorWithBundleIdentifier:@"com.apple.loginwindow"];
        NSAppleEventDescriptor *event = [NSAppleEventDescriptor appleEventWithEventClass:kCoreEventClass eventID:kAERestart targetDescriptor:to
                                                                               returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
        [event sendEventWithOptions:NSAppleEventSendWaitForReply | NSAppleEventSendNeverInteract timeout:10 error:&error];
        if (!error) {
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ androidNext(0); });
            return;
        }
        NSLog(@"Y700: the restart was refused: %ld", (long)error.code);
        androidNext(0);
    }
    NSAlert *no = [NSAlert new];
    no.messageText = say(@"The restart did not work", @"没能重启");
    no.informativeText = say(@"Restart from the Apple menu and choose Android with Volume Up in the start menu.", @"请从苹果菜单重启，在开机菜单里按音量上键选择 Android。");
    [no runModal];
}
- (void)pair:(id)sender { (void)sender; [self run:@"baldur-bt-pair" args:@[]]; }
// A session-only kernel policy. The same menu also ships on older kernels.
static const char kBudgetNode[] = "debug.baldur_gpu_budget";
- (int)readGpuBudget {
    int value = -1;
    size_t size = sizeof value;
    if (sysctlbyname(kBudgetNode, &value, &size, NULL, 0) ||
        size != sizeof value || (value != 0 && value != 1)) {
        self.gpuBudget.hidden = YES;
        return -1;
    }
    self.gpuBudget.hidden = NO;
    self.gpuBudget.state = value ? NSControlStateValueOn : NSControlStateValueOff;
    return value;
}
- (void)gpuBudgetError:(int)error {
    NSAlert *alert = [NSAlert new];
    alert.messageText = say(@"Could not change desktop priority", @"未能更改桌面流畅优先设置");
    alert.informativeText = error == EPERM || error == EACCES
        ? say(@"Only the active console user or root can change this setting.", @"仅当前桌面用户或 root 可以更改此设置。")
        : say(@"Open the menu again to check the current setting.", @"请重新打开菜单查看当前设置。");
    [alert runModal];
}
- (void)toggleGpuBudget:(id)sender {
    (void)sender;
    const int current = [self readGpuBudget];
    if (current < 0) { [self gpuBudgetError:ENXIO]; return; }
    int target = !current;
    const int error = sysctlbyname(kBudgetNode, NULL, NULL, &target, sizeof target) ? errno : 0;
    const int actual = [self readGpuBudget];
    if (error || actual != target) { [self gpuBudgetError:error]; return; }
    [self keep];
}
- (void)menuNeedsUpdate:(NSMenu *)menu {
    [self readGpuBudget];
    (void)menu;
    [self showCharge];
    [self showTorch];
    [self showRing];
    self.automatic.state = self.keyboardIsAutomatic ? NSControlStateValueOn : NSControlStateValueOff;
    self.apple.state = self.keyboardIsApple ? NSControlStateValueOn : NSControlStateValueOff;
    self.lift.hidden = liftIsStandard() < 0 || self.keyboardIsApple;
    self.lift.state = self.keyboardLifts ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSMenuItem *entry in self.sounds.itemArray) entry.state = entry.tag == self.sound ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSMenuItem *entry in self.clicks.itemArray) entry.state = entry.tag == self.click ? NSControlStateValueOn : NSControlStateValueOff;
    self.white.state = self.whiteIsD65 ? NSControlStateValueOn : NSControlStateValueOff;
    self.bySensor.state = self.turnsBySensor ? NSControlStateValueOff : NSControlStateValueOn;
    self.portrait.hidden = !portraitPossible();
    self.portrait.state = portraitAllowed() ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSMenuItem *entry in self.minutes.itemArray) entry.state = entry.tag == self.darkAfter ? NSControlStateValueOn : NSControlStateValueOff;
    self.floating.state = self.buttonWanted ? NSControlStateValueOn : NSControlStateValueOff;
    int shown = (int)(CGDisplayRotation(CGMainDisplayID()) + 0.5) % 360;
    CGRect bounds = CGDisplayBounds(CGMainDisplayID());
    BOOL wide = (bounds.size.width > bounds.size.height) == (shown % 180 == 0);   // the display itself is landscape
    for (NSMenuItem *entry in self.angles.itemArray) {
        entry.state = entry.tag == shown ? NSControlStateValueOn : NSControlStateValueOff;
        BOOL landscape = (entry.tag % 180 == 0) == wide;
        entry.image = menu_icon(landscape ? kIconLandscape : kIconPortrait);
        entry.title = [NSString stringWithFormat:@"%@ %ld°", landscape ? say(@"Landscape", @"横屏") : say(@"Portrait", @"竖屏"), (long)entry.tag];
    }
}
- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    self.item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    self.item.button.title = @"Y700";
    NSMenu *menu = [NSMenu new];
    menu.delegate = self;
    self.angles = [NSMenu new];
    for (int angle = 0; angle < 360; angle += 90) {
        NSMenuItem *entry = [self.angles addItemWithTitle:[NSString stringWithFormat:@"%d°", angle] action:@selector(turn:) keyEquivalent:@""];
        entry.target = self;
        entry.tag = angle;
    }
    with_icon([menu addItemWithTitle:say(@"Screen Orientation", @"屏幕方向") action:nil keyEquivalent:@""], kIconAngles).submenu = self.angles;
    with_icon([menu addItemWithTitle:say(@"Turn the Picture Upside Down", @"画面翻转 180°") action:@selector(turnOver:) keyEquivalent:@""], kIconTurnOver).target = self;
    self.bySensor = [menu addItemWithTitle:say(@"Lock Screen Orientation", @"锁定屏幕方向") action:@selector(sensor:) keyEquivalent:@""];
    self.bySensor.image = menu_icon(kIconLock);
    self.bySensor.target = self;
    self.portrait = [menu addItemWithTitle:say(@"Allow Portrait", @"允许竖屏") action:@selector(portrait:) keyEquivalent:@""];
    self.portrait.image = menu_icon(kIconPortrait);
    self.portrait.target = self;
    self.minutes = [NSMenu new];
    for (NSNumber *n in @[@1, @2, @5, @10, @30, @0]) {
        NSString *title = n.intValue ? [NSString stringWithFormat:say(@"After %@ min", @"%@ 分钟后"), n] : say(@"Never", @"从不");
        NSMenuItem *entry = [self.minutes addItemWithTitle:title action:@selector(chooseMinutes:) keyEquivalent:@""];
        entry.target = self;
        entry.tag = n.intValue;
    }
    with_icon([menu addItemWithTitle:say(@"Screen Off When Idle", @"闲置时熄屏") action:nil keyEquivalent:@""], kIconIdle).submenu = self.minutes;
    self.white = [menu addItemWithTitle:say(@"Standard White (D65)", @"标准白色（D65，偏暖更准）") action:@selector(white:) keyEquivalent:@""];
    self.white.image = menu_icon(kIconWhite);
    self.white.target = self;
    self.sounds = [NSMenu new];
    self.gpuBudget = [menu addItemWithTitle:say(@"Prioritize Desktop Smoothness", @"桌面流畅优先")
                                     action:@selector(toggleGpuBudget:) keyEquivalent:@""];
    self.gpuBudget.image = menu_icon(kIconGpuBudget);
    self.gpuBudget.target = self;
    self.gpuBudget.toolTip = say(@"May slow apps under load. Resets on restart.", @"高负载时可能降低应用速度，重启后恢复默认");
    [self readGpuBudget];
    NSArray<NSString *> *names = @[say(@"Off", @"关闭（原声）"), say(@"Speaker Correction Only", @"仅喇叭校正"), say(@"Music", @"音乐"), say(@"Film and Voices", @"影院（人声更清楚，声场更宽）")];
    for (NSInteger i = 0; i < 4; ++i) {
        NSMenuItem *entry = [self.sounds addItemWithTitle:names[i] action:@selector(chooseSound:) keyEquivalent:@""];
        entry.image = menu_icon(kSoundIcons[i]);
        entry.tag = i;
        entry.target = self;
    }
    [menu addItem:NSMenuItem.separatorItem];
    with_icon([menu addItemWithTitle:say(@"Sound Effect", @"音效") action:nil keyEquivalent:@""], kIconSound).submenu = self.sounds;
    NSMenu *levels = [NSMenu new];
    NSArray<NSString *> *lights = @[say(@"Off", @"关闭"), say(@"Low", @"弱"), say(@"Middle", @"中"), say(@"High", @"强")];
    for (NSInteger i = 0; i < kTorchLevels; ++i) {
        NSMenuItem *entry = [levels addItemWithTitle:lights[i] action:@selector(chooseTorch:) keyEquivalent:@""];
        entry.tag = i;
        entry.target = self;
    }
    self.torch = [menu addItemWithTitle:say(@"Torch", @"手电筒") action:nil keyEquivalent:@""];
    self.torch.image = menu_icon(kIconTorch);
    self.torch.submenu = levels;
    NSMenu *ring = [NSMenu new];
    NSArray<NSString *> *looks = @[say(@"Off", @"关闭"), say(@"One Colour", @"单色"), say(@"Battery (Breathes While Charging)", @"电量（充电时呼吸）"),
                                   say(@"Temperature", @"温度（由冷到热）"), say(@"Slow Colour Cycle", @"缓慢变色"), say(@"Rotating Colours", @"旋转彩色")];
    self.ringColours = [NSMenu new];
    for (int i = 0; i < kRingColourCount; ++i) {
        NSMenuItem *entry = [self.ringColours addItemWithTitle:say(kRingColours[i].en, kRingColours[i].zh) action:@selector(chooseRingColour:) keyEquivalent:@""];
        entry.image = menu_colour(kRingColours[i].rgb);
        entry.tag = kRingColours[i].rgb;
        entry.target = self;
    }
    for (NSInteger i = 0; i < kRingModes; ++i) {
        NSMenuItem *entry = [ring addItemWithTitle:looks[i] action:i == kRingOne ? nil : @selector(chooseRing:) keyEquivalent:@""];
        entry.image = menu_icon(kRingIcons[i]);
        entry.tag = i;
        entry.target = self;
        if (i == kRingOne) entry.submenu = self.ringColours;
    }
    [ring addItem:NSMenuItem.separatorItem];
    self.ringOnCable = [ring addItemWithTitle:say(@"Only While Charging", @"仅充电时亮") action:@selector(ringOnCable:) keyEquivalent:@""];
    self.ringOnCable.image = menu_icon(kIconRest);
    self.ringOnCable.target = self;
    self.ring = [menu addItemWithTitle:say(@"Camera Light Ring", @"摄像头灯环") action:nil keyEquivalent:@""];
    self.ring.image = menu_icon(kIconRing);
    self.ring.submenu = ring;
    NSMenu *charge = [NSMenu new];
    self.chargeState = [charge addItemWithTitle:@"" action:nil keyEquivalent:@""];
    self.chargeState.image = menu_icon(@"bolt");
    self.rest = [charge addItemWithTitle:say(@"Rest the Battery at This Charge", @"旁路供电（电池停在当前电量）") action:@selector(restBattery:) keyEquivalent:@""];
    self.rest.image = menu_icon(kIconRest);
    self.rest.target = self;
    with_icon([charge addItemWithTitle:say(@"Charge Limit…", @"充电上限…") action:@selector(chargeLimit:) keyEquivalent:@""], kIconLimit).target = self;
    [menu addItem:NSMenuItem.separatorItem];
    self.charge = [menu addItemWithTitle:say(@"Battery", @"电池") action:nil keyEquivalent:@""];
    self.charge.image = menu_icon(kIconCharge);
    self.charge.submenu = charge;
    [menu addItem:NSMenuItem.separatorItem];
    with_icon([menu addItemWithTitle:say(@"Show or Hide Keyboard", @"显示/隐藏屏幕键盘") action:@selector(keyboard:) keyEquivalent:@""], kIconKeyboard).target = self;
    self.automatic = [menu addItemWithTitle:say(@"Keyboard Opens in Text Fields", @"点输入框时自动弹出键盘") action:@selector(automatic:) keyEquivalent:@""];
    self.automatic.image = menu_icon(kIconAutomatic);
    self.automatic.target = self;
    self.lift = [menu addItemWithTitle:say(@"Lift the Picture above the Keyboard", @"键盘弹出时整个画面上移") action:@selector(lift:) keyEquivalent:@""];
    self.lift.image = menu_icon(kIconLift);
    self.lift.target = self;
    self.apple = [menu addItemWithTitle:say(@"Use Apple's Accessibility Keyboard", @"使用苹果的辅助功能键盘") action:@selector(apple:) keyEquivalent:@""];
    self.apple.image = menu_icon(kIconApple);
    self.apple.target = self;
    self.floating = [menu addItemWithTitle:say(@"Keyboard Button on the Screen", @"屏幕上的键盘按钮") action:@selector(floating:) keyEquivalent:@""];
    self.floating.image = menu_icon(kIconFloating);
    self.floating.target = self;
    self.clicks = [NSMenu new];
    NSArray<NSString *> *strengths = @[say(@"Off", @"关闭"), say(@"Light", @"轻"), say(@"Medium", @"中"), say(@"Strong", @"强")];
    for (NSInteger i = 0; i < 4; ++i) {
        NSMenuItem *entry = [self.clicks addItemWithTitle:strengths[i] action:@selector(chooseClick:) keyEquivalent:@""];
        entry.tag = i;
        entry.target = self;
    }
    with_icon([menu addItemWithTitle:say(@"Keyboard Vibration", @"键盘振动") action:nil keyEquivalent:@""], kIconClick).submenu = self.clicks;
    [menu addItem:NSMenuItem.separatorItem];
    with_icon([menu addItemWithTitle:say(@"Pair Bluetooth Keyboard/Mouse", @"配对蓝牙键盘/鼠标") action:@selector(pair:) keyEquivalent:@""], kIconPair).target = self;
    [menu addItem:NSMenuItem.separatorItem];
    int next = 0;
    size_t nextBytes = sizeof next;
    if (!sysctlbyname("debug.baldur_next_android", &next, &nextBytes, NULL, 0)) {
        with_icon([menu addItemWithTitle:say(@"Restart into Android…", @"重启到 Android…") action:@selector(toAndroid:) keyEquivalent:@""], kIconAndroid).target = self;
        [menu addItem:NSMenuItem.separatorItem];
    }
    char words[4096] = "";
    size_t bytes = sizeof words - 1;
    if (sysctlbyname("kern.bootargs", words, &bytes, NULL, 0)) words[0] = 0;
    with_icon([menu addItemWithTitle:menu_version(say(@"Version", @"版本"), menu_build(@(words))) action:nil keyEquivalent:@""], kIconVersion);
    menu_show_icons(menu);
    self.item.menu = menu;
    [self showButton];
    panelProfile();
    [self sensor:nil];
    [self look:nil];
    // Turned or resized: back into the picture.
    [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil queue:NSOperationQueue.mainQueue
                                                usingBlock:^(NSNotification *changed) {
        (void)changed;
        [self.button orderOut:nil];
        self.button = nil;
        [self showButton];
    }];
}
@end

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--colours")) @autoreleasepool {       // for a test's report: what macOS takes the panel for
        CGColorSpaceRef space = CGDisplayCopyColorSpace(CGMainDisplayID());
        if (!space) return 1;
        NSData *profile = space ? CFBridgingRelease(CGColorSpaceCopyICCData(space)) : nil;
        printf("panel: %s, profile of %lu bytes, wide %d\n", [(__bridge_transfer NSString *)CFCopyDescription(space) UTF8String], (unsigned long)profile.length,
               [NSScreen.mainScreen canRepresentDisplayGamut:NSDisplayGamutP3]);
        printf("%s\n", [profile base64EncodedStringWithOptions:0].UTF8String);
        NSColorSpace *own = space ? [[NSColorSpace alloc] initWithCGColorSpace:space] : nil;
        for (int i = 0; own && i < 4; ++i) {
            NSColor *c = [[NSColor colorWithSRGBRed:i == 0 || i == 3 green:i == 1 || i == 3 blue:i == 2 || i == 3 alpha:1] colorUsingColorSpace:own];
            printf("sRGB %s is %.0f %.0f %.0f\n", (const char *[]){"red", "green", "blue", "white"}[i], 255 * c.redComponent, 255 * c.greenComponent, 255 * c.blueComponent);
        }
        CGColorSpaceRelease(space);
        return 0;
    }

    @autoreleasepool {
        if (argc == 4 && !strcmp(argv[1], "--tell"))                 // for tests: Y700 --tell BaldurIdleDark yes, --tell BaldurTurn 270
            return !tellKernel(@(argv[2]), !strcmp(argv[3], "yes") ? @YES : !strcmp(argv[3], "no") ? @NO : (id)@(atoi(argv[3])));
        if (argc == 4 && !strcmp(argv[1], "--battery"))              // for tests: --battery BaldurHoldCharge yes, --battery BaldurChargeLimit 80
            return !tellBattery(@(argv[2]), !strcmp(argv[3], "yes") ? @YES : !strcmp(argv[3], "no") ? @NO : (id)@(atoi(argv[3])));
        NSApplication *app = NSApplication.sharedApplication;
        stillWallpaper();
        if (!hardwareGpu()) return 0;
        BaldurMenu *delegate = [BaldurMenu new];
        app.delegate = delegate;
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp run];
    }
    return 0;
}
