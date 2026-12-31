// SPDX-License-Identifier: BSD-2-Clause-Patent
// A window of this program's own, dragged by its title bar by the mouse the kernel pretends (package/BaldurTouch/BaldurMouse.cpp, baldur-mouse=1) or by
// the finger the touch driver pretends (/dev/baldurpace, baldur-pace=1), on the screen asked for; and what became of every report: when macOS delivered
// the event, when the pointer was there, when the window had moved, and at each refresh of that screen where both were (MouseStats.h). Nobody touches
// anything. Needs root for the devices; everything after opening them is done as the user. Prints numbers only.
//   sudo launchctl asuser 501 /private/var/ngpu/bin/baldur-mousedrag --user 501 [--screen 1|2] [--rate 125|1000] [--step16 32] [--amplitude 175]
//                                                                    [--seconds 6] [--finger 1] [--uneven 1] [--watch 1] [--raw FILE]
// --screen 2: the second screen (the pretended monitor, or a real one on the cable). --rate: reports a second. --step16: sixteenths of a count a report
// (32: two counts; 4: a quarter, so that 1000 reports a second make the same movement as 125 at 32, three of four reports empty). --amplitude: counts
// from the start to the turn (175 at two counts a report and 125 a second: 0.7 s each way, as the finger goes). --finger 1: the same window dragged by the
// pretended finger instead, on the first screen only; its amplitude in points. --raw FILE: every record, a line each, for a later look.
// --uneven 1: the reports as far apart as a real wireless mouse's were (MousePlay.h, kWirelessGaps). --watch 1: the window's place is asked of WindowServer
// every millisecond; NSWindowDidMove comes ten times a second only (round 229) and says nothing about its steps.
// How the mouse gets onto the window: the pointer is brought near the top middle of the screen by moves whose effect is measured (acceleration makes a
// count more than a point), then the window is put under it so that the pointer sits 14 points below its top edge, on the title bar; the press and the
// sway follow. "placed:" in the account says whether that worked; without it nothing is measured.
#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <os/lock.h>
#include <pthread.h>
#include <pwd.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
#include "MouseStats.h"

static int gMouse = -1, gPace = -1;
static MouseData gData;
static os_unfair_lock gLock = OS_UNFAIR_LOCK_INIT;      // the records written from more than one thread: the refreshes and the window's last place
static double gWindowX, gWindowY;                       // the window's top left in global points, as this program last learnt it
static _Atomic bool gRecording, gPolling;
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static CGPoint pointer(void) { CGEventRef e = CGEventCreate(NULL); const CGPoint p = CGEventGetLocation(e); CFRelease(e); return p; }

static void notePointer(uint64_t t, CGPoint p) { if (gData.nPointer < MouseMost) gData.pointer[gData.nPointer++] = (MousePlace){t, p.x, p.y}; }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static CVReturn tick(CVDisplayLinkRef link, const CVTimeStamp *at, const CVTimeStamp *out, CVOptionFlags flags, CVOptionFlags *outFlags, void *context)
{
    (void)link; (void)at; (void)out; (void)flags; (void)outFlags; (void)context;
    if (!atomic_load(&gRecording)) return kCVReturnSuccess;
    const uint64_t t = now();
    const CGPoint p = pointer();
    os_unfair_lock_lock(&gLock);
    if (gData.nRefresh < MouseRefreshMost) gData.refresh[gData.nRefresh++] = (MouseRefresh){t, p.x, p.y, gWindowX, gWindowY};
    os_unfair_lock_unlock(&gLock);
    return kCVReturnSuccess;
}
#pragma clang diagnostic pop

// The pointer's place whenever it changes, looked at every quarter of a millisecond; and, should no event monitor see anything, the last event's own
// time as the HID system tells it (no permission needed), kept apart and used only then.
static uint64_t gAgeNs[MouseMost];
static uint64_t gAgeSeen[MouseMost];
static uint32_t gAges;
static void *poll(void *arg)
{
    (void)arg;
    double lx = -1, ly = -1;
    while (atomic_load(&gPolling)) {
        const uint64_t t = now();
        const CGPoint p = pointer();
        if (p.x != lx || p.y != ly) notePointer(t, p), lx = p.x, ly = p.y;
        double age = 1e9;
        for (int k = 0; k < 2; ++k) {
            const double a = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, k ? kCGEventLeftMouseDragged : kCGEventMouseMoved);
            if (a < age) age = a;
        }
        if (age < 1) {
            const uint64_t at = now() - (uint64_t)(age * 1e9);
            if ((!gAges || at > gAgeNs[gAges - 1] + 400000ull) && gAges < MouseMost) gAgeNs[gAges] = at, gAgeSeen[gAges] = now(), ++gAges;
        }
        usleep(250);
    }
    return NULL;
}

