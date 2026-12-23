// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700.app: a menu bar item for what a tablet without keyboard and mouse needs at hand: the screen's angle (baldur-rotated) and the
// on-screen keyboard (baldur-osk). Both tools are in the same addon and do the work; this only tells them.
#import <AppKit/AppKit.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <notify.h>
#include "HardwareGpu.h"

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

// The kernel drivers of this board listen at the backlight's service (package/BaldurBacklight).
static BOOL tellKernel(NSString *name, id value) {
    static io_service_t service;
    if (!service) service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleARMBacklight"));
    if (!service) service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("BaldurBacklight"));
    const kern_return_t result = service ? IORegistryEntrySetCFProperties(service, (__bridge CFDictionaryRef)@{name: value}) : KERN_FAILURE;
    if (result) NSLog(@"BaldurMenu: %@ -> %x (service %d)", name, result, service != 0);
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
@property(strong) NSMenu *angles;
@property(strong) NSMenuItem *automatic, *floating, *apple, *bySensor;
@property(strong) NSMenu *minutes;
@property(strong) NSTimer *watch;
@property BOOL dark, told;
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
- (void)turn:(NSMenuItem *)sender { [self run:@"baldur-rotated" args:@[@"--set", @(sender.tag).stringValue]]; }
- (void)keyboard:(id)sender { (void)sender; notify_post("org.baldur.osk.toggle"); }     // it runs already: at once
- (BOOL)keyboardSetting:(NSString *)name otherwise:(BOOL)otherwise {
    CFPreferencesAppSynchronize(CFSTR("org.baldur.osk"));
    Boolean known = false, on = CFPreferencesGetAppBooleanValue((__bridge CFStringRef)name, CFSTR("org.baldur.osk"), &known);
    return known ? on : otherwise;
}
- (BOOL)keyboardIsAutomatic { return [self keyboardSetting:@"AutoShow" otherwise:YES]; }
- (BOOL)keyboardIsApple { return [self keyboardSetting:@"AppleKeyboard" otherwise:NO]; }
- (void)apple:(id)sender { (void)sender; [self run:@"baldur-osk" args:@[@"--keyboard", self.keyboardIsApple ? @"own" : @"apple"]]; }
- (void)automatic:(id)sender { (void)sender; [self run:@"baldur-osk" args:@[@"--auto", self.keyboardIsAutomatic ? @"off" : @"on"]]; }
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
}
- (NSInteger)darkAfter {                                         // minutes; 0: never
    NSNumber *kept = [NSUserDefaults.standardUserDefaults objectForKey:@"DarkAfterMinutes"];
    return kept ? kept.integerValue : 5;
}
- (void)chooseMinutes:(NSMenuItem *)sender { [NSUserDefaults.standardUserDefaults setInteger:sender.tag forKey:@"DarkAfterMinutes"]; }
- (void)look:(NSTimer *)timer {
    (void)timer;
    const double idle = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGAnyInputEventType);
    const NSInteger minutes = self.darkAfter;
    if (!self.told) [self sensor:nil];
    // The kernel lights the panel itself at a touch; this is for keyboards and mice, which it does not see.
    const BOOL dark = minutes && idle >= minutes * 60 && (self.dark || !somethingPlays());
    if (dark != self.dark && tellKernel(@"BaldurIdleDark", @(dark))) self.dark = dark;
    self.watch = [NSTimer scheduledTimerWithTimeInterval:self.dark ? 0.5 : 5 target:self selector:@selector(look:) userInfo:nil repeats:NO];
    self.watch.tolerance = self.dark ? 0.1 : 2;
}
- (void)turnOver:(id)sender { (void)sender; tellKernel(@"BaldurTurn", @0); }
- (BOOL)turnsBySensor { return ![NSUserDefaults.standardUserDefaults boolForKey:@"TurnLocked"]; }
- (void)sensor:(id)sender {
    if (sender) [NSUserDefaults.standardUserDefaults setBool:self.turnsBySensor forKey:@"TurnLocked"];
    self.told = tellKernel(@"BaldurTurnBySensor", @(self.turnsBySensor));      // the backlight's service comes half a minute after the desktop
}
- (void)pair:(id)sender { (void)sender; [self run:@"baldur-bt-pair" args:@[]]; }
- (void)menuNeedsUpdate:(NSMenu *)menu {
    (void)menu;
    self.automatic.state = self.keyboardIsAutomatic ? NSControlStateValueOn : NSControlStateValueOff;
    self.apple.state = self.keyboardIsApple ? NSControlStateValueOn : NSControlStateValueOff;
    self.bySensor.state = self.turnsBySensor ? NSControlStateValueOff : NSControlStateValueOn;
    for (NSMenuItem *entry in self.minutes.itemArray) entry.state = entry.tag == self.darkAfter ? NSControlStateValueOn : NSControlStateValueOff;
    self.floating.state = self.buttonWanted ? NSControlStateValueOn : NSControlStateValueOff;
    int shown = (int)(CGDisplayRotation(CGMainDisplayID()) + 0.5) % 360;
    CGRect bounds = CGDisplayBounds(CGMainDisplayID());
    BOOL wide = (bounds.size.width > bounds.size.height) == (shown % 180 == 0);   // the display itself is landscape
    for (NSMenuItem *entry in self.angles.itemArray) {
        entry.state = entry.tag == shown ? NSControlStateValueOn : NSControlStateValueOff;
        BOOL landscape = (entry.tag % 180 == 0) == wide;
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
    [menu addItemWithTitle:say(@"Screen Orientation", @"屏幕方向") action:nil keyEquivalent:@""].submenu = self.angles;
    [menu addItemWithTitle:say(@"Turn the Picture Upside Down", @"画面翻转 180°") action:@selector(turnOver:) keyEquivalent:@""].target = self;
    self.bySensor = [menu addItemWithTitle:say(@"Lock Screen Orientation", @"锁定屏幕方向") action:@selector(sensor:) keyEquivalent:@""];
    self.bySensor.target = self;
    self.minutes = [NSMenu new];
    for (NSNumber *n in @[@1, @2, @5, @10, @30, @0]) {
        NSString *title = n.intValue ? [NSString stringWithFormat:say(@"After %@ min", @"%@ 分钟后"), n] : say(@"Never", @"从不");
        NSMenuItem *entry = [self.minutes addItemWithTitle:title action:@selector(chooseMinutes:) keyEquivalent:@""];
        entry.target = self;
        entry.tag = n.intValue;
    }
    [menu addItemWithTitle:say(@"Screen Off When Idle", @"闲置时熄屏") action:nil keyEquivalent:@""].submenu = self.minutes;
    [menu addItemWithTitle:say(@"Show or Hide Keyboard", @"显示/隐藏屏幕键盘") action:@selector(keyboard:) keyEquivalent:@""].target = self;
    self.automatic = [menu addItemWithTitle:say(@"Keyboard Opens in Text Fields", @"点输入框时自动弹出键盘") action:@selector(automatic:) keyEquivalent:@""];
    self.automatic.target = self;
    self.apple = [menu addItemWithTitle:say(@"Use Apple's Accessibility Keyboard", @"使用苹果的辅助功能键盘") action:@selector(apple:) keyEquivalent:@""];
    self.apple.target = self;
    self.floating = [menu addItemWithTitle:say(@"Keyboard Button on the Screen", @"屏幕上的键盘按钮") action:@selector(floating:) keyEquivalent:@""];
    self.floating.target = self;
    [menu addItemWithTitle:say(@"Pair Bluetooth Keyboard/Mouse", @"配对蓝牙键盘/鼠标") action:@selector(pair:) keyEquivalent:@""].target = self;
    self.item.menu = menu;
    [self showButton];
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
    @autoreleasepool {
        if (argc == 4 && !strcmp(argv[1], "--tell"))                 // for tests: Y700 --tell BaldurIdleDark yes, --tell BaldurTurn 270
            return !tellKernel(@(argv[2]), !strcmp(argv[3], "yes") ? @YES : !strcmp(argv[3], "no") ? @NO : (id)@(atoi(argv[3])));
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
