// SPDX-License-Identifier: BSD-2-Clause-Patent
// Do the three round buttons of a window grow smoothly under a finger? Measured without anybody: a window of this program's own, a tap on its close
// button (it does not close), one on its empty middle, ten times; the taps come from the touch driver as if a finger had made them, and the kernel says
// when each picture reached the panel. Needs baldur-pace=1 on the boot line and root for /dev/baldurpace; everything after opening that is done as the
// user. Prints times only.
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth [--rounds N] [--user UID]
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --full N         this window to full screen and back N times, then Safari's (if it is
//                                                                                  open) to full screen once, by two taps on its green button
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --safari 1       only Safari's, no window of this program's own before it
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --drag N         a translucent window that this program moves to and fro, N times 4 s
//                                                                   [--wide 1|2]    (1: a Safari-sized window of 1400x900 points; 2: that on the second screen, program only)
//                                                                                  (as others measure it: 580x250 points, one step a refresh), then the
//                                                                                  same window dragged by its title bar with a finger, N times 4 s
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --all N          what macOS itself animates, one after the other, N times each: windows
//                                                                                  that come, grow and shrink into the Dock, Mission Control, full screen,
//                                                                                  lists under a finger. Open some windows first
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --apps N         the Apps window (what macOS 26 has instead of Launchpad) opened and
//                                                                                  closed N times, no window of this program's own; for a cold start
//                                                                                  nothing may have opened it before
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-smooth --resize N       a window made larger and smaller by a finger on its lower right corner,
//                                                       [--whose 1|2|3|4] [--move 1] N times 4 s: 1 Safari's largest, 2 an empty one of this program, 3 one full
//                                                                                  of text, 4 one of frosted glass; with --move 1 dragged by its title bar instead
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
#include <sys/time.h>
#include <unistd.h>
#include "GpuTimes.h"
#include "ImportSteps.h"
#include "PaceStats.h"
#include "Windows.h"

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

// Sleeps to a time, and not at all when it is over: a difference that wraps round would sleep for an hour.
static void until(uint64_t at)
{
    for (uint64_t t; (t = now()) < at;) usleep((useconds_t)(at - t));
}

// The time by the kernel's clock, as in dmesg and in the governor's lines, and by the clock on the wall, as in the system's log.
static void sayWhen(uint64_t at)
{
    struct timeval wall;
    const uint64_t t = now();
    gettimeofday(&wall, NULL);
    const uint64_t us = (uint64_t)wall.tv_sec * 1000000 + (uint64_t)wall.tv_usec - t + at;
    const time_t whole = (time_t)(us / 1000000);
    char text[16] = "";
    strftime(text, sizeof text, "%H:%M:%S", localtime(&whole));
    printf("at %.1f s of the kernel's clock, %s.%03u\n", at / 1e6, text, (unsigned)(us / 1000 % 1000));
}

@interface Smooth : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property unsigned rounds, full, safari, drag, all, apps, times, resize, whose, sizes, steps, places, wide;   // sizes: how often this program's window got another size; wide: 1 a Safari-sized window (1400x900 points), 2 the same on the second screen; places: steps that moved the window
@property bool moving, byTitle;
@property uint64_t began;
@property(strong) CADisplayLink *link;
@property(strong) NSWindow *window;
@end

@implementation Smooth
- (BOOL)windowShouldClose:(NSWindow *)sender { (void)sender; return NO; }
- (void)windowDidResize:(NSNotification *)note { (void)note; ++self.sizes; }