// The window's place as WindowServer has it, every millisecond.
static uint32_t gWatched;                               // the window's number; 0: not watched
static uint32_t gLooks;
static void *watch(void *arg)
{
    (void)arg;
    double lx = -1e9, ly = -1e9;
    while (atomic_load(&gPolling)) {
        @autoreleasepool {
            const void *number = (const void *)(uintptr_t)gWatched;
            CFArrayRef one = CFArrayCreate(NULL, &number, 1, NULL);
            NSArray *found = CFBridgingRelease(CGWindowListCreateDescriptionFromArray(one));
            CFRelease(one);
            CGRect at;
            NSDictionary *bounds = found.count ? found[0][(__bridge id)kCGWindowBounds] : nil;
            if (bounds && CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)bounds, &at)) {
                ++gLooks;
                if (at.origin.x != lx || at.origin.y != ly) {
                    lx = at.origin.x, ly = at.origin.y;
                    os_unfair_lock_lock(&gLock);
                    gWindowX = lx, gWindowY = ly;
                    if (atomic_load(&gRecording) && gData.nWindow < MouseMost) gData.window[gData.nWindow++] = (MousePlace){now(), lx, ly};
                    os_unfair_lock_unlock(&gLock);
                }
            }
        }
        usleep(700);
    }
    return NULL;
}

@interface Drag : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (strong) NSWindow *window;
@property (strong) id globalMonitor, localMonitor;
@property unsigned screen, rate, step16, amplitude, seconds, finger, uneven, watch;
@property (strong) NSString *raw;
@end

@implementation Drag

- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 600, 300) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                                               backing:NSBackingStoreBuffered defer:NO];
    self.window.releasedWhenClosed = NO;
    self.window.title = @"";
    NSView *plain = [NSView new];                       // what a Safari window mostly is: an opaque picture
    plain.wantsLayer = YES;
    plain.layer.backgroundColor = NSColor.systemTealColor.CGColor;
    self.window.contentView = plain;
    self.window.delegate = self;
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ exit([self run]); });
}

- (void)noteWindow                                      // main thread: the window's top left in global points
{
    if (gWatched) return;                               // watch() knows better
    const NSRect at = self.window.frame, all = NSScreen.screens.firstObject.frame;
    const double x = NSMinX(at), y = NSMaxY(all) - NSMaxY(at);
    os_unfair_lock_lock(&gLock);
    gWindowX = x, gWindowY = y;
    if (atomic_load(&gRecording) && gData.nWindow < MouseMost) gData.window[gData.nWindow++] = (MousePlace){now(), x, y};
    os_unfair_lock_unlock(&gLock);
}
- (void)windowDidMove:(NSNotification *)note { (void)note; [self noteWindow]; }

- (void)noteEvent:(NSEvent *)e
{
    if (!atomic_load(&gRecording)) return;
    uint8_t type = 0;
    switch (e.type) {
    case NSEventTypeMouseMoved: type = 1; break;
    case NSEventTypeLeftMouseDragged: type = 2; break;
    case NSEventTypeLeftMouseDown: type = 3; break;
    case NSEventTypeLeftMouseUp: type = 4; break;
    default: return;
    }
    CGEventRef c = e.CGEvent;
    const CGPoint p = c ? CGEventGetLocation(c) : CGPointZero;
    const uint64_t own = c ? CGEventGetTimestamp(c) : (uint64_t)(e.timestamp * 1e9);
    os_unfair_lock_lock(&gLock);
    if (gData.nEvent < MouseMost) gData.event[gData.nEvent++] = (MouseEvent){own, now(), p.x, p.y, type};
    os_unfair_lock_unlock(&gLock);
}

static bool tell(int device, const char *text)
{
    const size_t length = strlen(text);
    return device >= 0 && write(device, text, length) == (ssize_t)length;
}

