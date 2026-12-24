// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-rotated: 4-way native display rotation agent for TB323FU macOS 27.3 (tb321fu-rotated of y700-gen3-macos, adapted).
// Runs in the Aqua session via /Library/LaunchAgents/org.baldur.rotated.plist. Differences to y700-gen3-macos: turns the desktop
// only when the Adreno draws it, waits until the desktop has been up for a while, and keeps an angle chosen in System Settings.
// Uses private MonitorPanel.framework (+[MPDisplayMgr sharedMgr], -[MPDisplay setOrientation:])
// with strict ObjC method type-encoding verification and CGDisplayRotation readback.
//
// Portrait: when the menu allows it (PortraitAllowed) and the kernel was started with baldur-portrait=1, the desktop follows how the tablet is
// held. The kernel says which edge is up (package/BaldurGopDisplay/PanelHold.cpp) and does half turns itself; this has WindowServer turn the
// desktop between landscape and portrait (Portrait.h) and tells the kernel, for the pen and the pointer. That a failed turn is asked for
// again after a growing pause, that a hand-made choice holds until the tablet is turned to another edge, and the fade to black around a turn
// are ideas of sm8750-rotated of MiaM1ku/Y700-5th-Gen-macOS (Leo Zhang, BSD-2-Clause-Patent), written anew here.
//
// Controls:
//   defaults write org.baldur.rotated TargetDegrees -int <0|90|180|270>
//   notifyutil -p org.baldur.rotated.prefs   (or SIGHUP)
// CLI:
//   baldur-rotated --probe
//   baldur-rotated --set <0|90|180|270> [--no-save]
//   baldur-rotated --portrait <on|off>             the menu's choice
//   baldur-rotated --state                         one line: how it is held, who turns by what, the desktop's size
//   baldur-rotated --hold <0|90|180|270|sensor>    for tests: as if the tablet were held so
//   baldur-rotated --tour [seconds]                for tests: once through all directions, so many seconds each, then everything as before
//   baldur-rotated --stderr
#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <notify.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <IOKit/IOMessage.h>
#include "HardwareGpu.h"
#include "Portrait.h"

#define APP_DOMAIN ROTATED_DOMAIN
#define PREFS_NOTIFY APP_DOMAIN ".prefs"

static os_log_t gLog;
static bool gStderr = false;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "baldur-rotated: %s\n", line);
}

static bool validDegrees(int d) {
    return d == 0 || d == 90 || d == 180 || d == 270;
}

static CGDirectDisplayID panelDisplay(void) {
    CGDirectDisplayID ids[8];
    uint32_t n = 0;
    if (CGGetOnlineDisplayList(8, ids, &n) == kCGErrorSuccess) {
        for (uint32_t i = 0; i < n; ++i) {
            if (CGDisplayIsBuiltin(ids[i])) return ids[i];
        }
        if (n > 0) return ids[0];
    }
    return CGMainDisplayID();
}

static int degreesShown(CGDirectDisplayID d) {
    if (!d) return -1;
    int deg = ((int)(CGDisplayRotation(d) + 0.5) % 360 + 360) % 360;
    return validDegrees(deg) ? deg : -1;
}

// The display driver makes the display landscape (boot-arg baldur-rotate): nothing to turn. An upright one is turned as on the Y700 Gen 4.
static int readBootDefaultDegrees(void) {
    CGDirectDisplayID d = panelDisplay();
    bool wide = CGDisplayPixelsWide(d) > CGDisplayPixelsHigh(d), turned = degreesShown(d) % 180 != 0;
    return wide != turned ? 0 : 90;
}

static bool onConsole(void) {
    CFDictionaryRef s = CGSessionCopyCurrentDictionary();
    if (!s) return true; // LoginWindow session
    CFBooleanRef b = (CFBooleanRef)CFDictionaryGetValue(s, kCGSessionOnConsoleKey);
    bool on = b && CFGetTypeID(b) == CFBooleanGetTypeID() && CFBooleanGetValue(b);
    CFRelease(s);
    return on;
}

