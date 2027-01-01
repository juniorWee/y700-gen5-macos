// SPDX-License-Identifier: BSD-2-Clause-Patent
// Every symbol the menu names exists, and the version line takes nothing strange from the boot arguments:
// clang -fobjc-arc -I../menu -o /tmp/t menu_icons.m -framework AppKit && /tmp/t       (/tmp/t sheet.png draws them all, to look at)
#include "MenuIcons.h"
#include "RingMenu.h"
static int bad;
static void is(NSString *what, BOOL ok) { if (!ok) { printf("BAD %s\n", what.UTF8String); ++bad; } }
int main(int argc, char **argv) { @autoreleasepool {
    NSArray<NSString *> *names = @[kIconAngles, kIconLandscape, kIconPortrait, kIconTurnOver, kIconLock, kIconIdle, kIconWhite, kIconGpuBudget, kIconSound, kIconTorch, kIconRing, kIconCharge,
        kIconRest, kIconLimit, kIconKeyboard, kIconAutomatic, kIconLift, kIconApple, kIconFloating, kIconClick, kIconPair, kIconAndroid, kIconVersion, kIconOff];
    NSMutableArray<NSString *> *all = names.mutableCopy;
    for (size_t i = 0; i < sizeof kSoundIcons / sizeof *kSoundIcons; ++i) [all addObject:kSoundIcons[i]];
    for (int i = 0; i < kRingModes; ++i) [all addObject:kRingIcons[i]];
    is(@"a picture for each ring mode", sizeof kRingIcons / sizeof *kRingIcons == kRingModes);
    for (NSString *name in all) is(name, menu_icon(name) != nil && menu_icon(name).size.width <= 26 && menu_icon(name).template);
    is(@"an unknown symbol is no picture", menu_icon(@"no.such.symbol") == nil);
    for (int i = 0; i < kRingColourCount; ++i) is(@"colour", menu_colour(kRingColours[i].rgb) && !menu_colour(kRingColours[i].rgb).template);
    is(@"tag", [menu_build(@"a=1 build-tag=day111-x.2 b=2") isEqual:@"day111-x.2"]);
    for (NSString *strange in @[@"", @"a=1", @"xbuild-tag=1", @"build-tag=", @"build-tag=a/b", @"build-tag=\u4e2d",
                                [@"build-tag=" stringByPaddingToLength:60 withString:@"a" startingAtIndex:0]]) is(strange, menu_build(strange) == nil);
    is(@"line", [menu_version(@"V", @"d") isEqual:@"V " @BALDUR_VERSION @" (d)"] && [menu_version(@"V", nil) isEqual:@"V " @BALDUR_VERSION]);
    NSMenu *menu = [NSMenu new], *below = [NSMenu new];
    [menu addItemWithTitle:@"a" action:nil keyEquivalent:@""].submenu = below;
    [below addItemWithTitle:@"b" action:nil keyEquivalent:@""];
    menu_show_icons(menu);
    if (@available(macOS 27.0, *)) is(@"pictures shown", menu.itemArray[0].preferredImageVisibility == NSMenuItemImageVisibilityVisible &&
                                                         below.itemArray[0].preferredImageVisibility == NSMenuItemImageVisibilityVisible);
    if (argc == 2) {
        const int rows = (int)all.count + kRingColourCount;
        NSImage *sheet = [NSImage imageWithSize:NSMakeSize(340, 22 * rows) flipped:YES drawingHandler:^BOOL(NSRect r) {
            [NSColor.whiteColor setFill]; NSRectFill(r);
            for (int i = 0; i < rows; ++i) {
                NSImage *one = i < (int)all.count ? menu_icon(all[i]) : menu_colour(kRingColours[i - all.count].rgb);
                NSString *text = i < (int)all.count ? all[i] : kRingColours[i - all.count].zh;
                [one drawInRect:NSMakeRect(20 - one.size.width / 2, 22 * i + 11 - one.size.height / 2, one.size.width, one.size.height) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:YES hints:nil];
                [text drawAtPoint:NSMakePoint(44, 22 * i + 3) withAttributes:@{NSFontAttributeName: [NSFont menuFontOfSize:13], NSForegroundColorAttributeName: NSColor.blackColor}];
            }
            return YES;
        }];
        NSBitmapImageRep *bits = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:680 pixelsHigh:44 * rows bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        bits.size = sheet.size;
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:bits];
        [sheet drawInRect:NSMakeRect(0, 0, sheet.size.width, sheet.size.height)];
        [[bits representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(argv[1]) atomically:YES];
    }
    puts(bad ? "FAILED" : "menu icons: all passed");
    return bad != 0;
} }
