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

@interface BaldurMenu : NSObject <NSApplicationDelegate, NSMenuDelegate>
@property(strong) NSStatusItem *item;
@property(strong) NSMenu *angles;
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
- (void)menuNeedsUpdate:(NSMenu *)menu {
    (void)menu;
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
    self.item.menu = menu;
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
