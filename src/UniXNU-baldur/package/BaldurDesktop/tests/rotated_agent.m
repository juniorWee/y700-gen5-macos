// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of rotate/baldur-rotated.m itself with a WindowServer, a kernel and preferences made up for it: nothing of the Mac it runs on is
// changed. About half a minute.
//   xcrun clang -Wall -Wextra -fobjc-arc -fblocks -fsanitize=address,undefined -I.. rotated_agent.m -framework Foundation -framework CoreGraphics \
//       -framework IOKit -o /tmp/agent && /tmp/agent
#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <notify.h>
#include <objc/message.h>
#include <objc/runtime.h>
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } ++checks; } while (0)
static int checks;

// ---- preferences ----
static NSMutableDictionary *prefs;
static NSString *slot(CFStringRef domain, CFStringRef key) { return [NSString stringWithFormat:@"%@/%@", domain, key]; }
static Boolean fakeSync(CFStringRef domain) { (void)domain; return true; }
static void fakeSet(CFStringRef key, CFPropertyListRef value, CFStringRef domain) { prefs[slot(domain, key)] = (__bridge id)value; }
static CFIndex fakeInteger(CFStringRef key, CFStringRef domain, Boolean *known) { NSNumber *n = prefs[slot(domain, key)]; if (known) *known = n != nil; return n.integerValue; }
static Boolean fakeBoolean(CFStringRef key, CFStringRef domain, Boolean *known) { NSNumber *n = prefs[slot(domain, key)]; if (known) *known = n != nil; return n.boolValue; }
static uint32_t fakePost(const char *name);

// ---- the kernel: PanelHold.cpp and PanelTurn.cpp ----
static bool there, mute, follows = true;
static int held = -1, turn = 90, told, flips, sensed = -2;       // sensed: put aside during a test; -2: there is none
static IOServiceInterestCallback listener;
static void speak(void) { if (listener && !mute) dispatch_async(dispatch_get_main_queue(), ^{ listener(NULL, 7, kIOMessageServicePropertyChange, NULL); }); }
static void settle(void) { const int t = (held - told + 360) % 360; if (held >= 0 && follows && t % 180 == 90 && t != turn) turn = t, ++flips; }
static io_service_t fakeService(mach_port_t port, CFDictionaryRef match) { (void)port; if (match) CFRelease(match); return 7; }
static kern_return_t fakeRelease(io_object_t o) { (void)o; return 0; }
static CFTypeRef fakeRead(io_registry_entry_t s, CFStringRef key, CFAllocatorRef a, IOOptionBits o) {
    (void)s; (void)a; (void)o;
    NSDictionary *all = !there ? @{} : @{@"BaldurPortrait": @YES, @"BaldurFollows": @(follows), @"BaldurTurn": @(turn), @"BaldurDesktop": @(told), @"BaldurHeld": held < 0 ? NSNull.null : @(held)};
    id value = all[(__bridge NSString *)key];
    return value && value != NSNull.null ? CFBridgingRetain(value) : NULL;
}
static kern_return_t fakeTell(io_registry_entry_t s, CFTypeRef wishes) {
    (void)s;
    NSDictionary *d = (__bridge NSDictionary *)wishes;
    CHECK(there && d.count == 1);
    if (d[@"BaldurHeldAs"]) { const int as = [d[@"BaldurHeldAs"] intValue]; if (sensed == -2) sensed = held; held = as < 360 ? as : sensed; if (as == 360) sensed = -2; settle(); }
    if (d[@"BaldurDesktop"]) { const int was = told; told = [d[@"BaldurDesktop"] intValue]; if (told != was) settle(); }
    if (d[@"BaldurTurn"]) turn = [d[@"BaldurTurn"] intValue];
    speak();
    return 0;
}
static kern_return_t fakeListen(IONotificationPortRef p, io_service_t s, const io_name_t type, IOServiceInterestCallback c, void *r, io_object_t *n) { (void)p; (void)s; (void)type; (void)r; *n = 9; listener = c; return 0; }