static struct {
    bool ready;
    char why[200];
    Class mgr, display;
    SEL shared, withID, can, get, set;
} gMp;

static bool typesAre(Method m, const char *want) {
    if (!m) return false;
    const char *t = method_getTypeEncoding(m);
    char s[64];
    size_t k = 0;
    for (; t && *t && k + 1 < sizeof(s); ++t) {
        if (*t < '0' || *t > '9') s[k++] = *t;
    }
    s[k] = 0;
    return strcmp(s, want) == 0;
}

static void backendInit(void) {
    if (!dlopen("/System/Library/PrivateFrameworks/MonitorPanel.framework/MonitorPanel", RTLD_LAZY)) {
        snprintf(gMp.why, sizeof(gMp.why), "MonitorPanel dlopen failed: %s", dlerror());
        return;
    }
    gMp.mgr = objc_getClass("MPDisplayMgr");
    gMp.display = objc_getClass("MPDisplay");
    gMp.shared = sel_registerName("sharedMgr");
    gMp.withID = sel_registerName("displayWithID:");
    gMp.can = sel_registerName("canChangeOrientation");
    gMp.get = sel_registerName("orientation");
    gMp.set = sel_registerName("setOrientation:");
    const char *missing =
        !gMp.mgr ? "class MPDisplayMgr" :
        !gMp.display ? "class MPDisplay" :
        !typesAre(class_getClassMethod(gMp.mgr, gMp.shared), "@@:") ? "+[MPDisplayMgr sharedMgr]" :
        !typesAre(class_getInstanceMethod(gMp.mgr, gMp.withID), "@@:i") ? "-[MPDisplayMgr displayWithID:]" :
        !typesAre(class_getInstanceMethod(gMp.display, gMp.can), "B@:") ? "-[MPDisplay canChangeOrientation]" :
        !typesAre(class_getInstanceMethod(gMp.display, gMp.get), "i@:") ? "-[MPDisplay orientation]" :
        !typesAre(class_getInstanceMethod(gMp.display, gMp.set), "v@:i") ? "-[MPDisplay setOrientation:]" :
        NULL;
    if (missing) {
        snprintf(gMp.why, sizeof(gMp.why), "MonitorPanel missing %s", missing);
        return;
    }
    gMp.ready = true;
    snprintf(gMp.why, sizeof(gMp.why), "MonitorPanel MPDisplay -setOrientation:");
}

static id mpDisplay(CGDirectDisplayID d) {
    if (!gMp.ready || !d) return nil;
    id mgr = ((id (*)(Class, SEL))objc_msgSend)(gMp.mgr, gMp.shared);
    return mgr ? ((id (*)(id, SEL, int))objc_msgSend)(mgr, gMp.withID, (int)d) : nil;
}

static bool mpCanRotate(id display) {
    if (!display) return false;
    return ((BOOL (*)(id, SEL))objc_msgSend)(display, gMp.can) ? true : false;
}

// ---- the kernel's half (PanelHold.cpp), at the backlight's service, which comes up to half a minute after the desktop ----

static io_service_t kernelService(void) {
    static io_service_t service;
    if (service) return service;
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleARMBacklight"));
    if (!s) s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("BaldurBacklight"));
    CFTypeRef there = s ? IORegistryEntryCreateCFProperty(s, CFSTR("BaldurPortrait"), kCFAllocatorDefault, 0) : NULL;
    if (there == kCFBooleanTrue) service = s;
    else if (s) IOObjectRelease(s);
    if (there) CFRelease(there);
    return service;
}

static bool tellKernel(const char *name, int value) {
    const io_service_t s = kernelService();
    return s && IORegistryEntrySetCFProperties(s, (__bridge CFDictionaryRef)@{@(name): @(value)}) == KERN_SUCCESS;
}