// Brings the pointer to within 150 points of `target` by moves of the pretended mouse, measuring what a count moves it (acceleration); NO when it
// cannot, as when the displays are not side by side the way the pointer is asked to go: then one axis at a time.
- (BOOL)bringPointerTo:(CGPoint)target
{
    double gain = 1.5;
    int axis = 0;                                       // 0 both, 1 x only, 2 y only
    for (int round = 0; round < 12; ++round) {
        const CGPoint p = pointer();
        double dx = target.x - p.x, dy = target.y - p.y;
        if (hypot(dx, dy) < 150) return YES;
        if (axis == 1) dy = 0; else if (axis == 2) dx = 0;
        const long cx = lround(dx / gain), cy = lround(dy / gain);
        if (!cx && !cy) { axis = axis == 1 ? 2 : 1; continue; }
        unsigned n = (unsigned)fmax(10, fmax(labs(cx), labs(cy)) / 6.0);      // six counts a report at most
        if (n > 2000) n = 2000;
        char text[64];
        snprintf(text, sizeof text, "move %ld %ld %u\n", cx, cy, n);
        if (!tell(gMouse, text)) return perror("the move"), NO;
        usleep((useconds_t)(n * 1000000.0 / self.rate + 300000));
        const CGPoint q = pointer();
        const double moved = hypot(q.x - p.x, q.y - p.y), asked = hypot((double)cx, (double)cy);
        if (moved > 20) gain = fmin(8, fmax(0.3, moved / asked));
        else axis = axis == 1 ? 2 : 1;                  // stuck at an edge: the other way round the corner
    }
    return NO;
}

