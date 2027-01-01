// SPDX-License-Identifier: BSD-2-Clause-Patent
// The menu's pictures: Apple's own symbols (SF Symbols), as macOS's own menus have them since macOS 26, and the version line at the end.
// A symbol that this macOS does not have leaves the entry with its text alone.
#pragma once
#import <AppKit/AppKit.h>

// The version of the public repository (github.com/juniorWee/y700-gen5-macos); build-baldur-desktop-tools.py puts it into the app's Info.plist too.
// The second number is the everyday image's, so 0.111 belongs to "day111". Raise it with every image that becomes the everyday one.
#define BALDUR_VERSION "0.111"

#define kIconAngles @"rotate.right"
#define kIconLandscape @"ipad.landscape"
#define kIconPortrait @"ipad"
#define kIconTurnOver @"arrow.up.arrow.down"
#define kIconLock @"lock.rotation"
#define kIconIdle @"moon.zzz"
#define kIconWhite @"circle.lefthalf.filled"
#define kIconGpuBudget @"speedometer"
#define kIconSound @"speaker.wave.2"
#define kIconTorch @"flashlight.on.fill"
#define kIconRing @"circle.dotted.circle"
#define kIconCharge @"battery.100percent"
#define kIconRest @"powerplug"
#define kIconLimit @"gauge.with.dots.needle.67percent"
#define kIconKeyboard @"keyboard"
#define kIconAutomatic @"character.cursor.ibeam"
#define kIconLift @"arrow.up.to.line"
#define kIconApple @"accessibility"
#define kIconFloating @"keyboard.badge.ellipsis"
#define kIconClick @"iphone.radiowaves.left.and.right"
#define kIconPair @"magicmouse"
#define kIconAndroid @"arrow.trianglehead.2.clockwise"
#define kIconVersion @"info.circle"
#define kIconOff @"power"

// In the order of the menu's tags.
static NSString *const kSoundIcons[] = {kIconOff, @"slider.horizontal.3", @"music.note", @"film"};
static NSString *const kRingIcons[] = {kIconOff, @"paintpalette", kIconCharge, @"thermometer.medium", @"rainbow", @"arrow.trianglehead.2.clockwise.rotate.90"};

static inline NSImage *menu_icon(NSString *name) {
    NSImage *image = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    return [image imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightRegular]];
}
static inline NSMenuItem *with_icon(NSMenuItem *item, NSString *name) {
    item.image = menu_icon(name);
    return item;
}
// Since macOS 27 a menu item's picture is hidden unless the item says that it wants it shown (NSMenuItem.h, preferredImageVisibility): log 208, the owner
// saw a menu of text alone. For the whole menu and what hangs below it, after all entries are there.
static inline void menu_show_icons(NSMenu *menu) {
    for (NSMenuItem *item in menu.itemArray) {
        if (@available(macOS 27.0, *)) item.preferredImageVisibility = NSMenuItemImageVisibilityVisible;
        if (item.submenu) menu_show_icons(item.submenu);
    }
}
// A round patch of the colour itself, with a thin edge so that white shows on a light menu.
static inline NSImage *menu_colour(uint32_t rgb) {
    NSImage *image = [NSImage imageWithSize:NSMakeSize(14, 14) flipped:NO drawingHandler:^BOOL(NSRect all) {
        NSBezierPath *round = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(all, 1, 1)];
        [[NSColor colorWithSRGBRed:(rgb >> 16 & 255) / 255. green:(rgb >> 8 & 255) / 255. blue:(rgb & 255) / 255. alpha:1] setFill];
        [round fill];
        [NSColor.tertiaryLabelColor setStroke];
        [round stroke];
        return YES;
    }];
    image.template = NO;
    return image;
}

// "build-tag=day110" among the boot arguments says which image runs. Only letters, digits, dots and hyphens are taken over.
static inline NSString *menu_build(NSString *bootArguments) {
    for (NSString *word in [bootArguments componentsSeparatedByString:@" "]) {
        if (![word hasPrefix:@"build-tag="]) continue;
        NSString *tag = [word substringFromIndex:10];
        NSCharacterSet *other = [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-"].invertedSet;
        return tag.length && tag.length <= 40 && [tag rangeOfCharacterFromSet:other].location == NSNotFound ? tag : nil;
    }
    return nil;
}
static inline NSString *menu_version(NSString *label, NSString *build) {
    NSString *version = [NSString stringWithFormat:@"%@ %@", label, @BALDUR_VERSION];
    return build ? [version stringByAppendingFormat:@" (%@)", build] : version;
}