static int kernelNumber(const char *name) {
    const io_service_t s = kernelService();
    id value = s ? CFBridgingRelease(IORegistryEntryCreateCFProperty(s, (__bridge CFStringRef)@(name), kCFAllocatorDefault, 0)) : nil;
    return [value isKindOfClass:NSNumber.class] ? [value intValue] : -1;
}

static RotateSees look(CGDirectDisplayID d) {
    Boolean known = false;
    CFPreferencesAppSynchronize(CFSTR("org.baldur.menu"));      // Y700.app tells the kernel, but a few seconds late after a start
    const bool locked = CFPreferencesGetAppBooleanValue(CFSTR("TurnLocked"), CFSTR("org.baldur.menu"), &known) && known;
    return (RotateSees){kernelNumber("BaldurHeld"), kernelNumber("BaldurTurn"), degreesShown(d), kernelNumber("BaldurFollows") == 1 && !locked};
}

// ---- turning ----

// The size macOS draws at: the same turned round after a turn by 90 degrees. SkyLight sees to that by itself; made sure of here, because with
// another mode everything would be half or twice as large. The refresh rate too: with baldur-modes=1 there are several for each size.
typedef struct { size_t width, height, pixelsWide, pixelsHigh; double rate; } DrawnSize;
static DrawnSize sizeOf(CGDisplayModeRef m) {
    return m ? (DrawnSize){CGDisplayModeGetWidth(m), CGDisplayModeGetHeight(m), CGDisplayModeGetPixelWidth(m), CGDisplayModeGetPixelHeight(m), CGDisplayModeGetRefreshRate(m)} : (DrawnSize){0};
}
static DrawnSize sizeNow(CGDirectDisplayID d) {
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(d);
    const DrawnSize s = sizeOf(m);
    if (m) CGDisplayModeRelease(m);
    return s;
}
static bool sameSize(DrawnSize a, DrawnSize b) {
    return a.width == b.width && a.height == b.height && a.pixelsWide == b.pixelsWide && a.pixelsHigh == b.pixelsHigh;
}
static double rateApart(DrawnSize a, DrawnSize b) { return a.rate > b.rate ? a.rate - b.rate : b.rate - a.rate; }
static void keepSize(CGDirectDisplayID d, DrawnSize want) {
    const DrawnSize now = sizeNow(d);
    if (!want.width || (sameSize(now, want) && rateApart(now, want) < 1)) return;
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, (__bridge CFDictionaryRef)@{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES});
    CGDisplayModeRef best = NULL;
    for (CFIndex i = 0; modes && i < CFArrayGetCount(modes); ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (sameSize(sizeOf(m), want) && (!best || rateApart(sizeOf(m), want) < rateApart(sizeOf(best), want))) best = m;
    }
    CGDisplayConfigRef change = NULL;
    CGError error = best ? CGBeginDisplayConfiguration(&change) : kCGErrorNoneAvailable;
    if (!error) error = CGConfigureDisplayWithDisplayMode(change, d, best, NULL);
    if (!error) error = CGCompleteDisplayConfiguration(change, kCGConfigurePermanently);
    else if (change) CGCancelDisplayConfiguration(change);
    note("size %zux%zu (%zux%zu px, %.0f Hz) instead of %zux%zu (%zux%zu px, %.0f Hz): set, error %d", now.width, now.height, now.pixelsWide, now.pixelsHigh, now.rate,
         want.width, want.height, want.pixelsWide, want.pixelsHigh, want.rate, error);
    if (modes) CFRelease(modes);
}

static int gAsked = -1;     // an angle this tool has asked for and WindowServer has not shown yet
static int gKnown = -1;     // the last one seen: a change to another one is somebody else's

