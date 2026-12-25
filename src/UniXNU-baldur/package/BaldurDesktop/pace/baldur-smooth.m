// SPDX-License-Identifier: BSD-2-Clause-Patent
// Do the three round buttons of a window grow smoothly under a finger? Measured without anybody: a window of this program's own, a tap on its close
// button (it does not close), one on its empty middle, ten times; the taps come from the touch driver as if a finger had made them, and the kernel says
// when each picture reached the panel. Needs baldur-pace=1 on the boot line and root for /dev/baldurpace; everything after opening that is done as the
// user. Prints times only.
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth [--rounds N] [--user UID]
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --full N         this window to full screen and back N times, then Safari's (if it is
//                                                                                  open) to full screen once, by two taps on its green button
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --drag N         a translucent window that this program moves to and fro, N times 4 s
//                                                                   [--wide 1|2]    (1: a Safari-sized window of 1400x900 points; 2: that on the second screen, program only)
//                                                                                  (as others measure it: 580x250 points, one step a refresh), then the
//                                                                                  same window dragged by its title bar with a finger, N times 4 s
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --all N          what macOS itself animates, one after the other, N times each: windows
//                                                                                  that come, grow and shrink into the Dock, Mission Control, full screen,
//                                                                                  lists under a finger. Open some windows first
//   sudo /private/var/ngpu/bin/baldur-smooth --watch SECONDS      every movement on the screen, whoever makes it: no window, no taps
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <pwd.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
#include "GpuTimes.h"
#include "PaceStats.h"

static int gPace = -1;
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000; }
static unsigned gPlain;                                     // --plain: 0 the dragged window is frosted glass (blurs what is behind it every frame), 1 opaque, 2 opaque without a shadow
static unsigned gWide;                                      // --wide: 0 the 580x250 window on the first screen, 1 1400x900, 2 1400x900 on the second screen
static double dragW(void) { return gWide ? 1400 : 580; }
static double dragH(void) { return gWide ? 900 : 250; }
static NSScreen *dragScreen(void) { return gWide == 2 && NSScreen.screens.count > 1 ? NSScreen.screens[1] : NSScreen.screens.firstObject; }

static void collect(PaceList *list)
{
    static char text[65536];
    list->count = 0;
    for (;;) {
        const ssize_t n = read(gPace, text, sizeof text - 1);
        if (n <= 0) return;
        text[n] = 0;
        pace_parse(list, text);
    }
}

static int watch(unsigned seconds)
{
    static PaceList all, more;
    PaceSum total = {0};
    unsigned movements = 0;
    const uint64_t start = now();
    uint64_t from = start;
    collect(&all);
    all.count = 0;
    while (now() - start < seconds * 1000000ull || all.count) {
        const bool over = now() - start >= seconds * 1000000ull;
        if (!over) usleep(100000);
        collect(&more);                                             // adds to more.lost
        for (uint32_t i = 0; i < more.count && all.count < PaceMost; ++i) all.at[all.count++] = more.at[i];
        // What is followed by a pause, or by the end, is a movement.
        uint32_t end = 0;
        for (uint32_t i = 0; i < all.count && !end; ++i)
            if (over ? i + 1 == all.count || all.at[i + 1].us - all.at[i].us > PaceApart : (i + 1 < all.count ? all.at[i + 1].us : now()) - all.at[i].us > PaceApart) end = i + 1;
        if (!end && all.count < PaceMost) continue;
        if (!end) end = all.count;
        const PaceSum s = pace_sum(&all, from, all.at[end - 1].us + 1);
        if (s.pictures > 2) {
            char what[40];
            snprintf(what, sizeof what, "at %.2f s", (all.at[0].us - start) / 1e6);
            PaceSum shown = s;
            shown.first = 0;
            pace_print(what, shown);
            pace_add(&total, shown), ++movements;
            fflush(stdout);
        }
        from = all.at[end - 1].us + 1;
        memmove(all.at, all.at + end, (all.count - end) * sizeof all.at[0]);
        all.count -= end;
    }
    if (more.lost) printf("%llu pictures were not read in time\n", more.lost);
    pace_total("all movements", total, movements);
    return 0;
}

