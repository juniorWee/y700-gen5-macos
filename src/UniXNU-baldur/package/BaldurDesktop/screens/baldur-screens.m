// SPDX-License-Identifier: BSD-2-Clause-Patent
// What macOS makes of the screens, for the lab: which modes it offers, whether it changes to them, and whether the page in System Settings does so when
// somebody chooses one. Runs in the user's session.
//   baldur-screens --list             every screen with its modes
//   baldur-screens --try              every mode of a second screen that is offered for a desktop, a few seconds each, then the first one again
//   baldur-screens --page [NAME]      opens Displays in System Settings, chooses the screen NAME there, then presses what looks like a size, one after
//                                     the other, and says what became of the mode. Prints the page's controls, not the sidebar (it has the owner's name)
//   baldur-screens --rate HZ          the main screen's mode of the same size with that refresh rate (baldur-modes=1 offers more than one)
//   baldur-screens --characters APP   how many characters the text in front of that program has, for a test of a keyboard, and after how many the insertion
//                                     point is. Not which
//   baldur-screens --fill APP         that program's window as large as the desktop, for a test that has to know where its text is
//   baldur-screens --place APP X Y WIDTH HEIGHT        that program's window there, in points from the upper left corner
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

static NSString *tellMode(CGDisplayModeRef m)
{
    if (!m) return @"none";
    return [NSString stringWithFormat:@"%d: %zux%zu of %zux%zu at %.2f Hz, flags %x%s", CGDisplayModeGetIODisplayModeID(m), CGDisplayModeGetWidth(m), CGDisplayModeGetHeight(m),
                                      CGDisplayModeGetPixelWidth(m), CGDisplayModeGetPixelHeight(m), CGDisplayModeGetRefreshRate(m), CGDisplayModeGetIOFlags(m),
                                      CGDisplayModeIsUsableForDesktopGUI(m) ? "" : " (not for a desktop)"];
}
static NSString *modeOf(CGDirectDisplayID screen)
{
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(screen);
    NSString *text = tellMode(m);
    CGDisplayModeRelease(m);
    return text;
}
static NSArray *modesOf(CGDirectDisplayID screen)
{
    return CFBridgingRelease(CGDisplayCopyAllDisplayModes(screen, (__bridge CFDictionaryRef)@{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES})) ?: @[];
}
static uint32_t screens(CGDirectDisplayID *ids, uint32_t most)
{
    uint32_t n = 0;
    CGGetOnlineDisplayList(most, ids, &n);
    return n;
}
static CGDirectDisplayID second(void)
{
    CGDirectDisplayID ids[8];
    const uint32_t n = screens(ids, 8);
    for (uint32_t i = 0; i < n; ++i)
        if (ids[i] != CGMainDisplayID()) return ids[i];
    return 0;
}

static int list(void)
{
    CGDirectDisplayID ids[8];
    const uint32_t n = screens(ids, 8);
    for (uint32_t i = 0; i < n; ++i) {
        const CGRect at = CGDisplayBounds(ids[i]);
        printf("screen %u%s%s at %.0f,%.0f, %.0f x %.0f mm, vendor %x model %x\n  now %s\n", ids[i], CGDisplayIsMain(ids[i]) ? ", main" : "", CGDisplayIsBuiltin(ids[i]) ? ", built in" : "", at.origin.x,
               at.origin.y, CGDisplayScreenSize(ids[i]).width, CGDisplayScreenSize(ids[i]).height, CGDisplayVendorNumber(ids[i]), CGDisplayModelNumber(ids[i]), modeOf(ids[i]).UTF8String);
        for (id m in modesOf(ids[i])) printf("  %s\n", tellMode((__bridge CGDisplayModeRef)m).UTF8String);
    }
    return n ? 0 : 1;
}