// ---- WindowServer ----
static int shown, fades, turns, refuse;
static CGDisplayReconfigurationCallBack watcher;
static CGError fakeList(uint32_t most, CGDirectDisplayID *ids, uint32_t *n) { (void)most; ids[0] = 5; ids[1] = 1; *n = 2; return 0; }      // a monitor first
static boolean_t fakeBuiltin(CGDirectDisplayID d) { return d == 1; }
static double fakeRotation(CGDirectDisplayID d) { return d == 1 ? shown : 0; }
static size_t fakeWide(CGDirectDisplayID d) { CHECK(d == 1); return shown % 180 ? 952 : 1520; }
static size_t fakeHigh(CGDirectDisplayID d) { CHECK(d == 1); return shown % 180 ? 1520 : 952; }
static CGError fakeReserve(CGDisplayReservationInterval s, CGDisplayFadeReservationToken *t) { (void)s; *t = 3; ++fades; return 0; }
static CGError fakeFade(CGDisplayFadeReservationToken t, CGDisplayFadeInterval s, CGDisplayBlendFraction a, CGDisplayBlendFraction b, float r, float g, float bl, boolean_t w) { (void)t; (void)s; (void)a; (void)b; (void)r; (void)g; (void)bl; (void)w; return 0; }
static CGError fakeUnreserve(CGDisplayFadeReservationToken t) { (void)t; --fades; return 0; }
static CGError fakeWatch(CGDisplayReconfigurationCallBack c, void *u) { (void)u; if (!watcher) watcher = c; return 0; }     // not the tour's
static void show(int angle) { shown = angle; dispatch_async(dispatch_get_main_queue(), ^{ if (watcher) watcher(1, kCGDisplaySetModeFlag, NULL); }); }
@interface FakeDisplay : NSObject @end
@implementation FakeDisplay
- (BOOL)canChangeOrientation { return YES; }
- (int)orientation { return shown; }
- (void)setOrientation:(int)angle { ++turns; if (refuse) --refuse; else show(angle); }
@end
@interface FakeManager : NSObject @end
@implementation FakeManager
+ (id)sharedMgr { static FakeManager *m; if (!m) m = [self new]; return m; }
- (id)displayWithID:(int)d { static FakeDisplay *f; if (!f) f = [FakeDisplay new]; CHECK(d == 1); return f; }
@end

#define CFPreferencesAppSynchronize fakeSync
#define CFPreferencesSetAppValue fakeSet
#define CFPreferencesGetAppIntegerValue fakeInteger
#define CFPreferencesGetAppBooleanValue fakeBoolean
#define notify_post fakePost
#define IOServiceGetMatchingService fakeService
#define IOObjectRelease fakeRelease
#define IORegistryEntryCreateCFProperty fakeRead
#define IORegistryEntrySetCFProperties fakeTell
#define IOServiceAddInterestNotification fakeListen
#define CGGetOnlineDisplayList fakeList
#define CGDisplayIsBuiltin fakeBuiltin
#define CGDisplayRotation fakeRotation
#define CGDisplayPixelsWide fakeWide
#define CGDisplayPixelsHigh fakeHigh
#define CGDisplayCopyDisplayMode(d) ((void)(d), (CGDisplayModeRef)NULL)
#define CGAcquireDisplayFadeReservation fakeReserve
#define CGDisplayFade fakeFade
#define CGReleaseDisplayFadeReservation fakeUnreserve
#define CGSessionCopyCurrentDictionary() ((CFDictionaryRef)NULL)
#define CGDisplayRegisterReconfigurationCallback fakeWatch
#define main rotatedMain
#include "rotate/baldur-rotated.m"
#undef main

static uint32_t fakePost(const char *name) {
    const bool permission = !strcmp(name, PORTRAIT_NOTIFY);
    dispatch_async(dispatch_get_main_queue(), ^{ if (permission) permissionChanged(); else syncOrientation("prefs-notify"); });
    return 0;
}
static void run(double s) { CFRunLoopRunInMode(kCFRunLoopDefaultMode, s, false); }
static void hold(int edge) { held = edge; settle(); speak(); }
static bool right(void) { return (turn + shown) % 360 == held && told == shown; }