- (NSView *)plain
{
    NSView *plain = [NSView new];
    plain.wantsLayer = YES;
    plain.layer.backgroundColor = NSColor.systemTealColor.CGColor;
    return plain;
}
- (NSView *)glass
{
    NSVisualEffectView *glass = [NSVisualEffectView new];
    glass.material = NSVisualEffectMaterialHUDWindow, glass.blendingMode = NSVisualEffectBlendingModeBehindWindow, glass.state = NSVisualEffectStateActive;
    return glass;
}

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
    if (self.full || self.all || (self.resize && self.whose == 3)) {            // something to draw again at the new size
        NSScrollView *scroll = [NSTextView scrollableTextView];
        NSMutableString *text = [NSMutableString new];
        for (unsigned i = 0; i < 400; ++i) [text appendFormat:@"%u  The quick brown fox jumps over the lazy dog. 天地玄黄，宇宙洪荒。日月盈昃，辰宿列张。\n", i];
        ((NSTextView *)scroll.documentView).string = text;
        self.window.contentView = scroll;
        self.window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    }
    if (self.resize && self.whose >= 2) {                                       // as large as the lab makes Safari's
        const NSRect on = NSScreen.screens.firstObject.frame;
        [self.window setFrame:NSMakeRect(NSMinX(on) + 60, NSMaxY(on) - 50 - 780, 1240, 780) display:NO];
        if (self.whose == 2) self.window.contentView = [self plain];
        if (self.whose == 4) self.window.contentView = [self glass];
    }
    if (self.drag) {
        const NSRect on = dragScreen().visibleFrame;
        [self.window setFrame:NSMakeRect(NSMinX(on) + 60, NSMidY(on) - dragH() / 2, dragW(), dragH()) display:NO];
        if (gPlain) {                       // what a Safari window mostly is: an opaque picture; the glass blurs the desktop behind it anew for every picture
            self.window.contentView = [self plain];
            if (gPlain >= 2) self.window.hasShadow = NO;
        } else self.window.contentView = [self glass];
        self.link = [self.window displayLinkWithTarget:self selector:@selector(step:)];
        [self.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        self.link.paused = YES;
    }
#ifdef PACE_REHEARSAL                       // tests/pace_rehearsal.py: nobody shall see it
    self.window.alphaValue = 0, self.window.ignoresMouseEvents = YES;
    self.window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;   // Stage Manager leaves it
    [self.window orderBack:nil];
#else
    if (!self.apps && !self.safari && !(self.resize && self.whose < 2)) {
        [self.window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
#endif
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ exit(self.apps ? [self measureApps] : self.resize ? [self measureResize] : self.all ? [self measureAll] : self.drag ? [self measureDrag] : self.full || self.safari ? [self measureFull] : [self measure]); });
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

// With baldur-gpu-calls=1: every picture, and every wait for a driver's lock beside them (docs/performance.md, "Next: count the waits for the driver's lock").
static void tellLocks(const PaceList *list, uint64_t from, uint64_t to)
{
    if (!lock_times(from, to)) return;
    step_times(from, to, driver_times(from, to));
    printf("    pictures told: %u\n", pace_times(list, from, to));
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
    tellLocks(&list, start, start + 2000000);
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
#ifdef PACE_REHEARSAL
    NSString *const hers = @"org.baldur.nobody";                    // on the Mac that builds it somebody's own Safari may be open: leave it alone
#else
    NSString *const hers = @"com.apple.Safari";
#endif
    const CGRect best = largestWindow(hers, NULL);
    if (best.size.width < 300) return puts("Safari has no window"), 0;
    [[NSRunningApplication runningApplicationsWithBundleIdentifier:hers].firstObject activateWithOptions:0];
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
#ifdef PACE_REHEARSAL
    (void)what;
    return;
#endif
    void (*send)(CFStringRef, void *) = (void (*)(CFStringRef, void *))dlsym(RTLD_DEFAULT, "CoreDockSendNotification");
    if (send) send(what, NULL);
}
static bool finger(const char *format, unsigned a, unsigned b, unsigned c, unsigned d, unsigned ms)
{
    char text[64];
    const int length = snprintf(text, sizeof text, format, a, b, c, d, ms);
    return length < 48 && write(gPace, text, (size_t)length) == length;
}

- (int)measureAll
{
    NSWindow *window = self.window;
    const NSRect screen = NSScreen.screens.firstObject.visibleFrame, all = NSScreen.screens.firstObject.frame;
    const double scale = NSScreen.screens.firstObject.backingScaleFactor;
    const NSRect small = NSMakeRect(NSMidX(screen) - 300, NSMidY(screen) - 180, 600, 360), large = NSInsetRect(screen, 80, 40);
    void (^main)(dispatch_block_t) = ^(dispatch_block_t what) { dispatch_async(dispatch_get_main_queue(), what); };
    __block NSAlert *alert;
    void (^list)(NSString *) = ^(NSString *owner) {                 // a finger over that program's largest window, up and down, where nothing lies in front
        CGWindowID number = 0;
        const CGRect at = largestWindow(owner, &number);
        if (at.size.height < 200) return (void)printf("    %s has no window\n", owner ? owner.UTF8String : "this program");
        double across = CGRectGetMidX(at);
        const double up = at.size.height * 0.3;
        if (!freeColumn(number, at, CGRectGetMidY(at) - up, CGRectGetMidY(at) + up, &across)) puts("    other windows lie over it: the finger may touch them");
        const unsigned x = (unsigned)(across * scale), y = (unsigned)(CGRectGetMidY(at) * scale), d = (unsigned)(up * scale);
        if (!finger("drag %u %u %u %u %u\n", x, y + d, x, y - d, 1700)) perror("the finger");
    };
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
        {"text under a finger", ^{ list(nil); }, NULL},
        {"notifications", ^{ if (!finger("tap %u %u %u\n", (unsigned)((NSMaxX(all) - 40) * scale), (unsigned)(14 * scale), 70, 0, 0)) perror("the finger"); }, NULL},
        {"and away", ^{ if (!finger("tap %u %u %u\n", (unsigned)((NSMaxX(all) - 40) * scale), (unsigned)(14 * scale), 70, 0, 0)) perror("the finger"); }, NULL},
        {"Settings, a finger", ^{ list(@"com.apple.systempreferences"); }, "com.apple.systempreferences"},
        {"Safari, a finger", ^{ list(@"com.apple.Safari"); }, "com.apple.Safari"},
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

// The Apps window. The first opening is the one that matters here, so it is never added to the others.
- (int)measureApps
{
    static PaceList list;
    static Shares before, after;
    PaceSum total[2] = {{0}};
    bool byProgram = false;
    enum {Span = 2500000};
    unsigned good[2] = {0};
    NSMutableSet *ours = nil;                                       // the windows that came with the last opening
    const NSSize glass = NSScreen.screens.firstObject.frame.size;
    const double scale = NSScreen.screens.firstObject.backingScaleFactor;
    // Somebody opens it with a finger, and a finger raises the clocks: a short tap on the empty middle of the menu bar comes first. It is closed
    // without one, because a tap beside the window closes it by itself.
    dispatch_block_t tap = ^{
        if (!finger("tap %u %u %u\n", (unsigned)(glass.width * 0.62 * scale), (unsigned)(12 * scale), 40, 0, 0)) perror("the finger");
        usleep(60000);
    };
    sleep(2);
    for (unsigned i = 0; i < self.apps; ++i)
        for (unsigned way = 0; way < 2; ++way) {
            char what[40];
            snprintf(what, sizeof what, "%s %s %u", byProgram ? "Apps.app" : "Apps window", way ? "closes" : "opens", i + 1);
            NSSet *const windows = windowNumbers();
            shares_read(&before);
            if (!way) tap();
            collect(&list);
            list.lost = 0;
            const uint64_t start = now();
            if (!byProgram || way) dock(CFSTR("com.apple.launchpad.toggle"));       // what its picture in the Dock and the F4 key do
            else [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:@"/System/Applications/Apps.app"]];
            usleep(Span);
            collect(&list);
            shares_read(&after);
            const PaceSum s = pace_sum(&list, start, start + Span);
            sayWhen(start);
            pace_print(what, s);
            pace_print("  its first 0.6 s", pace_sum(&list, start, start + 600000));     // later it is quiet, and gaps of 100 ms are no fault
            pace_gaps(&list, start, start + 600000, 13000);
            pace_gaps(&list, start, start + Span, 13000);
            (void)pace_pauses(&list, start, start + Span);
            if (self.times) (void)pace_times(&list, start, start + Span);
            shares_tell(&before, &after);
            (void)gpu_times("    graphics calls: ", start * 1000, (start + Span) * 1000, 300);
            if (list.lost) printf("%-22s %llu pictures were not read in time: does not count\n", "", list.lost);
            fflush(stdout);
            if (!way) ours = [windowNumbers() mutableCopy], [ours minusSet:windows];
            else if ([windowNumbers() intersectsSet:ours]) puts("    it did not close: a tap beside it"), tap(), usleep(1500000);
            if (!way && !newWindows(windows)) {
                puts("    no window came");
                if (byProgram) return 1;
#ifdef PACE_REHEARSAL
                return 1;
#endif
                byProgram = true, --i;                                              // once more, by the program in /System/Applications
                break;
            }
            if (i && !list.lost) pace_add(&total[way], s), ++good[way];
            fflush(stdout);
            usleep(700000);
        }
    tap();                                                          // what of the pictures above the tap itself makes
    collect(&list);
    const uint64_t alone = now();
    until(alone + 1000000);
    collect(&list);
    pace_print("the tap alone", pace_sum(&list, alone, alone + 1000000));
    pace_total("opening, without the first", total[0], good[0]), pace_total("closing, without the first", total[1], good[1]);
    return 0;
}

#ifdef PACE_REHEARSAL                       // the finger of the kernel (BaldurTouch.cpp, baldur_touch_test) on this program's own window and nowhere else
- (void)rehearse:(NSSize)by for:(unsigned)ms
{
    dispatch_async(dispatch_get_main_queue(), ^{
        const NSRect at = self.window.frame;
        const uint64_t from = now();
        [NSTimer scheduledTimerWithTimeInterval:0.008 repeats:YES block:^(NSTimer *timer) {
            const uint64_t t = (now() - from) / 1000, u = t < 100 ? 0 : (t - 100) % 1400, part = u < 700 ? u : 1400 - u;
            const double w = by.width * part / 700, h = by.height * part / 700;
            if (t >= ms) [timer invalidate], [self.window setFrame:at display:YES];
            else if (self.byTitle) [self.window setFrameOrigin:NSMakePoint(NSMinX(at) + w, NSMinY(at) - h)];
            else [self.window setFrame:NSMakeRect(NSMinX(at), NSMinY(at) - h, NSWidth(at) + w, NSHeight(at) + h) display:YES];
        }];
    });
}
#endif

// A finger that takes a window's corner, or its title bar, and moves it to and fro. The kernel's finger rests 0.1 s and takes 0.7 s each way, so after
// four ways, 5.7 s, the window has its first size again.
- (int)measureResize
{
    static PaceList list;
    static Shares before, after;
    PaceSum total = {0};
    NSString *const program = self.whose < 2 ? @"com.apple.Safari" : nil;
    const double scale = NSScreen.screens.firstObject.backingScaleFactor;
    sleep(2);
    if (program) [[NSRunningApplication runningApplicationsWithBundleIdentifier:program].firstObject activateWithOptions:0];
    sleep(1);
    CGWindowID window = 0;
    const CGRect found = largestWindow(program, &window);
    if (program && (fabs(found.size.width - 1240) > 20 || fabs(found.size.height - 780) > 20)) puts("NOT THE SIZE THE LAB ASKED FOR: another window, or it was not placed");
    if (found.size.width < 700 || found.size.height < 500) return printf("no window that is large enough: %.0fx%.0f points\n", found.size.width, found.size.height), 1;
    const NSSize by = self.byTitle ? NSMakeSize(200, 50) : NSMakeSize(-fmin(360, found.size.width - 640), -fmin(220, found.size.height - 440));
    // Where to take it, in points from the corner; from the upper left one, as a share of the width and in points, for the title bar: above and
    // between a toolbar's buttons. What moves the window is right; a place that does nothing costs two seconds.
    static const double corners[][2] = {{-1, -1}, {-3, -3}, {1, 1}, {-6, -6}, {-10, -10}}, titles[][2] = {{0.25, 8}, {0.75, 8}, {0.24, 26}, {0.25, 12}};
    const unsigned places = self.byTitle ? sizeof titles / sizeof titles[0] : sizeof corners / sizeof corners[0];
    CGRect (^take)(unsigned, unsigned) = ^CGRect(unsigned place, unsigned ms) {
        const CGRect at = frameOf(window);
        const double x = self.byTitle ? CGRectGetMinX(at) + at.size.width * titles[place][0] : CGRectGetMaxX(at) + corners[place][0],
                     y = self.byTitle ? CGRectGetMinY(at) + titles[place][1] : CGRectGetMaxY(at) + corners[place][1];
        unsigned (^glass)(double) = ^unsigned(double points) { return (unsigned)(fmax(points, 0) * scale); };
        if (!finger("drag %u %u %u %u %u\n", glass(x), glass(y), glass(x + by.width), glass(y + by.height), ms)) perror("the finger");
#ifdef PACE_REHEARSAL
        [self rehearse:by for:ms];
#endif
        return at;
    };
    bool (^changed)(CGRect, CGRect) = ^bool(CGRect a, CGRect b) {
        if (CGRectIsEmpty(b)) return false;                         // it is gone
        const bool size = fabs(a.size.width - b.size.width) > 20 && fabs(a.size.height - b.size.height) > 20, place = fabs(a.origin.x - b.origin.x) > 20;
        return self.byTitle ? place && !size : size;
    };
    // Finding the place is the first resize of all: what it shows is told as well, for no later one is as cold.
    unsigned place = 0;
    for (; place < places; ++place) {
        collect(&list);
        list.lost = 0;
        const CGRect at = take(place, 1500);
        const uint64_t begun = now();
        until(begun + 600000);
        const CGRect middle = frameOf(window);
        until(begun + 2100000);
        if (!changed(at, middle)) continue;
        collect(&list);
        printf("window %.0fx%.0f points, by up to %.0fx%.0f, held at place %u; refresh %.1f ms\n", found.size.width, found.size.height, by.width, by.height, place + 1, 1000.0 / fmax(NSScreen.screens.firstObject.maximumFramesPerSecond, 1));
        sayWhen(begun);
        pace_print("the first time", pace_sum(&list, begun + 100000, begun + 1500000));
        pace_gaps(&list, begun + 100000, begun + 1500000, 13000);
        (void)pace_pauses(&list, begun + 100000, begun + 1500000);
        if (list.lost) printf("%-22s %llu pictures were not read in time: does not count\n", "", list.lost);
        break;
    }
    if (place == places) return puts(self.byTitle ? "no place on the title bar moves this window" : "no place at the corner changes this window's size"), 1;
    enum {Way = 700000, Span = 4000000};
    PaceSum starts = {0}, ways[2] = {{0}};
    unsigned good = 0;
    for (unsigned i = 0; i <= self.resize; ++i) {                   // the first round is told apart: it may still compile
        char what[40];
        snprintf(what, sizeof what, "%s %u", self.byTitle ? "moved" : "resized", i);
        shares_read(&before);
        collect(&list);
        list.lost = 0;
        const CGRect at = take(place, 5700);
        const uint64_t begun = now(), start = begun + 100000 + Way, end = start + Span;     // from the first time the window is at its smallest
        until(start + 30000);
        const unsigned sizes = self.sizes;
        const CGRect one = frameOf(window);                         // there
        until(start + Way + 30000);
        const CGRect back = frameOf(window);                        // and as large as it was
        until(start + 4 * Way + 30000);
        const CGRect two = frameOf(window);                         // and there again, two ways to and fro later
        until(end);
        const unsigned made = self.sizes - sizes;
        until(end + 1300000);                                       // the finger is up and the window at rest
        collect(&list);
        shares_read(&after);
        const PaceSum s = pace_sum(&list, start, end), first = pace_sum(&list, begun + 100000, start);
        sayWhen(start);
        pace_print(what, s);
        pace_print("  its first way", first);                       // after a rest of 1.2 s, the first time 0.7 s: with whatever the clocks need to rise
        pace_gaps(&list, begun + 100000, start, 13000);
        (void)pace_pauses(&list, begun + 100000, start);
        if (!program && !self.byTitle) printf("    %.1f sizes a second by the program\n", made / 3.97);
        pace_gaps(&list, start, end, 13000);
        (void)pace_late(&list, start, end);
        (void)pace_pauses(&list, start, end);
        shares_tell(&before, &after);
        (void)gpu_times("    graphics calls: ", start * 1000, end * 1000, 300);
        tellLocks(&list, start, end);
        if (list.lost) printf("%-22s %llu pictures were not read in time\n", "", list.lost);
        const bool followed = changed(at, one) && changed(one, back) && changed(at, two);
        if (!followed) puts("    the window did not follow");
        if (!followed || list.lost) puts("    not counted");
        else if (i) {
            ++good, pace_add(&total, s), pace_add(&starts, first);
            for (uint64_t way = 0; start + way * Way < end; ++way) pace_add(&ways[way & 1], pace_sum(&list, start + way * Way, MIN(start + (way + 1) * Way, end)));
        }
        fflush(stdout);
        usleep(700000);
    }
    if (!good) return puts("no round counts"), 1;
    pace_total(self.byTitle ? "moved by a finger" : "resized by a finger", total, good);
    printf("%.1f pictures a second over the whole time, pauses and all\n", total.pictures * 1e6 / ((double)Span * good));
    if (!self.byTitle) pace_total("  growing", ways[0], good), pace_total("  shrinking", ways[1], good);
    pace_total("  its first way", starts, good);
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

// AppKit refuses a program that has changed its user, so another one is started in place of this, with the device open and the same words.
static int asUser(uid_t uid, int argc, char **argv)
{
    const struct passwd *found = uid ? getpwuid(uid) : NULL;
    char name[256], home[PATH_MAX], self[PATH_MAX], device[16];
    char **words = calloc((size_t)argc + 3, sizeof *words);
    uint32_t size = sizeof self;
    if (found && words) {
        const gid_t group = found->pw_gid;
        strlcpy(name, found->pw_name, sizeof name), strlcpy(home, found->pw_dir, sizeof home);
        snprintf(device, sizeof device, "%d", gPace);
        words[0] = self, words[1] = "--device", words[2] = device;
        for (int i = 1; i < argc; ++i) words[i + 2] = argv[i];
        if (!_NSGetExecutablePath(self, &size) && !setenv("HOME", home, 1) && !setenv("USER", name, 1) && !initgroups(name, (int)group) && !setgid(group) &&
            !setuid(uid) && !chdir("/"))
            execv(self, words);
    }
    perror("cannot become the user");
    return 2;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        unsigned rounds = 10, seconds = 0, full = 0, drag = 0, all = 0, apps = 0, resize = 0, whose = 1, move = 0, times = 0, safari = 0;
        uid_t uid = 501;
        for (int i = 1; i + 1 < argc; i += 2) {
            const unsigned value = (unsigned)strtoul(argv[i + 1], NULL, 10);
            if (!strcmp(argv[i], "--rounds")) rounds = value < 1 ? 1 : value > 100 ? 100 : value;
            else if (!strcmp(argv[i], "--full")) full = value > 50 ? 50 : value;
            else if (!strcmp(argv[i], "--safari")) safari = value != 0;
            else if (!strcmp(argv[i], "--drag")) drag = value > 20 ? 20 : value;
            else if (!strcmp(argv[i], "--all")) all = value > 20 ? 20 : value;
            else if (!strcmp(argv[i], "--apps")) apps = value > 20 ? 20 : value;
            else if (!strcmp(argv[i], "--times")) times = value;                  // every picture of an opening, for baldur-watch and the film
            else if (!strcmp(argv[i], "--resize")) resize = value > 20 ? 20 : value;
            else if (!strcmp(argv[i], "--whose")) whose = value < 1 || value > 4 ? 1 : value;
            else if (!strcmp(argv[i], "--move")) move = value;
            else if (!strcmp(argv[i], "--watch")) seconds = value > 3600 ? 3600 : value;
            else if (!strcmp(argv[i], "--user")) uid = value;
            else if (!strcmp(argv[i], "--wide")) gWide = value > 2 ? 2 : value;
            else if (!strcmp(argv[i], "--plain")) gPlain = value > 2 ? 2 : value;
            else if (!strcmp(argv[i], "--device")) gPace = (int)value;           // open already: from asUser
            else return fprintf(stderr, "usage: baldur-smooth [--rounds N | --full N | --safari 1 | --drag N [--wide 1|2] [--plain 1|2] | --all N | --apps N [--times 1] | --resize N [--whose 1|2|3|4] [--move 1]] [--user UID] | --watch SECONDS\n"), 2;
        }
        const bool opened = gPace >= 0;
        if (!opened) gPace = open("/dev/baldurpace", O_RDWR);
        if (gPace < 0) return perror("/dev/baldurpace (needs root, and baldur-pace=1 on the boot line)"), 2;
        if (seconds) return watch(seconds);
        if (!opened) return asUser(uid, argc, argv);
        Smooth *smooth = [Smooth new];
        smooth.rounds = rounds, smooth.full = safari ? 0 : full, smooth.safari = safari, smooth.drag = drag, smooth.all = all, smooth.apps = apps, smooth.times = times, smooth.resize = resize, smooth.whose = whose, smooth.byTitle = move != 0;
        NSApplication *app = NSApplication.sharedApplication;
#ifdef PACE_REHEARSAL
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
#else
        app.activationPolicy = apps || safari ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular;     // the Apps window: over the desktop as it is
#endif
        app.delegate = smooth;
        [app run];
    }
    return 0;
}