static int applyRotation(CGDirectDisplayID d, int degrees, char *why, size_t cap) {
    if (!gMp.ready) {
        snprintf(why, cap, "%s", gMp.why);
        return 0;
    }
    id display = mpDisplay(d);
    if (!display) {
        snprintf(why, cap, "MonitorPanel has no display %#x", d);
        return 0;
    }
    if (!mpCanRotate(display)) {
        snprintf(why, cap, "canChangeOrientation=NO for display %#x", d);
        return 0;
    }
    const int before = degreesShown(d);
    DrawnSize want = sizeNow(d);
    if ((before - degrees) % 180 != 0) want = (DrawnSize){want.height, want.width, want.pixelsHigh, want.pixelsWide, want.rate};
    // WindowServer draws every window anew for this and shows it half done: black meanwhile.
    CGDisplayFadeReservationToken fade = kCGDisplayFadeReservationInvalidToken;
    const bool dark = before >= 0 && before != degrees && CGAcquireDisplayFadeReservation(5, &fade) == kCGErrorSuccess;
    if (dark) CGDisplayFade(fade, 0.12f, kCGDisplayBlendNormal, kCGDisplayBlendSolidColor, 0, 0, 0, true);
    gAsked = degrees;
    ((void (*)(id, SEL, int))objc_msgSend)(display, gMp.set, degrees);
    // Poll readback briefly to confirm WindowServer committed the orientation.
    int shown = degreesShown(d);
    for (int i = 0; i < 40 && shown != degrees; ++i) {
        usleep(50000);
        shown = degreesShown(d);
    }
    gKnown = shown;
    if (shown == degrees) gAsked = -1;
    if (shown == degrees && before != degrees) keepSize(d, want);
    if (kernelService() && shown >= 0) tellKernel("BaldurDesktop", shown);
    if (dark) {
        CGDisplayFade(fade, 0.2f, kCGDisplayBlendSolidColor, kCGDisplayBlendNormal, 0, 0, 0, false);
        CGReleaseDisplayFadeReservation(fade);
    }
    if (shown == degrees) snprintf(why, cap, "applied=%d", degrees);
    else snprintf(why, cap, "requested=%d shown=%d", degrees, shown);
    return shown == degrees;
}

static int readPrefTargetDegrees(bool *hasPref) {
    CFStringRef domain = CFSTR(APP_DOMAIN);
    CFPreferencesAppSynchronize(domain);
    Boolean valid = false;
    CFIndex v = CFPreferencesGetAppIntegerValue(CFSTR("TargetDegrees"), domain, &valid);
    if (hasPref) *hasPref = (valid && validDegrees((int)v));
    if (valid && validDegrees((int)v)) return (int)v;
    return readBootDefaultDegrees();
}

static void savePrefTargetDegrees(int degrees) {
    CFStringRef domain = CFSTR(APP_DOMAIN);
    CFNumberRef num = CFNumberCreate(NULL, kCFNumberIntType, &degrees);
    if (num) {
        CFPreferencesSetAppValue(CFSTR("TargetDegrees"), num, domain);
        CFPreferencesAppSynchronize(domain);
        CFRelease(num);
    }
}

static bool gApplied = false;

// ---- as the tablet is held ----

static RotateMemory gMemory = {.held = -1};
static unsigned gMessages;      // from the kernel

static double seconds(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }
static bool automatic(void) { return kernelService() && portraitAllowed(); }

static void follow(const char *trigger) {
    static bool waiting;
    if (!automatic() || !onConsole()) return;
    CGDirectDisplayID d = panelDisplay();
    double again = 0;
    // The tablet may have been turned further while WindowServer was busy.
    for (int i = 0; i < 4; ++i) {
        const RotateSees s = look(d);
        const int angle = rotateWanted(&gMemory, s, seconds(), &again);
        if (angle < 0) break;
        char why[200] = {};
        const double start = seconds();
        const int ok = applyRotation(d, angle, why, sizeof(why));
        rotateDone(&gMemory, ok, seconds());
        const DrawnSize now = sizeNow(d);
        note("%s: edge %d is up, the kernel turns by %d: desktop %d->%d ok=%d (%s) in %.0f ms, %zux%zu points, %zux%zu px, %.0f Hz", trigger, s.held, s.turn,
             s.desktop, angle, ok, why, (seconds() - start) * 1000, now.width, now.height, now.pixelsWide, now.pixelsHigh, now.rate);
    }
    if (again <= 0 || waiting) return;
    waiting = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)((again + 0.1) * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        waiting = false;
        follow("again");
    });
}

