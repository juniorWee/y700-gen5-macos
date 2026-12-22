// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700.app: a menu bar item for what a tablet without keyboard and mouse needs at hand: the screen's angle (baldur-rotated) and the
// on-screen keyboard (baldur-osk). Both tools are in the same addon and do the work; this only starts them.
#import <AppKit/AppKit.h>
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

@interface BaldurMenu : NSObject <NSApplicationDelegate, NSMenuDelegate>
@property(strong) NSStatusItem *item;
@property(strong) NSMenu *angles;
@property(strong) NSMenuItem *automatic, *floating;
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
- (void)keyboard:(id)sender { (void)sender; [self run:@"baldur-osk" args:@[@"--toggle"]]; }
- (BOOL)keyboardIsAutomatic {
    CFPreferencesAppSynchronize(CFSTR("org.baldur.osk"));
    Boolean known = false, on = CFPreferencesGetAppBooleanValue(CFSTR("AutoShow"), CFSTR("org.baldur.osk"), &known);
    return !known || on;
}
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
- (void)pair:(id)sender { (void)sender; [self run:@"baldur-bt-pair" args:@[]]; }
- (void)menuNeedsUpdate:(NSMenu *)menu {
    (void)menu;
    self.automatic.state = self.keyboardIsAutomatic ? NSControlStateValueOn : NSControlStateValueOff;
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
    [menu addItemWithTitle:say(@"Show or Hide Keyboard", @"显示/隐藏屏幕键盘") action:@selector(keyboard:) keyEquivalent:@""].target = self;
    self.automatic = [menu addItemWithTitle:say(@"Keyboard Opens in Text Fields", @"点输入框时自动弹出键盘") action:@selector(automatic:) keyEquivalent:@""];
    self.automatic.target = self;
    self.floating = [menu addItemWithTitle:say(@"Keyboard Button on the Screen", @"屏幕上的键盘按钮") action:@selector(floating:) keyEquivalent:@""];
    self.floating.target = self;
    [menu addItemWithTitle:say(@"Pair Bluetooth Keyboard/Mouse", @"配对蓝牙键盘/鼠标") action:@selector(pair:) keyEquivalent:@""].target = self;
    self.item.menu = menu;
    [self showButton];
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

int main(void) {
    @autoreleasepool {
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