@interface Smooth : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property unsigned rounds, full, drag, all, steps, places, wide;   // wide: 1 a Safari-sized window (1400x900 points), 2 the same on the second screen; places: steps that moved the window
@property bool moving;
@property uint64_t began;
@property(strong) CADisplayLink *link;
@property(strong) NSWindow *window;
@end

@implementation Smooth
- (BOOL)windowShouldClose:(NSWindow *)sender { (void)sender; return NO; }

- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;
    const NSRect screen = NSScreen.screens.firstObject.visibleFrame;
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(NSMidX(screen) - 400, NSMidY(screen) - 250, 800, 500)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.releasedWhenClosed = NO;
    self.window.title = @"Y700";
    self.window.delegate = self;
    self.window.contentView = [NSScrollView new];
    if (self.full || self.all) {            // something to draw again at the new size
        NSScrollView *scroll = [NSTextView scrollableTextView];
        NSMutableString *text = [NSMutableString new];
        for (unsigned i = 0; i < 400; ++i) [text appendFormat:@"%u  The quick brown fox jumps over the lazy dog. 天地玄黄，宇宙洪荒。日月盈昃，辰宿列张。\n", i];
        ((NSTextView *)scroll.documentView).string = text;
        self.window.contentView = scroll;
        self.window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    }
    if (self.drag) {
        const NSRect on = dragScreen().visibleFrame;
        [self.window setFrame:NSMakeRect(NSMinX(on) + 60, NSMidY(on) - dragH() / 2, dragW(), dragH()) display:NO];
        if (gPlain) {                       // what a Safari window mostly is: an opaque picture; the glass blurs the desktop behind it anew for every picture
            NSView *plain = [NSView new];
            plain.wantsLayer = YES;
            plain.layer.backgroundColor = NSColor.systemTealColor.CGColor;
            self.window.contentView = plain;
            if (gPlain >= 2) self.window.hasShadow = NO;
        } else {
            NSVisualEffectView *glass = [NSVisualEffectView new];
            glass.material = NSVisualEffectMaterialHUDWindow, glass.blendingMode = NSVisualEffectBlendingModeBehindWindow, glass.state = NSVisualEffectStateActive;
            self.window.contentView = glass;
        }
        self.link = [self.window displayLinkWithTarget:self selector:@selector(step:)];
        [self.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        self.link.paused = YES;
    }
#ifdef PACE_REHEARSAL                       // tests/pace_rehearsal.py: nobody shall see it
    self.window.alphaValue = 0, self.window.ignoresMouseEvents = YES;
    [self.window orderBack:nil];
#else
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
#endif
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ exit(self.all ? [self measureAll] : self.drag ? [self measureDrag] : self.full ? [self measureFull] : [self measure]); });
}

// Where a view's middle is, in pixels of the picture the display driver gets.
- (NSPoint)middleOf:(NSView *)view
{
    __block NSPoint p;
    dispatch_sync(dispatch_get_main_queue(), ^{
        const NSRect at = [self.window convertRectToScreen:[view convertRect:view.bounds toView:nil]], screen = NSScreen.screens.firstObject.frame;
        CGDisplayModeRef mode = CGDisplayCopyDisplayMode(CGMainDisplayID());
        const double w = mode ? CGDisplayModeGetPixelWidth(mode) : 3040, h = mode ? CGDisplayModeGetPixelHeight(mode) : 1904;
        CGDisplayModeRelease(mode);
        p = NSMakePoint((NSMidX(at) - NSMinX(screen)) / NSWidth(screen) * w, (NSMaxY(screen) - NSMidY(at)) / NSHeight(screen) * h);
    });
    return p;
}