- (int)run
{
    sleep(2);
    NSArray<NSScreen *> *screens = NSScreen.screens;
    const unsigned which = self.screen ? self.screen : 1;
    printf("screens %lu\n", (unsigned long)screens.count);
    for (unsigned i = 0; i < screens.count; ++i) {
        const CGDirectDisplayID id = [screens[i].deviceDescription[@"NSScreenNumber"] unsignedIntValue];
        const CGRect b = CGDisplayBounds(id);
        printf("screen %u: %.0fx%.0f at %.0f,%.0f, %.0fx, built in %d\n", i + 1, b.size.width, b.size.height, b.origin.x, b.origin.y, screens[i].backingScaleFactor, CGDisplayIsBuiltin(id));
    }
    if (which > screens.count || (self.finger && which != 1)) return printf("NOT PLACED: no screen %u for %s\n", which, self.finger ? "a finger" : "the mouse"), 1;
    NSScreen *screen = screens[which - 1];
    const CGDirectDisplayID display = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    const CGRect bounds = CGDisplayBounds(display);
    double hz = 0;
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
    if (mode) hz = CGDisplayModeGetRefreshRate(mode), CGDisplayModeRelease(mode);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CVDisplayLinkRef link = NULL;
    if (CVDisplayLinkCreateWithCGDisplay(display, &link) == kCVReturnSuccess) {
        if (hz <= 0) { const CVTime t = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(link); if (t.timeValue > 0) hz = (double)t.timeScale / (double)t.timeValue; }
        CVDisplayLinkSetOutputCallback(link, tick, NULL);
    }
#pragma clang diagnostic pop
    // The window where the drag begins: the title bar's middle 134 points below the screen's top edge, under the pointer (the mouse) or where the
    // finger will press. 900x500 points, or what the screen allows (the panel stands upright: 800 wide).
    const NSRect all = screens.firstObject.frame, visible = screen.visibleFrame;
    const double w = fmin(900, NSWidth(visible) - 60), h = fmin(500, NSHeight(visible) - 200);
    CGPoint at = CGPointMake(CGRectGetMidX(bounds), bounds.origin.y + 134);     // global points, the top left of the main display 0,0
    const char *placed = "yes";
    if (!self.finger) {
        char text[32];
        snprintf(text, sizeof text, "rate %u\n", self.rate);
        if (!tell(gMouse, text)) return perror("the rate"), 2;
        if (![self bringPointerTo:at]) placed = "NOT PLACED: the pointer could not be brought onto the screen";
        at = pointer();
    }
    __block BOOL onTitle = NO;
    dispatch_sync(dispatch_get_main_queue(), ^{
        const double cocoaY = NSMaxY(all) - at.y;
        NSRect frame = NSMakeRect(at.x - w / 2, cocoaY - h + 14, w, h);
        if (NSMinX(frame) < NSMinX(visible)) frame.origin.x = NSMinX(visible);
        if (NSMaxX(frame) > NSMaxX(visible)) frame.origin.x = NSMaxX(visible) - w;
        [self.window setFrame:frame display:YES];
        [self.window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        const NSRect title = NSMakeRect(NSMinX(frame) + 80, NSMaxY(frame) - 28, w - 160, 28);     // the title bar without the three buttons
        onTitle = NSPointInRect(NSMakePoint(at.x, cocoaY), title);
        [self noteWindow];
    });
    usleep(700000);
    if (!self.finger && !onTitle && !strcmp(placed, "yes")) placed = "NOT PLACED: the window could not be put under the pointer";
    const unsigned ms = self.seconds * 1000;
    // Everything recorded from here: the events, the pointer, the window, the refreshes.
    pthread_t poller, watcher;
    atomic_store(&gPolling, true);
    pthread_create(&poller, NULL, poll, NULL);
    if (self.watch) {
        dispatch_sync(dispatch_get_main_queue(), ^{ gWatched = (uint32_t)self.window.windowNumber; });
        pthread_create(&watcher, NULL, watch, NULL);
    }
    dispatch_sync(dispatch_get_main_queue(), ^{
        const NSEventMask mask = NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp;
        self.globalMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:mask handler:^(NSEvent *e) { [self noteEvent:e]; }];
        self.localMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask handler:^NSEvent *(NSEvent *e) { [self noteEvent:e]; return e; }];
    });
    notePointer(now(), pointer());
    atomic_store(&gRecording, true);
    if (link) CVDisplayLinkStart(link);
    usleep(300000);
    char text[64];
    const uint64_t asked = now();
    if (self.finger) {
        const double scale = screens.firstObject.backingScaleFactor;
        __block NSRect frame;
        dispatch_sync(dispatch_get_main_queue(), ^{ frame = self.window.frame; });
        const unsigned x = (unsigned)((NSMidX(frame) - NSMinX(all)) * scale), y = (unsigned)((NSMaxY(all) - NSMaxY(frame) + 14) * scale);
        snprintf(text, sizeof text, "drag %u %u %u %u %u\n", x, y, x + (unsigned)(self.amplitude * scale), y, ms);
        if (!tell(gPace, text)) return perror("the finger"), 2;
        gData.handed[gData.nHanded++] = (MouseHanded){asked + 100000000ull, 0, 0, 0, 0, 1, MousePress};        // it rests 0.1 s, then goes
        gData.handed[gData.nHanded++] = (MouseHanded){asked + ms * 1000000ull, 0, 1, 0, 0, 0, MouseRelease};
    } else if (strcmp(placed, "yes")) {
        snprintf(text, sizeof text, "stop\n");
    } else {
        snprintf(text, sizeof text, self.uneven ? "drag %u %u %u 1\n" : "drag %u %u %u\n", self.step16, self.amplitude, ms);
        if (!tell(gMouse, text)) return perror("the drag"), 2;
    }
    usleep((ms + 1200) * 1000);
    atomic_store(&gRecording, false);
    if (link) CVDisplayLinkStop(link);
    atomic_store(&gPolling, false);
    pthread_join(poller, NULL);
    if (self.watch) pthread_join(watcher, NULL), printf("the window's place asked of WindowServer %u times\n", gLooks);
    dispatch_sync(dispatch_get_main_queue(), ^{
        if (self.globalMonitor) [NSEvent removeMonitor:self.globalMonitor];
        if (self.localMonitor) [NSEvent removeMonitor:self.localMonitor];
    });
    // The kernel's record of what it handed over.
    if (!self.finger) {
        static char record[1 << 20];
        for (;;) {
            const ssize_t n = read(gMouse, record, sizeof record - 1);
            if (n <= 0) break;
            record[n] = 0;
            mouse_parse(&gData, record);
        }
    }
    // No event monitor saw anything (macOS kept the drag's events to itself): the HID system's own word on the last event's time stands in.
    bool anyMoving = false;
    for (uint32_t i = 0; i < gData.nEvent; ++i) if (gData.event[i].type == 1 || gData.event[i].type == 2) anyMoving = true;
    if (!anyMoving) {
        for (uint32_t i = 0; i < gAges && gData.nEvent < MouseMost; ++i) gData.event[gData.nEvent++] = (MouseEvent){gAgeNs[i], gAgeSeen[i], 0, 0, 2};
        printf("events: none seen by the monitors; %u taken from the HID system's time of the last event (their places unknown)\n", gAges);
    }
    MouseSetup setup = {which, (unsigned)screens.count, self.finger ? 0 : self.rate, self.finger ? 0 : self.step16 / 16.0, self.amplitude, self.seconds, hz,
                        screen.backingScaleFactor, (int)self.finger, placed};
    mouse_report(stdout, &gData, &setup);
    if (self.raw) {
        FILE *f = fopen(self.raw.UTF8String, "w");
        if (f) mouse_raw(f, &gData), fclose(f);
        else perror("the raw file");
    }
    fflush(stdout);
    return strcmp(placed, "yes") ? 1 : 0;
}
@end