static int rate(double hz)
{
    const CGDirectDisplayID main = CGMainDisplayID();
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(main), best = NULL;
    for (id item in modesOf(main)) {
        CGDisplayModeRef m = (__bridge CGDisplayModeRef)item;
        if (CGDisplayModeGetWidth(m) == CGDisplayModeGetWidth(now) && CGDisplayModeGetPixelWidth(m) == CGDisplayModeGetPixelWidth(now) &&
            (!best || fabs(CGDisplayModeGetRefreshRate(m) - hz) < fabs(CGDisplayModeGetRefreshRate(best) - hz)))
            best = m;
    }
    if (!best || fabs(CGDisplayModeGetRefreshRate(best) - hz) > 2) return printf("no mode of this size with %.0f Hz; now %s\n", hz, tellMode(now).UTF8String), 1;
    printf("was %s\n", tellMode(now).UTF8String);
    // Not CGDisplaySetDisplayMode: that mode lasts only as long as the program that asked for it runs (round 67: the rate was back at 165 Hz
    // the moment baldur-screens had exited, before the lab's drag). A configuration for the session stays, as the Displays page's does.
    CGDisplayConfigRef config = NULL;
    CGError error = CGBeginDisplayConfiguration(&config);
    if (error == kCGErrorSuccess) error = CGConfigureDisplayWithDisplayMode(config, main, best, NULL);
    if (error == kCGErrorSuccess) error = CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
    else if (config) CGCancelDisplayConfiguration(config);
    sleep(2);
    printf("error %d, now %s\n", error, modeOf(main).UTF8String);
    CGDisplayModeRelease(now);
    return error != kCGErrorSuccess;
}

static int tryAll(void)
{
    const CGDirectDisplayID other = second();
    if (!other) return puts("there is no second screen"), 1;
    CGDisplayModeRef first = CGDisplayCopyDisplayMode(other);
    printf("screen %u, at first %s\n", other, tellMode(first).UTF8String);
    NSMutableSet *seen = [NSMutableSet set];
    unsigned took = 0, tried = 0;
    for (id item in modesOf(other)) {
        CGDisplayModeRef m = (__bridge CGDisplayModeRef)item;
        NSString *size = [NSString stringWithFormat:@"%zu %zu %zu", CGDisplayModeGetWidth(m), CGDisplayModeGetHeight(m), CGDisplayModeGetPixelWidth(m)];
        if (!CGDisplayModeIsUsableForDesktopGUI(m) || [seen containsObject:size]) continue;
        [seen addObject:size];
        const CGError error = CGDisplaySetDisplayMode(other, m, NULL);
        ++tried;
        sleep(3);
        CGDisplayModeRef now = CGDisplayCopyDisplayMode(other);
        const bool good = now && CGDisplayModeGetWidth(now) == CGDisplayModeGetWidth(m) && CGDisplayModeGetPixelWidth(now) == CGDisplayModeGetPixelWidth(m);
        took += good;
        printf("%s %s: error %d, now %s\n", good ? "took   " : "DID NOT", tellMode(m).UTF8String, error, tellMode(now).UTF8String);
        fflush(stdout);
        CGDisplayModeRelease(now);
    }
    printf("back to the first one: error %d\n%u of %u modes taken\n", first ? CGDisplaySetDisplayMode(other, first, NULL) : -1, took, tried);
    CGDisplayModeRelease(first);
    return took != tried;
}

// ---- the page --------------------------------------------------------------------------------------------------------------------------