static void kernelSpoke(void *unused, io_service_t service, natural_t message, void *argument) {
    (void)unused; (void)service; (void)message; (void)argument;
    if (!gMessages++) note("the kernel tells when the tablet is turned");
    follow("turned");
}

// Once the kernel's service is there: what macOS restored of the last session, and from then on its messages.
static bool meetKernel(void) {
    const io_service_t s = kernelService();
    if (!s) return false;
    CGDirectDisplayID d = panelDisplay();
    const int shown = degreesShown(d);
    // Locked upright, and the kernel starts with 90 every time: not on its head.
    if (shown % 180 == 90 && !look(d).follows) tellKernel("BaldurTurn", 360 - shown);
    static io_object_t interest;
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    if (port) {
        IONotificationPortSetDispatchQueue(port, dispatch_get_main_queue());
        const kern_return_t result = IOServiceAddInterestNotification(port, s, kIOGeneralInterest, kernelSpoke, NULL, &interest);
        if (result) note("no messages from the kernel: %#x", result);
    }
    if (shown >= 0) tellKernel("BaldurDesktop", gKnown = shown);                // answered by the first message
    note("kernel found: edge %d is up, it turns by %d, desktop %d, portrait %s", kernelNumber("BaldurHeld"), kernelNumber("BaldurTurn"), shown,
         portraitAllowed() ? "allowed" : "not allowed");
    return true;
}

static void syncOrientation(const char *trigger);

// Looks for the kernel's service, and after how the tablet is held as long as no message has ever come.
static bool gGaveUp;
static void lookAgain(void) {
    static bool met;
    static int tries;
    if (!met) met = meetKernel();
    if (met) follow("looked");
    if (gMessages) return;
    if (!met && ++tries > 45) {                                 // a minute and a half: started without baldur-portrait=1
        gGaveUp = true;
        if (portraitAllowed()) syncOrientation("no-kernel");
        return;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ lookAgain(); });
}

// The menu has allowed portrait or forbidden it.
static void permissionChanged(void) {
    if (!kernelService()) return;
    gMemory = (RotateMemory){.held = -1};
    note("portrait %s", portraitAllowed() ? "allowed" : "not allowed");
    if (portraitAllowed()) {
        follow("allowed");
        return;
    }
    const RotateSees s = look(panelDisplay());
    savePrefTargetDegrees(readBootDefaultDegrees());            // landscape again
    syncOrientation("forbidden");
    // The kernel puts it the right way up, but not while the direction is locked: then as it was, if that was landscape.
    const int up = (s.turn + s.desktop) % 360;
    if (!s.follows && s.turn >= 0 && s.desktop >= 0 && up % 180 == 90) tellKernel("BaldurTurn", up);
}

// An angle set in System Settings after our own first turn becomes the target for the next login.
static void displayChanged(CGDirectDisplayID d, CGDisplayChangeSummaryFlags flags, void *unused) {
    (void)unused;
    if ((flags & kCGDisplayBeginConfigurationFlag) || d != panelDisplay()) return;
    int shown = degreesShown(d);
    if (kernelService() && shown >= 0 && shown != kernelNumber("BaldurDesktop")) tellKernel("BaldurDesktop", shown);
    const int before = gKnown;
    gKnown = shown;
    if (automatic()) {
        if (shown < 0 || before < 0 || shown == before || shown == gAsked) return;
        rotateByHand(&gMemory, look(d));
        note("angle %d set elsewhere: kept until the tablet is turned", shown);
        return;
    }
    if (!gApplied) return;
    bool hasPref = false;
    if (shown < 0 || shown == readPrefTargetDegrees(&hasPref)) return;
    savePrefTargetDegrees(shown);
    note("angle %d set elsewhere: kept", shown);
}