- (bool)tap:(NSPoint)at named:(const char *)what into:(PaceSum *)total
{
    static PaceList list;
    char text[48];
    collect(&list);                                                 // up to now
    const uint64_t start = now();
    const int length = snprintf(text, sizeof text, "tap %u %u 70\n", (unsigned)at.x, (unsigned)at.y);
    if (write(gPace, text, (size_t)length) != length) return perror("the tap"), false;
    usleep(1000000);
    collect(&list);
    const PaceSum s = pace_sum(&list, start, start + 1000000);
    pace_print(what, s);
    if (list.lost) printf("%-22s %llu pictures were not read in time\n", "", list.lost), list.lost = 0;
    if (total) pace_add(total, s);
    fflush(stdout);
    return true;
}

// One movement of up to two seconds that starts now.
static PaceSum movement(const char *what)
{
    static PaceList list;
    const uint64_t start = now();
    usleep(2000000);
    collect(&list);
    const PaceSum s = pace_sum(&list, start, start + 2000000);
    pace_print(what, s);
    if (s.longest > 25000) {
        uint32_t length = 0;
        const uint64_t begins = pace_longest(&list, start, start + 2000000, &length);
        pace_gaps(&list, start, start + 2000000, 25000);
        if (gpu_times("    graphics calls: ", start * 1000, (start + 2000000) * 1000, 300))
            (void)gpu_times("    graphics calls in the longest gap: ", begins * 1000, (begins + length) * 1000, 500);
    }
    if (list.lost) printf("%-22s %llu pictures were not read in time\n", "", list.lost), list.lost = 0;
    fflush(stdout);
    return s;
}

- (int)measureFull
{
    static PaceList list;
    PaceSum in = {0}, back = {0};
    sleep(2);
    for (unsigned i = 0; i < self.full; ++i) {
        for (int way = 0; way < 2; ++way) {
            char what[40];
            snprintf(what, sizeof what, "%s %u", way ? "back" : "full screen", i + 1);
            collect(&list);
            // Is it this program itself that keeps the picture waiting? Its main thread is asked every 2 ms whether it is free.
            __block atomic_bool over = false;
            const uint64_t asked = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            dispatch_group_t ended = dispatch_group_create();
            dispatch_group_async(ended, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
                char busy[200] = "";
                size_t at = 0;
                while (!atomic_load(&over)) {
                    const uint64_t before = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                    dispatch_sync(dispatch_get_main_queue(), ^{});
                    const uint64_t took = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - before;
                    if (took > 15000000 && at < sizeof busy - 48) at += (size_t)snprintf(busy + at, sizeof busy - at, ", %llu ms at %llu", took / 1000000, (before - asked) / 1000000);
                    usleep(2000);
                }
                if (at) printf("    this window's program busy: %s\n", busy + 2);
            });
            dispatch_async(dispatch_get_main_queue(), ^{ [self.window toggleFullScreen:nil]; });
            const PaceSum s = movement(what);
            atomic_store(&over, true);
            dispatch_group_wait(ended, DISPATCH_TIME_FOREVER);
            if (i) pace_add(way ? &back : &in, s);                  // the first one may still compile
        }
    }
    if (self.full > 1) pace_total("full screen, without the first", in, self.full - 1), pace_total("back, without the first", back, self.full - 1);
    // Safari's largest window; its owner's name and place need no permission.
    CGRect best = CGRectZero;
    for (NSDictionary *w in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID))) {
        CGRect at;
        if (![w[(id)kCGWindowOwnerName] isEqual:@"Safari"] || [w[(id)kCGWindowLayer] intValue] || !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &at)) continue;
        if (at.size.width * at.size.height > best.size.width * best.size.height) best = at;
    }
    if (best.size.width < 300) return puts("Safari has no window"), 0;
    [[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.Safari"].firstObject activateWithOptions:0];
    sleep(2);
    for (int i = 0; i < 2; ++i) {                                   // the first tap makes the buttons bigger
        const CGFloat scale = NSScreen.screens.firstObject.backingScaleFactor;
        char text[48];
        collect(&list);
        const int length = snprintf(text, sizeof text, "tap %u %u 70\n", (unsigned)((best.origin.x + 69) * scale), (unsigned)((best.origin.y + 24) * scale));
        if (write(gPace, text, (size_t)length) != length) return perror("the tap"), 1;
        (void)movement(i ? "Safari, second tap" : "Safari, first tap");
    }
    return 0;
}

static void dock(CFStringRef what)
{
    void (*send)(CFStringRef, void *) = (void (*)(CFStringRef, void *))dlsym(RTLD_DEFAULT, "CoreDockSendNotification");
    if (send) send(what, NULL);
}
static bool finger(const char *format, unsigned a, unsigned b, unsigned c, unsigned d, unsigned ms)
{
    char text[64];
    const int length = snprintf(text, sizeof text, format, a, b, c, d, ms);
    return length < 48 && write(gPace, text, (size_t)length) == length;
}
static CGRect largestWindow(NSString *owner)
{
    CGRect best = CGRectZero;
    for (NSDictionary *w in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID))) {
        CGRect at;
        if (![w[(id)kCGWindowOwnerName] isEqual:owner] || [w[(id)kCGWindowLayer] intValue] || !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &at)) continue;
        if (at.size.width * at.size.height > best.size.width * best.size.height) best = at;
    }
    return best;
}