int main(void) {
    @autoreleasepool {
        prefs = [NSMutableDictionary new];
        gStderr = getenv("SHOW") != NULL;
        gMp.ready = true;
        gMp.mgr = FakeManager.class, gMp.display = FakeDisplay.class;
        gMp.shared = @selector(sharedMgr), gMp.withID = @selector(displayWithID:), gMp.can = @selector(canChangeOrientation), gMp.get = @selector(orientation), gMp.set = @selector(setOrientation:);
        fakeWatch(displayChanged, NULL);

        // A start without the kernel's part: as before.
        lookAgain();
        syncOrientation("startup");
        run(0.1);
        CHECK(!turns && shown == 0 && gApplied);
        // Portrait not allowed: only the kernel turns. The last session had left the desktop upright: the kernel hears of it, then landscape comes.
        gApplied = false;
        shown = 270;
        held = 90;
        there = true;
        run(2.2);
        CHECK(told == 270 && listener && gMessages);
        syncOrientation("startup");
        run(0.1);
        CHECK(shown == 0 && told == 0 && turns == 1);
        hold(270), run(0.1);
        CHECK(turn == 270 && turns == 1 && flips == 1);
        hold(0), run(0.1);
        CHECK(shown == 0 && turns == 1);
        // Allowed: follows at once, and every way from then on by one turn of one side.
        allowPortrait(true), run(0.6);
        CHECK(shown == 90 && right() && turns == 2);
        srandom(5);
        for (int n = 0; n < 60; ++n) {
            const int before = held, sum = turns + flips;
            hold((int)(random() % 4) * 90);
            run(0.05);
            CHECK(right() && turns + flips - sum == (before != held) && !fades);
        }
        hold(0), run(0.1);
        // Turned on while WindowServer is busy: the last way counts.
        hold(90), hold(0), hold(270), run(0.1);
        CHECK(right());
        // By hand in System Settings, then in the menu: stays until another edge is up.
        hold(90), run(0.1);
        int sum = turns;
        show(shown == 0 ? 90 : 270), run(0.2);
        CHECK(!right() && told == shown && turns == sum);
        speak(), run(0.1);
        CHECK(!right() && turns == sum);
        hold(0), run(0.1);
        hold(90), run(0.1);
        CHECK(right());
        savePrefTargetDegrees(270), fakePost(PREFS_NOTIFY), run(0.2);
        CHECK(shown == 270 && told == 270);
        speak(), run(0.1);
        CHECK(shown == 270);
        hold(180), run(0.1);
        hold(270), run(0.1);
        CHECK(right() && shown % 180 == 0);
        // Another change of the display (a monitor was plugged in) is no choice of an angle.
        watcher(1, kCGDisplayDesktopShapeChangedFlag, NULL), run(0.1);
        hold(0), run(0.1);
        CHECK(right());
        // Locked, by the kernel's word or by the menu's preference: nothing. Unlocked: at once.
        follows = false;
        sum = turns + flips;
        hold(90), run(0.1);
        CHECK(turns + flips == sum);
        follows = true, settle(), speak(), run(0.1);
        CHECK(right());
        prefs[@"org.baldur.menu/TurnLocked"] = @YES;
        sum = turns;
        hold(180), run(0.1);
        CHECK(turns == sum);
        prefs[@"org.baldur.menu/TurnLocked"] = @NO;
        speak(), run(0.1);
        CHECK(right());
        // WindowServer does not do it: again after two seconds, not all the time.
        refuse = 1;
        sum = turns;
        hold(90), run(0.3);
        CHECK(!right() && turns == sum + 1 && !fades);
        speak(), speak(), watcher(1, kCGDisplayDesktopShapeChangedFlag, NULL), run(0.5);       // and a monitor comes meanwhile
        CHECK(turns == sum + 1);
        run(2);
        CHECK(right() && turns == sum + 2);
        // Forbidden again: landscape, and it stays.
        hold(0), run(0.2);
        CHECK(shown % 180 == 90);
        allowPortrait(false), run(0.3);
        CHECK(shown == 0 && told == 0 && [prefs[@"org.baldur.rotated/TargetDegrees"] intValue] == 0);
        hold(180), hold(0), run(0.1);
        CHECK(shown == 0);
        // Forbidden while locked: the landscape it was, not on its head.
        allowPortrait(true), run(0.3);
        hold(90), run(0.2), hold(180), run(0.2), hold(0), run(0.2), hold(90), run(0.2);
        for (int i = 0; i < 2 && shown == 0; ++i) hold(0), run(0.2), hold(180), run(0.2), hold(90), run(0.2);
        CHECK(shown == 180 && turn == 270);
        follows = false, speak(), run(0.1);
        allowPortrait(false), run(0.3);
        CHECK(shown == 0 && told == 0 && turn == 90);
        follows = true;
        // The tour, with the tablet lying flat since the start and portrait forbidden: everything as before.
        held = -1;
        __block int result = -1;
        dispatch_async(dispatch_get_global_queue(0, 0), ^{ const int r = goRound(0); dispatch_async(dispatch_get_main_queue(), ^{ result = r; }); });
        for (int i = 0; i < 400 && result < 0; ++i) run(0.1);
        CHECK(result == 0 && shown == 0 && told == 0 && turn == 90 && held == -1 && !portraitAllowed());
        held = 270, turn = 270;                                         // and with it allowed, held the other way round
        allowPortrait(true), run(0.3);
        result = -1;
        dispatch_async(dispatch_get_global_queue(0, 0), ^{ const int r = goRound(0); dispatch_async(dispatch_get_main_queue(), ^{ result = r; }); });
        for (int i = 0; i < 400 && result < 0; ++i) run(0.1);
        CHECK(result == 0 && right() && held == 270 && portraitAllowed());
        printf("all passed: %d checks\n", checks);
    }
    return 0;
}