static id attribute(AXUIElementRef e, CFStringRef name)
{
    CFTypeRef value = NULL;
    return AXUIElementCopyAttributeValue(e, name, &value) == kAXErrorSuccess ? CFBridgingRelease(value) : nil;
}
static CGRect frameOf(AXUIElementRef e)
{
    CGRect r = CGRectZero;
    id at = attribute(e, kAXPositionAttribute), size = attribute(e, kAXSizeAttribute);
    if (at) AXValueGetValue((__bridge AXValueRef)at, kAXValueTypeCGPoint, &r.origin);
    if (size) AXValueGetValue((__bridge AXValueRef)size, kAXValueTypeCGSize, &r.size);
    return r;
}
static NSString *labelOf(AXUIElementRef e)
{
    NSMutableArray *words = [NSMutableArray array];
    for (NSString *name in @[(__bridge NSString *)kAXTitleAttribute, (__bridge NSString *)kAXDescriptionAttribute, (__bridge NSString *)kAXValueAttribute, @"AXAttributedDescription"]) {
        id value = attribute(e, (__bridge CFStringRef)name);
        if ([value isKindOfClass:NSAttributedString.class]) value = [value string];
        if ([value isKindOfClass:NSNumber.class]) value = [value stringValue];
        if ([value isKindOfClass:NSString.class] && [value length] && ![words containsObject:value]) [words addObject:value];
    }
    return [words componentsJoinedByString:@" | "];
}
static bool presses(AXUIElementRef e)
{
    CFArrayRef actions = NULL;
    if (AXUIElementCopyActionNames(e, &actions) != kAXErrorSuccess) return false;
    return [CFBridgingRelease(actions) containsObject:(__bridge NSString *)kAXPressAction];
}
static void walk(AXUIElementRef e, int depth, double left, NSMutableArray *found, bool show)
{
    if (depth > 24 || found.count > 400) return;
    NSString *role = attribute(e, kAXRoleAttribute);
    const CGRect at = frameOf(e);
    if (depth > 2 && at.size.width > 0 && at.origin.x + at.size.width < left) return;      // the sidebar
    NSString *label = labelOf(e);
    const bool can = presses(e);
    if (label.length || can) {
        [found addObject:(__bridge id)e];
        if (show)
            printf("  %*s%s \"%s\"%s%s%s at %.0f,%.0f %.0fx%.0f\n", depth, "", role.UTF8String, label.UTF8String, can ? ", can be pressed" : "",
                   [attribute(e, kAXEnabledAttribute) isEqual:@NO] ? ", GREY" : "", [attribute(e, kAXSelectedAttribute) isEqual:@YES] ? ", chosen" : "", at.origin.x, at.origin.y,
                   at.size.width, at.size.height);
    }
    for (id child in attribute(e, kAXChildrenAttribute) ?: @[]) walk((__bridge AXUIElementRef)child, depth + 1, left, found, show);
}
static NSArray *look(pid_t pid, bool show)
{
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    AXUIElementSetMessagingTimeout(app, 5);
    NSMutableArray *found = [NSMutableArray array];
    NSArray *windows = attribute(app, kAXWindowsAttribute);
    if (show) printf("%lu windows\n", (unsigned long)windows.count);
    for (id window in windows) walk((__bridge AXUIElementRef)window, 0, frameOf((__bridge AXUIElementRef)window).origin.x + 240, found, show);
    CFRelease(app);
    fflush(stdout);
    return found;
}

static int page(const char *name)
{
    printf("allowed to look at programs: %d\n", AXIsProcessTrusted());
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.Displays-Settings.extension"]];
    pid_t pid = 0;
    for (unsigned i = 0; i < 20 && !pid; ++i) {
        sleep(1);
        pid = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.systempreferences"].firstObject.processIdentifier;
    }
    if (!pid) return puts("System Settings does not start"), 1;
    sleep(10);
    puts("the page as it opens:");
    NSArray *all = look(pid, true);
    if (name) {
        for (id e in all) {
            if (![labelOf((__bridge AXUIElementRef)e) containsString:@(name)] || !presses((__bridge AXUIElementRef)e)) continue;
            printf("choosing \"%s\": error %d\n", name, AXUIElementPerformAction((__bridge AXUIElementRef)e, kAXPressAction));
            break;
        }
        sleep(6);
        printf("the page with \"%s\":\n", name);
        all = look(pid, true);
    }
    const CGDirectDisplayID other = second();
    NSRegularExpression *size = [NSRegularExpression regularExpressionWithPattern:@"\\d{3,4}\\s*[x×]\\s*\\d{3,4}|Larger Text|More Space|Default" options:0 error:nil];
    unsigned pressed = 0;
    for (NSUInteger i = 0; i < all.count && pressed < 5; ++i) {
        AXUIElementRef e = (__bridge AXUIElementRef)all[i];
        NSString *label = labelOf(e);
        if (![size firstMatchInString:label options:0 range:NSMakeRange(0, label.length)]) continue;
        const bool can = presses(e);
        NSString *before = other ? modeOf(other) : @"-";
        const AXError error = can ? AXUIElementPerformAction(e, kAXPressAction) : AXUIElementSetAttributeValue(e, kAXSelectedAttribute, kCFBooleanTrue);
        ++pressed;
        sleep(5);
        printf("%s \"%s\": error %d; the second screen was %s, is %s\n", can ? "pressed" : "selected", label.UTF8String, error, before.UTF8String, other ? modeOf(other).UTF8String : "-");
        fflush(stdout);
        if (pressed == 1) puts("the page after that:"), look(pid, true);
    }
    if (!pressed) puts("nothing on the page looks like a size");
    return !pressed;
}