- (int)measureAll
{
    NSWindow *window = self.window;
    const NSRect screen = NSScreen.screens.firstObject.visibleFrame, all = NSScreen.screens.firstObject.frame;
    const double scale = NSScreen.screens.firstObject.backingScaleFactor;
    const NSRect small = NSMakeRect(NSMidX(screen) - 300, NSMidY(screen) - 180, 600, 360), large = NSInsetRect(screen, 80, 40);
    void (^main)(dispatch_block_t) = ^(dispatch_block_t what) { dispatch_async(dispatch_get_main_queue(), what); };
    __block NSAlert *alert;
    void (^list)(NSString *) = ^(NSString *owner) {                 // a finger over the middle of that program's largest window, up and down
        const CGRect at = largestWindow(owner);
        if (at.size.height < 200) return (void)printf("    %s has no window\n", owner.UTF8String);
        const unsigned x = (unsigned)(CGRectGetMidX(at) * scale), y = (unsigned)(CGRectGetMidY(at) * scale), d = (unsigned)(at.size.height * 0.3 * scale);
        if (!finger("drag %u %u %u %u %u\n", x, y + d, x, y - d, 1700)) perror("the finger");
    };
    NSString *own = NSProcessInfo.processInfo.processName;
    struct {const char *name; dispatch_block_t start; const char *after;} step[] = {
        {"window comes", ^{ main(^{ [window orderOut:nil]; }); usleep(600000); main(^{ [window makeKeyAndOrderFront:nil]; }); }, NULL},
        {"window grows", ^{ main(^{ [window setFrame:large display:YES animate:YES]; }); }, NULL},
        {"window shrinks", ^{ main(^{ [window setFrame:small display:YES animate:YES]; }); }, NULL},
        {"sheet comes", ^{ main(^{ alert = [NSAlert new]; alert.messageText = @"Y700"; [alert beginSheetModalForWindow:window completionHandler:^(NSModalResponse r) { (void)r; }]; }); }, NULL},
        {"sheet goes", ^{ main(^{ [window endSheet:alert.window]; }); }, NULL},
        {"into the Dock", ^{ main(^{ [window miniaturize:nil]; }); }, NULL},
        {"out of the Dock", ^{ main(^{ [window deminiaturize:nil]; }); }, NULL},
        {"Mission Control", ^{ dock(CFSTR("com.apple.expose.awake")); }, NULL},
        {"and back", ^{ dock(CFSTR("com.apple.expose.awake")); }, NULL},
        {"desktop shown", ^{ dock(CFSTR("com.apple.showdesktop.awake")); }, NULL},
        {"windows back", ^{ dock(CFSTR("com.apple.showdesktop.awake")); }, NULL},
        {"full screen", ^{ main(^{ [NSApp activateIgnoringOtherApps:YES]; [window toggleFullScreen:nil]; }); }, NULL},
        {"window again", ^{ main(^{ [window toggleFullScreen:nil]; }); }, NULL},
        {"text under a finger", ^{ list(own); }, NULL},
        {"notifications", ^{ if (!finger("tap %u %u %u\n", (unsigned)((NSMaxX(all) - 40) * scale), (unsigned)(14 * scale), 70, 0, 0)) perror("the finger"); }, NULL},
        {"and away", ^{ if (!finger("tap %u %u %u\n", (unsigned)((NSMaxX(all) - 40) * scale), (unsigned)(14 * scale), 70, 0, 0)) perror("the finger"); }, NULL},
        {"Settings, a finger", ^{ list(@"System Settings"); }, "com.apple.systempreferences"},
        {"Safari, a finger", ^{ list(@"Safari"); }, "com.apple.Safari"},
    };
    enum {Steps = sizeof step / sizeof step[0]};
    static PaceSum total[Steps];
    static PaceList pictures;
    unsigned rounds[Steps] = {0};
    sleep(2);
    main(^{ [window setFrame:small display:YES]; });
    sleep(1);
    for (unsigned round = 0; round <= self.all; ++round)            // the first round is told apart: it may still compile
        for (unsigned i = 0; i < Steps; ++i) {
            if (step[i].after) {                                    // that program in front
                [[NSRunningApplication runningApplicationsWithBundleIdentifier:@(step[i].after)].firstObject activateWithOptions:0];
                sleep(1);
            } else if (!i) main(^{ [NSApp activateIgnoringOtherApps:YES]; });
            char what[40];
            snprintf(what, sizeof what, "%u %s", round, step[i].name);
            collect(&pictures);
            pictures.lost = 0;
            if (!i) step[i].start();                                // it takes the window away first
            const uint64_t start = now();
            if (i) step[i].start();
            usleep(1900000);
            collect(&pictures);
            const PaceSum s = pace_sum(&pictures, start, start + 1900000);
            pace_print(what, s);
            if (s.longest > 17000) pace_gaps(&pictures, start, start + 1900000, 17000);
            if (round) pace_add(&total[i], s), ++rounds[i];
            fflush(stdout);
            usleep(300000);
        }
    puts("\nwithout the first round:");
    for (unsigned i = 0; i < Steps; ++i) pace_total(step[i].name, total[i], rounds[i]);
    return 0;
}