// AppKit refuses a program that has changed its user, so another one is started in place of this, with the devices open and the same words.
static int asUser(uid_t uid, int argc, char **argv)
{
    const struct passwd *found = uid ? getpwuid(uid) : NULL;
    char name[256], home[PATH_MAX], self[PATH_MAX], mouse[16], pace[16];
    char **words = calloc((size_t)argc + 5, sizeof *words);
    uint32_t size = sizeof self;
    if (found && words) {
        const gid_t group = found->pw_gid;
        strlcpy(name, found->pw_name, sizeof name), strlcpy(home, found->pw_dir, sizeof home);
        snprintf(mouse, sizeof mouse, "%d", gMouse), snprintf(pace, sizeof pace, "%d", gPace);
        words[0] = self, words[1] = "--mouse-device", words[2] = mouse, words[3] = "--pace-device", words[4] = pace;
        for (int i = 1; i < argc; ++i) words[i + 4] = argv[i];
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
        Drag *drag = [Drag new];
        drag.screen = 1, drag.rate = 125, drag.step16 = 32, drag.amplitude = 175, drag.seconds = 6;
        uid_t uid = 0;
        bool opened = false;
        for (int i = 1; i + 1 < argc; i += 2) {
            const long value = strtol(argv[i + 1], NULL, 10);
            if (!strcmp(argv[i], "--screen")) drag.screen = value < 1 ? 1 : value > 8 ? 8 : (unsigned)value;
            else if (!strcmp(argv[i], "--rate")) drag.rate = value < 50 ? 50 : value > 1000 ? 1000 : (unsigned)value;
            else if (!strcmp(argv[i], "--step16")) drag.step16 = value < 1 ? 1 : value > 1024 ? 1024 : (unsigned)value;
            else if (!strcmp(argv[i], "--amplitude")) drag.amplitude = value < 1 ? 1 : value > 4000 ? 4000 : (unsigned)value;
            else if (!strcmp(argv[i], "--seconds")) drag.seconds = value < 1 ? 1 : value > 30 ? 30 : (unsigned)value;
            else if (!strcmp(argv[i], "--finger")) drag.finger = value != 0;
            else if (!strcmp(argv[i], "--uneven")) drag.uneven = value != 0;
            else if (!strcmp(argv[i], "--watch")) drag.watch = value != 0;
            else if (!strcmp(argv[i], "--raw")) drag.raw = @(argv[i + 1]);
            else if (!strcmp(argv[i], "--user")) uid = (uid_t)value;
            else if (!strcmp(argv[i], "--mouse-device")) gMouse = (int)value, opened = true;     // open already: from asUser
            else if (!strcmp(argv[i], "--pace-device")) gPace = (int)value;
            else return fprintf(stderr, "usage: baldur-mousedrag [--screen 1|2] [--rate 125|1000] [--step16 N] [--amplitude N] [--seconds N] [--finger 1] [--uneven 1] [--watch 1] [--raw FILE] [--user UID]\n"), 2;
        }
        if (!opened) {
            gMouse = open("/dev/baldurmouse", O_RDWR);
            gPace = open("/dev/baldurpace", O_RDWR);
            if (!drag.finger && gMouse < 0) return perror("/dev/baldurmouse (needs root, and baldur-mouse=1 on the boot line)"), 2;
            if (drag.finger && gPace < 0) return perror("/dev/baldurpace (needs root, and baldur-pace=1 on the boot line)"), 2;
            if (uid) return asUser(uid, argc, argv);
        }
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        app.delegate = drag;
        [app run];
    }
    return 0;
}