// The program by the name the lab gives: the name macOS shows (which is localized: TextEdit is 文本编辑 on a Chinese system, round 140), the bundle's own
// name (TextEdit.app) or its identifier (com.apple.TextEdit, or its last part).
static bool named(NSRunningApplication *app, const char *name)
{
    NSString *want = @(name);
    if ([app.localizedName isEqualToString:want]) return true;
    if ([app.bundleURL.lastPathComponent.stringByDeletingPathExtension isEqualToString:want]) return true;
    return [app.bundleIdentifier isEqualToString:want] || [app.bundleIdentifier.pathExtension isEqualToString:want];
}

static int place(const char *name, const CGRect *there)       // NULL: the whole desktop
{
    for (NSRunningApplication *app in NSWorkspace.sharedWorkspace.runningApplications) {
        if (!named(app, name)) continue;
        AXUIElementRef e = AXUIElementCreateApplication(app.processIdentifier);
        id window = attribute(e, kAXFocusedWindowAttribute);
        const NSRect all = NSScreen.screens.firstObject.frame, room = NSScreen.screens.firstObject.visibleFrame;
        CGPoint at = there ? there->origin : CGPointMake(NSMinX(room), NSMaxY(all) - NSMaxY(room));
        CGSize size = there ? there->size : room.size;
        id where = CFBridgingRelease(AXValueCreate(kAXValueTypeCGPoint, &at)), large = CFBridgingRelease(AXValueCreate(kAXValueTypeCGSize, &size));
        const AXError moved = window ? AXUIElementSetAttributeValue((__bridge AXUIElementRef)window, kAXPositionAttribute, (__bridge CFTypeRef)where) : kAXErrorNoValue;
        const AXError sized = window ? AXUIElementSetAttributeValue((__bridge AXUIElementRef)window, kAXSizeAttribute, (__bridge CFTypeRef)large) : kAXErrorNoValue;
        printf("%s: moved %d, sized %d, to %.0f x %.0f points\n", name, moved, sized, size.width, size.height);
        CFRelease(e);
        return moved || sized;
    }
    printf("%s does not run\n", name);
    return 1;
}

static int characters(const char *name)
{
    for (NSRunningApplication *app in NSWorkspace.sharedWorkspace.runningApplications) {
        if (!named(app, name)) continue;
        AXUIElementRef e = AXUIElementCreateApplication(app.processIdentifier);
        id focus = attribute(e, kAXFocusedUIElementAttribute), value = focus ? attribute((__bridge AXUIElementRef)focus, kAXValueAttribute) : nil;
        id range = focus ? attribute((__bridge AXUIElementRef)focus, kAXSelectedTextRangeAttribute) : nil;
        CFRange at = {-1, 0};
        if (range && CFGetTypeID((__bridge CFTypeRef)range) == AXValueGetTypeID()) AXValueGetValue((__bridge AXValueRef)range, kAXValueTypeCFRange, &at);
        printf("%s: %s, %lu characters, insertion point after %ld%s\n", name, [attribute((__bridge AXUIElementRef)focus, kAXRoleAttribute) UTF8String] ?: "nothing has the focus",
               [value isKindOfClass:NSString.class] ? (unsigned long)[value length] : 0ul, (long)at.location, app.active ? "" : ", not in front");
        CFRelease(e);
        return 0;
    }
    printf("%s does not run\n", name);
    return 1;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        if (argc == 2 && !strcmp(argv[1], "--list")) return list();
        if (argc == 3 && !strcmp(argv[1], "--rate")) return rate(atof(argv[2]));
        if (argc == 2 && !strcmp(argv[1], "--try")) return tryAll();
        if (argc >= 2 && !strcmp(argv[1], "--page")) return page(argc > 2 ? argv[2] : NULL);
        if (argc == 3 && !strcmp(argv[1], "--characters")) return characters(argv[2]);
        if (argc == 3 && !strcmp(argv[1], "--fill")) return place(argv[2], NULL);
        if (argc == 7 && !strcmp(argv[1], "--place")) return place(argv[2], &(CGRect){{atof(argv[3]), atof(argv[4])}, {atof(argv[5]), atof(argv[6])}});
        fputs("usage: baldur-screens --list | --try | --page [NAME] | --characters APP | --fill APP | --place APP X Y WIDTH HEIGHT\n", stderr);
        return 2;
    }
}