- (void)step:(CADisplayLink *)link
{
    (void)link;
    const NSRect screen = dragScreen().visibleFrame;
    // At least 400 points of travel: the Safari-sized window has none on this screen (1520 - 1400 - 120 = 0, rounds 71 to 83 measured the
    // path's own ceiling of 89 places a second), so it goes up to 340 points off the right edge, as a dragged window may.
    const double t = (now() - self.began) / 1e6, w = fmax(NSWidth(screen) - dragW() - 120, 400);
    const NSPoint to = NSMakePoint(round(NSMinX(screen) + 60 + w * (0.5 - 0.5 * cos(t * 2.4))), round(NSMidY(screen) - dragH() / 2 + 40 * sin(t * 3.1)));
    const NSPoint at = self.window.frame.origin;
    if (to.x != at.x || to.y != at.y) ++self.places;
    [self.window setFrameOrigin:to];
    ++self.steps;
}

- (int)measureDrag
{
    static PaceList list;
    PaceSum by = {0}, finger = {0};
    sleep(3);
    if (gWide) printf("the window is %.0fx%.0f points on screen %u of %lu\n", dragW(), dragH(), gWide == 2 && NSScreen.screens.count > 1 ? 2 : 1, (unsigned long)NSScreen.screens.count);
    for (unsigned way = 0; way < (gWide == 2 ? 1u : 2u); ++way) {       // no finger on a second screen
        for (unsigned i = 0; i < self.drag + 1; ++i) {              // the first round is told apart: it may still compile
            char what[40], text[64];
            snprintf(what, sizeof what, "%s %u", way ? "by a finger" : "by the program", i);
            const NSRect screen = dragScreen().visibleFrame;
            dispatch_sync(dispatch_get_main_queue(), ^{
                self.began = now(), self.steps = 0, self.places = 0;
                if (way) [self.window setFrameOrigin:NSMakePoint(NSMinX(screen) + 60, NSMidY(screen) - dragH() / 2)];
                self.link.paused = way != 0;
            });
            if (way) {
                usleep(700000);
                __block NSPoint from;
                __block double wide;
                dispatch_sync(dispatch_get_main_queue(), ^{
                    const NSRect all = NSScreen.screens.firstObject.frame, at = self.window.frame;
                    const double scale = NSScreen.screens.firstObject.backingScaleFactor;
                    from = NSMakePoint((NSMidX(at) - NSMinX(all)) * scale, (NSMaxY(all) - NSMaxY(at) + 14) * scale);
                    wide = fmax(NSWidth(screen) - dragW() - 120, 400) * scale;      // the same 400 points at least: 80 device pixels up in 0.7 s moved the large window 0.35 point a refresh
                });
                const int length = snprintf(text, sizeof text, "drag %u %u %u %u 5200\n", (unsigned)from.x, (unsigned)from.y, (unsigned)(from.x + wide), (unsigned)from.y + 80);
                if (length > 48 || write(gPace, text, (size_t)length) != length) return perror("the drag"), 1;
            }
            usleep(800000);
            collect(&list);
            const uint64_t start = now();
            __block NSPoint before, after;
            dispatch_sync(dispatch_get_main_queue(), ^{ before = self.window.frame.origin; });
            usleep(330000);
            dispatch_sync(dispatch_get_main_queue(), ^{ after = self.window.frame.origin; });
            usleep(3670000);
            collect(&list);
            const uint64_t end = start + 4000000;
            const PaceSum s = pace_sum(&list, start, end);
            pace_print(what, s);
            if (before.x == after.x && before.y == after.y) puts("    the window did not move");
            if (!way) printf("    %u steps of the program, %u moved the window, %.1f a second\n", self.steps, self.places, self.places * 1e6 / (now() - self.began));
            pace_gaps(&list, start, end, 13000);
            (void)gpu_times("    graphics calls: ", start * 1000, end * 1000, 300);   // the driver's record of the span: who called what, for how long
            if (list.lost) printf("%-22s %llu pictures were not read in time\n", "", list.lost), list.lost = 0;
            if (i) pace_add(way ? &finger : &by, s);
            fflush(stdout);
            dispatch_sync(dispatch_get_main_queue(), ^{ self.link.paused = YES; });
            usleep(1500000);
        }
    }
    pace_total("moved by the program", by, self.drag);
    if (gWide != 2) pace_total("dragged by a finger", finger, self.drag);
    return 0;
}