static void syncOrientation(const char *trigger) {
    if (!onConsole()) return;
    CGDirectDisplayID d = panelDisplay();
    if (!d) {
        note("trigger=%s: no online display", trigger);
        return;
    }
    bool hasPref = false;
    int target = readPrefTargetDegrees(&hasPref);
    int cur = degreesShown(d);
    if (automatic()) {
        if (strcmp(trigger, "prefs-notify")) return;            // at a start the tablet itself says how
        rotateByHand(&gMemory, look(d));                        // chosen in the menu
    } else if (portraitAllowed() && !gGaveUp && !strncmp(trigger, "startup", 7)) {
        return;                                                 // the kernel's service is still to come: not to landscape and back
    }
    if (cur == target) {
        note("trigger=%s display=%#x already=%d (pref=%d)", trigger, d, cur, hasPref ? 1 : 0);
        gApplied = true;
        return;
    }
    char why[200] = {};
    int ok = applyRotation(d, target, why, sizeof(why));
    if (ok) gApplied = true;
    note("trigger=%s display=%#x %d->%d ok=%d (%s) bounds=%zux%zu",
         trigger, d, cur, target, ok, why, CGDisplayPixelsWide(d), CGDisplayPixelsHigh(d));
}

static void allowPortrait(bool on) {
    CFPreferencesSetAppValue(CFSTR(PORTRAIT_KEY), on ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(ROTATED_DOMAIN));
    CFPreferencesAppSynchronize(CFSTR(ROTATED_DOMAIN));
    notify_post(PORTRAIT_NOTIFY);
}

static int printState(const char *what) {
    CGDirectDisplayID d = panelDisplay();
    const RotateSees s = look(d);
    const DrawnSize now = sizeNow(d);
    const CGRect bounds = CGDisplayBounds(d);
    const bool right = s.held >= 0 && s.turn >= 0 && s.desktop >= 0 && (s.turn + s.desktop) % 360 == s.held;
    printf("%s: edge %d is up, kernel turns by %d and thinks macOS by %d, macOS turns by %d: %s; %s, portrait %s; %.0fx%.0f points, mode %zux%zu of %zux%zu px at %.0f Hz\n",
           what, s.held, s.turn, kernelNumber("BaldurDesktop"), s.desktop, right ? "right" : s.held < 0 ? "not known how it is held" : "NOT RIGHT", s.follows ? "follows" : "locked", portraitAllowed() ? "allowed" : "not allowed",
           bounds.size.width, bounds.size.height, now.width, now.height, now.pixelsWide, now.pixelsHigh, now.rate);
    fflush(stdout);
    return right && kernelNumber("BaldurDesktop") == s.desktop ? 0 : 1;
}

// Everything as it was, also when the test is stopped.
static volatile sig_atomic_t gStop;
static void stop(int unused) { (void)unused; gStop = 1; }

// What another process does to the display reaches this one through its run loop.
static void nap(double s) {
    const double until = seconds() + s;
    while (seconds() < until && !gStop)
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false) == kCFRunLoopRunFinished) usleep(50000);
}
static void noted(CGDirectDisplayID d, CGDisplayChangeSummaryFlags flags, void *unused) { (void)d; (void)flags; (void)unused; }

static bool waitFor(int edge, double most) {
    const double start = seconds();
    for (;;) {
        const RotateSees s = look(panelDisplay());
        if ((s.turn + s.desktop) % 360 == edge && (portraitAllowed() || s.desktop == 0) && kernelNumber("BaldurDesktop") == s.desktop) return true;
        if (seconds() - start > most || gStop) return false;
        nap(0.05);
    }
}