- (int)measure
{
    static PaceList list;
    PaceSum bigger = {0}, smaller = {0};
    __block NSButton *button;
    dispatch_sync(dispatch_get_main_queue(), ^{ button = [self.window standardWindowButton:NSWindowCloseButton]; });
    if (!button) return puts("this window has no buttons"), 1;
    collect(&list);
    list.lost = 0;
    sleep(2);
    // A screen that is not still by itself (a brightness fade, a film) would be measured too.
    collect(&list);
    const uint64_t t = now();
    pace_print("untouched, 1 s", pace_sum(&list, t - 1000000, t));
    list.lost = 0;
    for (unsigned i = 0; i < self.rounds; ++i) {
        char what[40];
        snprintf(what, sizeof what, "tap %u on the buttons", i + 1);
        if (![self tap:[self middleOf:button] named:what into:i ? &bigger : NULL]) return 1;       // the first one is told apart: it may still compile
        snprintf(what, sizeof what, "tap %u beside them", i + 1);
        if (![self tap:[self middleOf:self.window.contentView] named:what into:i ? &smaller : NULL]) return 1;
    }
    if (self.rounds > 1) pace_total("buttons, without the first", bigger, self.rounds - 1), pace_total("beside, without the first", smaller, self.rounds - 1);
    return 0;
}
@end