static int goRound(int each) {
    if (!kernelService()) {
        printf("no kernel support: baldur-portrait=1 is missing\n");
        return 1;
    }
    const bool before = portraitAllowed();
    const RotateSees then = look(panelDisplay());
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    CGDisplayRegisterReconfigurationCallback(noted, NULL);
    printState("before");
    allowPortrait(true);
    static const int kWay[] = {0, 90, 180, 270, 0, 180, 90};    // quarter turns, then half ones upright and back
    int bad = 0;
    for (unsigned i = 0; i < sizeof(kWay) / sizeof(*kWay) && !gStop; ++i) {
        tellKernel("BaldurHeldAs", kWay[i]);
        const double start = seconds();
        (void)waitFor(kWay[i], 8);
        char what[60];
        snprintf(what, sizeof(what), "%d after %.1f s", kWay[i], seconds() - start);
        nap(0.3);
        bad += printState(what);
        nap(each);
    }
    // Back the way it was, and only then the sensor again: lying flat the tablet does not say how it is held.
    const int stopped = gStop, up = (then.turn + then.desktop) % 360;
    gStop = 0;
    tellKernel("BaldurHeldAs", up);
    if (!before) allowPortrait(false);
    if (!waitFor(up, 8)) ++bad;
    tellKernel("BaldurHeldAs", 360);
    printState("afterwards");
    gStop = stopped;
    printf("%s, %d of the steps not right\n", gStop ? "stopped" : bad ? "FAILED" : "passed", bad);
    return bad != 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        gLog = os_log_create(APP_DOMAIN, "rotate");
        bool doProbe = false, doSet = false, doDirect = false, savePref = true, doState = false;
        int setDeg = -1, tour = -1;
        const char *portrait = NULL, *hold = NULL;

        for (int i = 1; i < argc; ++i) {
            if (!strcmp(argv[i], "--stderr")) {
                gStderr = true;
            } else if (!strcmp(argv[i], "--probe")) {
                doProbe = true;
            } else if (!strcmp(argv[i], "--direct")) {
                doDirect = true;
            } else if (!strcmp(argv[i], "--no-save")) {
                savePref = false;
            } else if (!strcmp(argv[i], "--set") && i + 1 < argc) {
                doSet = true;
                setDeg = (int)strtol(argv[++i], NULL, 10);
            } else if (!strcmp(argv[i], "--state")) {
                doState = true;
            } else if (!strcmp(argv[i], "--portrait") && i + 1 < argc && (!strcmp(argv[i + 1], "on") || !strcmp(argv[i + 1], "off"))) {
                portrait = argv[++i];
            } else if (!strcmp(argv[i], "--hold") && i + 1 < argc) {
                hold = argv[++i];
            } else if (!strcmp(argv[i], "--tour")) {
                tour = i + 1 < argc ? atoi(argv[++i]) : 5;
            } else {
                fprintf(stderr, "usage: baldur-rotated [--probe | --set <0|90|180|270> [--no-save] [--direct] | --portrait <on|off> | --state |\n"
                                "                       --hold <0|90|180|270|sensor> | --tour [seconds]] [--stderr]\n");
                return 2;
            }
        }

        if (portrait) {
            allowPortrait(!strcmp(portrait, "on"));
            printf("portrait %s%s\n", portrait, kernelService() ? "" : "; the kernel was started without baldur-portrait=1: no effect");
            return kernelService() ? 0 : 1;
        }
        if (hold) return !tellKernel("BaldurHeldAs", strcmp(hold, "sensor") ? atoi(hold) : 360);
        if (doState) return printState("state");
        if (tour >= 0) return goRound(tour > 60 ? 60 : tour);

        backendInit();

        if (doProbe) {
            CGDirectDisplayID d = panelDisplay();
            id mpd = mpDisplay(d);
            bool hasPref = false;
            int target = readPrefTargetDegrees(&hasPref);
            printf("backend_ready=%d why=\"%s\"\n", gMp.ready ? 1 : 0, gMp.why);
            printf("display=%#x builtin=%d vendor=%#x model=%#x px=%zux%zu shown=%d target=%d pref=%d can_rotate=%d\n",
                   d, d ? (CGDisplayIsBuiltin(d) ? 1 : 0) : 0,
                   d ? CGDisplayVendorNumber(d) : 0,
                   d ? CGDisplayModelNumber(d) : 0,
                   d ? CGDisplayPixelsWide(d) : 0,
                   d ? CGDisplayPixelsHigh(d) : 0,
                   degreesShown(d), target, hasPref ? 1 : 0,
                   mpCanRotate(mpd) ? 1 : 0);
            if (d) {
                CFDictionaryRef opts = (__bridge CFDictionaryRef)@{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @NO};
                CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, opts);
                if (modes) {
                    CFIndex cnt = CFArrayGetCount(modes);
                    printf("modes=%ld:", (long)cnt);
                    for (CFIndex i = 0; i < cnt; ++i) {
                        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
                        printf(" %zux%zu(%zux%zupx@%.0fHz)",
                               CGDisplayModeGetWidth(m), CGDisplayModeGetHeight(m),
                               CGDisplayModeGetPixelWidth(m), CGDisplayModeGetPixelHeight(m),
                               CGDisplayModeGetRefreshRate(m));
                    }
                    printf("\n");
                    CFRelease(modes);
                }
            }
            return gMp.ready ? 0 : 1;
        }

        if (doSet) {
            if (!validDegrees(setDeg)) {
                fprintf(stderr, "invalid degrees: %d (must be 0, 90, 180, or 270)\n", setDeg);
                return 2;
            }
            CGDirectDisplayID d = panelDisplay();
            char why[200] = {};
            int ok = 0;
            if (savePref && !doDirect) {
                // Single-writer handoff: persist TargetDegrees and notify the resident Aqua daemon
                // instead of racing a second concurrent -[MPDisplay setOrientation:] call.
                savePrefTargetDegrees(setDeg);
                notify_post(PREFS_NOTIFY);
                for (int w = 0; w < 25; ++w) {
                    usleep(80000);
                    d = panelDisplay();
                    if (degreesShown(d) == setDeg) {
                        ok = 1;
                        snprintf(why, sizeof(why), "applied by daemon");
                        break;
                    }
                }
                if (!ok) {
                    // Fallback only if resident daemon is absent/unresponsive after 2.0s.
                    ok = applyRotation(d, setDeg, why, sizeof(why));
                }
            } else {
                if (savePref) savePrefTargetDegrees(setDeg);
                ok = applyRotation(d, setDeg, why, sizeof(why));
            }
            printf("set=%d ok=%d shown=%d px=%zux%zu (%s)\n",
                   setDeg, ok, degreesShown(d),
                   d ? CGDisplayPixelsWide(d) : 0,
                   d ? CGDisplayPixelsHigh(d) : 0, why);
            return ok ? 0 : 1;
        }

        // Daemon mode: apply initial target (retrying briefly during early WindowServer startup),
        // then stay idle with zero polling until prefs notification or SIGHUP arrives, or the kernel says that the tablet was turned.
        bool gpu = hardwareGpu();
        note("starting backend_ready=%d (%s) gpu=%d", gMp.ready ? 1 : 0, gMp.why, gpu ? 1 : 0);
        if (!gpu) return 0;   // KeepAlive restarts only after a failure
        CGDisplayRegisterReconfigurationCallback(displayChanged, NULL);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(15 * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
            syncOrientation("startup");
            // Second pass in case display finished attaching slightly after LoginWindow/Aqua launch.
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2500 * NSEC_PER_MSEC)),
                           dispatch_get_main_queue(), ^{
                syncOrientation("startup-verify");
            });
        });

        lookAgain();

        int token = 0, permission = 0;
        notify_register_dispatch(PORTRAIT_NOTIFY, &permission, dispatch_get_main_queue(), ^(int t) {
            (void)t;
            permissionChanged();
        });
        notify_register_dispatch(PREFS_NOTIFY, &token, dispatch_get_main_queue(), ^(int t) {
            (void)t;
            syncOrientation("prefs-notify");
        });

        signal(SIGHUP, SIG_IGN);
        dispatch_source_t hup = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGHUP, 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(hup, ^{
            syncOrientation("sighup");
        });
        dispatch_resume(hup);

        CFRunLoopRun();   // also serves the main queue; the reconfiguration callback needs a run loop
    }
    return 0;
}