// AppKit refuses a program that has changed its user, so another one is started in place of this, with the device open.
static int asUser(uid_t uid, unsigned rounds, unsigned full, unsigned drag, unsigned all)
{
    const struct passwd *found = uid ? getpwuid(uid) : NULL;
    char name[256], home[PATH_MAX], self[PATH_MAX], device[16], times[16], fulls[16], drags[16], alls[16], wides[16], plains[16];
    uint32_t size = sizeof self;
    if (found) {
        const gid_t group = found->pw_gid;
        strlcpy(name, found->pw_name, sizeof name), strlcpy(home, found->pw_dir, sizeof home);
        snprintf(device, sizeof device, "%d", gPace), snprintf(times, sizeof times, "%u", rounds), snprintf(fulls, sizeof fulls, "%u", full), snprintf(drags, sizeof drags, "%u", drag), snprintf(alls, sizeof alls, "%u", all), snprintf(wides, sizeof wides, "%u", gWide), snprintf(plains, sizeof plains, "%u", gPlain);
        if (!_NSGetExecutablePath(self, &size) && !setenv("HOME", home, 1) && !setenv("USER", name, 1) && !initgroups(name, (int)group) && !setgid(group) &&
            !setuid(uid) && !chdir("/"))
            execl(self, self, "--device", device, "--rounds", times, "--full", fulls, "--drag", drags, "--all", alls, "--wide", wides, "--plain", plains, NULL);
    }
    perror("cannot become the user");
    return 2;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        unsigned rounds = 10, seconds = 0, full = 0, drag = 0, all = 0;
        uid_t uid = 501;
        for (int i = 1; i + 1 < argc; i += 2) {
            const unsigned value = (unsigned)strtoul(argv[i + 1], NULL, 10);
            if (!strcmp(argv[i], "--rounds")) rounds = value < 1 ? 1 : value > 100 ? 100 : value;
            else if (!strcmp(argv[i], "--full")) full = value > 50 ? 50 : value;
            else if (!strcmp(argv[i], "--drag")) drag = value > 20 ? 20 : value;
            else if (!strcmp(argv[i], "--all")) all = value > 20 ? 20 : value;
            else if (!strcmp(argv[i], "--watch")) seconds = value > 3600 ? 3600 : value;
            else if (!strcmp(argv[i], "--user")) uid = value;
            else if (!strcmp(argv[i], "--wide")) gWide = value > 2 ? 2 : value;
            else if (!strcmp(argv[i], "--plain")) gPlain = value > 2 ? 2 : value;
            else if (!strcmp(argv[i], "--device")) gPace = (int)value;           // open already: from asUser
            else return fprintf(stderr, "usage: baldur-smooth [--rounds N | --full N | --drag N [--wide 1|2] [--plain 1|2] | --all N] [--user UID] | --watch SECONDS\n"), 2;
        }
        const bool opened = gPace >= 0;
        if (!opened) gPace = open("/dev/baldurpace", O_RDWR);
        if (gPace < 0) return perror("/dev/baldurpace (needs root, and baldur-pace=1 on the boot line)"), 2;
        if (seconds) return watch(seconds);
        if (!opened) return asUser(uid, rounds, full, drag, all);
        Smooth *smooth = [Smooth new];
        smooth.rounds = rounds, smooth.full = full, smooth.drag = drag, smooth.all = all;
        NSApplication *app = NSApplication.sharedApplication;
#ifdef PACE_REHEARSAL
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
#else
        app.activationPolicy = NSApplicationActivationPolicyRegular;
#endif
        app.delegate = smooth;
        [app run];
    }
    return 0;
}
