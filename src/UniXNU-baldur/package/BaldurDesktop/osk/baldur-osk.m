// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-osk (tb321fu-osk of y700-gen3-macos, adapted): the LaunchAgent of the on-screen keyboard. It is either our own (BaldurKeys.h, the
// default: part of this process, so it is there at once) or macOS's Accessibility Keyboard, a program that starts anew each time.
// Runs in the Aqua session via /Library/LaunchAgents/org.baldur.osk.plist, only when the Adreno draws the desktop. The keyboard follows the
// finger: a tap into a text field shows it, a tap out of one hides it (BaldurOskFocus.h). Where macOS does not let this tool see the focused
// element, the keyboard comes once, some time after login. On the lock screen any tap shows it (BaldurLock.h). It stays away while a hardware
// keyboard is attached. The Y700 menu shows or hides it at any time (Darwin notification org.baldur.osk.toggle), can switch the automatic part
// off and chooses between the two keyboards.
// Requires entitlements: com.apple.private.accessibility.visuals, and com.apple.private.tcc.allow for Accessibility, ListenEvent (the touch
// screen's reports) and PostEvent (what is typed); com.apple.private.hid.client.event-dispatch, to type on the lock screen.
//
// CLI:
//   baldur-osk --probe | --once | --show | --hide | --toggle | --auto on|off | --keyboard own|apple | --lift on|off | --float on|off | --where KEY [--stderr]
//   --float: floating or docked, what the key on the keyboard chooses; a test docks the keyboard, since only the docked one lifts the picture.
//   --nine, --chinese: the nine keys and the language, what the keys on the keyboard choose; a test wants the 26 keys in English (--where knows those).
//   --lift: how what is typed into stays visible: the whole picture goes up (BaldurLift.h), or its window (BaldurRoom.h). Also a key on the keyboard.
//   --where: for a test, where a key of the docked keyboard is, in the display's pixels: a letter, space, return, delete, lift, hide
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <notify.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#import "BaldurKeys.h"
#import "BaldurLock.h"
#include "BaldurLift.h"
#include "BaldurOskFocus.h"
#include "BaldurOskPolicy.h"
#include "BaldurRoom.h"
#include "HardwareGpu.h"

#define APP_ID "org.baldur.osk"
#define PREFS_NOTIFY APP_ID ".prefs"
#define TOGGLE_NOTIFY APP_ID ".toggle"
#define SHOW_NOTIFY APP_ID ".show"
#define HIDE_NOTIFY APP_ID ".hide"
#define ROOM_NOTIFY APP_ID ".room-test"
#define LOCK_NOTIFY APP_ID ".lock-test"
#define KEYS_NOTIFY APP_ID ".keys-test"
#define UA_DOMAIN CFSTR("com.apple.universalaccess")
#define UA_CHANGED CFSTR("UniversalAccessDomainAssistiveControlSettingsDidChangeNotification")

typedef Boolean (*UABoolGetFn)(void);
typedef void (*UAVirtualKeyboardSetFn)(Boolean enabled,
                                       Boolean dwell,
                                       Boolean startStopAssistiveControl,
                                       Boolean startStopDwell);

typedef struct {
    bool ready;
    const char *library;
    UABoolGetFn isEnabled;
    UAVirtualKeyboardSetFn setEnabled;
    UABoolGetFn switchControlEnabled;
    UABoolGetFn outsideLoginWindow;
    char error[160];
} UaBackend;

typedef struct {
    uint64_t regId;
    uint32_t primaryUsagePage;
    uint32_t primaryUsage;
    char transport[64];
    char product[128];
} ExternalKeyboard;

static os_log_t gLog;
static bool gStderr = false;
static bool gRunning = false;
static bool gFollow = false;        // the keyboard follows the finger
static bool gOurs = false;          // it is on the screen because a tap led into a text field
static bool gApple = false;         // the user prefers the Accessibility Keyboard
static UaBackend gUa;
static BaldurOskPolicy gPolicy;
static IONotificationPortRef gPort = NULL;
static io_iterator_t gHidMatchIter = 0;
static io_iterator_t gHidTermIter = 0;
enum { kMaxExternalKeyboards = 32 };
static ExternalKeyboard gExternals[kMaxExternalKeyboards];
static unsigned gExternalCount = 0;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (gLog) os_log(gLog, "%{public}s", line);
    if (gStderr) fprintf(stderr, "baldur-osk: %s\n", line);
}

static bool loadUaBackend(void) {
    static const char *const kLibs[] = {
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/Frameworks/UniversalAccessCore.framework/UniversalAccessCore",
        "/System/Library/PrivateFrameworks/UniversalAccess.framework/UniversalAccess",
        "/usr/lib/libUniversalAccess.dylib",
    };
    memset(&gUa, 0, sizeof(gUa));
    for (size_t i = 0; i < sizeof(kLibs) / sizeof(kLibs[0]); ++i) {
        void *handle = dlopen(kLibs[i], RTLD_LAZY | RTLD_LOCAL);
        if (!handle) continue;
        UABoolGetFn isEn = (UABoolGetFn)dlsym(handle, "UAVirtualKeyboardIsEnabled");
        UAVirtualKeyboardSetFn setEn = (UAVirtualKeyboardSetFn)dlsym(handle, "UAVirtualKeyboardSetEnabled");
        if (!isEn || !setEn) continue;
        gUa.ready = true;
        gUa.library = kLibs[i];
        gUa.isEnabled = isEn;
        gUa.setEnabled = setEn;
        gUa.switchControlEnabled = (UABoolGetFn)dlsym(handle, "UASwitchControlIsEnabled");
        gUa.outsideLoginWindow = (UABoolGetFn)dlsym(handle, "UAIsRunningOutsideLoginWindowSession");
        return true;
    }
    snprintf(gUa.error, sizeof(gUa.error), "UniversalAccessCore symbols unavailable");
    return false;
}

static bool readPref(CFStringRef key, bool otherwise) {
    CFStringRef domain = CFSTR(APP_ID);
    CFPreferencesAppSynchronize(domain);
    Boolean valid = false;
    Boolean v = CFPreferencesGetAppBooleanValue(key, domain, &valid);
    return valid ? (v != false) : otherwise;
}
static bool readAutoShowPref(void) { return readPref(CFSTR("AutoShow"), true); }
static bool readApplePref(void) { return gUa.ready && readPref(CFSTR("AppleKeyboard"), false); }

static bool keyboardShown(void) { return gApple ? gUa.isEnabled() != false : baldurKeysShown(); }      // any thread
static dispatch_queue_t gLook;              // questions to other programs' windows may take a while
static void setKeyboard(bool show, const CGPoint *tapped) {     // main thread
    if (gApple) gUa.setEnabled(show, false, true, true);
    else if (show) baldurKeysShow(tapped ? *tapped : CGPointZero, tapped != NULL);
    else baldurKeysHide();
    if (!show && gLook) dispatch_async(gLook, ^{ @autoreleasepool { baldurRoomBack(note); } });
}

// macOS keeps the Accessibility Keyboard's switch, and earlier versions of this program left it on: without this both would be on the screen,
// and its own close button has been seen to do nothing here. So its program is ended too if it is still there two seconds later.
static void appleAtLock(bool locked);
static void putAppleAway(const char *when) {
    if (gApple || !gUa.ready) return;
    const bool on = gUa.isEnabled() != false;
    if (on) {
        gUa.setEnabled(false, false, true, true);
        CFPreferencesAppSynchronize(UA_DOMAIN);
        note("Accessibility Keyboard was on (%s) -> off, on now: %d", when, gUa.isEnabled() ? 1 : 0);
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        if (gApple || gUa.isEnabled() || (gUa.switchControlEnabled && gUa.switchControlEnabled())) return;
        for (NSRunningApplication *app in NSWorkspace.sharedWorkspace.runningApplications) {
            if (![app.bundleURL.lastPathComponent isEqualToString:@"Assistive Control.app"]) continue;
            note("Accessibility Keyboard switched off but still running (%s): ended %d", when, [app forceTerminate]);
        }
    });
}

static bool readBoolProp(io_service_t service, CFStringRef key, bool *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) {
            *out = CFBooleanGetValue((CFBooleanRef)v) != false;
            ok = true;
        } else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongType, &n)) {
                *out = (n != 0);
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static bool readU32Prop(io_service_t service, CFStringRef key, uint32_t *out) {
    if (!service) return false;
    CFTypeRef v = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    bool ok = false;
    if (v) {
        if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            long long n = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &n) && n >= 0) {
                *out = (uint32_t)n;
                ok = true;
            }
        }
        CFRelease(v);
    }
    return ok;
}

static void readStrProp(io_service_t service, CFStringRef key, bool searchParents, char *out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!service) return;
    CFTypeRef v = searchParents
        ? IORegistryEntrySearchCFProperty(service, kIOServicePlane, key, kCFAllocatorDefault,
                                          kIORegistryIterateRecursively | kIORegistryIterateParents)
        : IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (v) {
        if (CFGetTypeID(v) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8);
        }
        CFRelease(v);
    }
}

static bool inspectExternalKeyboard(io_service_t service, ExternalKeyboard *info) {
    memset(info, 0, sizeof(*info));
    IORegistryEntryGetRegistryEntryID(service, &info->regId);
    readU32Prop(service, CFSTR(kIOHIDPrimaryUsagePageKey), &info->primaryUsagePage);
    readU32Prop(service, CFSTR(kIOHIDPrimaryUsageKey), &info->primaryUsage);
    readStrProp(service, CFSTR(kIOHIDTransportKey), true, info->transport, sizeof(info->transport));
    readStrProp(service, CFSTR(kIOHIDProductKey), false, info->product, sizeof(info->product));
    bool builtIn = false;
    readBoolProp(service, CFSTR(kIOHIDBuiltInKey), &builtIn);
    return tb_osk_is_external_keyboard(builtIn, info->transport, info->product,
                                       info->primaryUsagePage, info->primaryUsage);
}

static bool addExternal(const ExternalKeyboard *info) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == info->regId) return false;
    }
    if (gExternalCount >= kMaxExternalKeyboards) return false;
    gExternals[gExternalCount++] = *info;
    return true;
}

static bool removeExternal(uint64_t regId) {
    for (unsigned i = 0; i < gExternalCount; ++i) {
        if (gExternals[i].regId == regId) {
            gExternals[i] = gExternals[--gExternalCount];
            return true;
        }
    }
    return false;
}

static void reconcile(const char *trigger) {
    CFPreferencesAppSynchronize(UA_DOMAIN);
    const bool enabled = keyboardShown();
    const bool switchCtrl = gUa.switchControlEnabled ? (gUa.switchControlEnabled() != false) : false;
    const bool autoShow = readAutoShowPref();
    const BaldurOskDecision d = tb_osk_evaluate(&gPolicy, gExternalCount, enabled, switchCtrl, autoShow);

    if (d.action == TB_OSK_SHOW) {
        if (gFollow) return;
        setKeyboard(true, NULL);
        note("trigger=%s ext=%u -> SHOW (%s) enabled=%d->%d",
             trigger, gExternalCount, d.reason, enabled ? 1 : 0, keyboardShown() ? 1 : 0);
    } else if (d.action == TB_OSK_HIDE) {
        setKeyboard(false, NULL);
        note("trigger=%s ext=%u -> HIDE (%s) enabled=%d->%d",
             trigger, gExternalCount, d.reason, enabled ? 1 : 0, keyboardShown() ? 1 : 0);
    } else if (!strcmp(trigger, "startup")) {
        note("trigger=%s ext=%u -> NONE (%s) enabled=%d auto=%d",
             trigger, gExternalCount, d.reason, enabled ? 1 : 0, autoShow ? 1 : 0);
    }
}

static void hidMatched(void *ctx, io_iterator_t iter) {
    (void)ctx;
    bool changed = false;
    io_service_t svc = 0;
    while ((svc = IOIteratorNext(iter)) != 0) {
        ExternalKeyboard info;
        if (inspectExternalKeyboard(svc, &info) && addExternal(&info)) {
            note("external keyboard attached: id=%#llx transport=%s product=%s",
                 (unsigned long long)info.regId, info.transport, info.product);
            changed = true;
        }
        IOObjectRelease(svc);
    }
    if (changed && gRunning) reconcile("hid-attached");
}

static void hidTerminated(void *ctx, io_iterator_t iter) {
    (void)ctx;
    bool changed = false;
    io_service_t svc = 0;
    while ((svc = IOIteratorNext(iter)) != 0) {
        uint64_t regId = 0;
        IORegistryEntryGetRegistryEntryID(svc, &regId);
        if (removeExternal(regId)) {
            note("external keyboard removed: id=%#llx", (unsigned long long)regId);
            changed = true;
        }
        IOObjectRelease(svc);
    }
    if (changed && gRunning) reconcile("hid-removed");
}

static void armHidWatches(void) {
    gPort = IONotificationPortCreate(kIOMainPortDefault);
    if (!gPort) return;
    IONotificationPortSetDispatchQueue(gPort, dispatch_get_main_queue());

    // Arm termination BEFORE first-match so early removals aren't missed.
    CFMutableDictionaryRef tm = IOServiceMatching("IOHIDDevice");
    if (tm && IOServiceAddMatchingNotification(gPort, kIOTerminatedNotification, tm, hidTerminated, NULL, &gHidTermIter) == KERN_SUCCESS) {
        io_service_t svc = 0;
        while ((svc = IOIteratorNext(gHidTermIter)) != 0) IOObjectRelease(svc);
    }
    CFMutableDictionaryRef fm = IOServiceMatching("IOHIDDevice");
    if (fm && IOServiceAddMatchingNotification(gPort, kIOFirstMatchNotification, fm, hidMatched, NULL, &gHidMatchIter) == KERN_SUCCESS) {
        hidMatched(NULL, gHidMatchIter);
    }
}

static void uaChangedCallback(CFNotificationCenterRef center, void *observer, CFNotificationName name,
                              const void *object, CFDictionaryRef userInfo) {
    (void)center; (void)observer; (void)name; (void)object;
    if (userInfo) {
        CFTypeRef pidVal = CFDictionaryGetValue(userInfo, CFSTR("pid"));
        if (pidVal && CFGetTypeID(pidVal) == CFNumberGetTypeID()) {
            long long pid = 0;
            if (CFNumberGetValue((CFNumberRef)pidVal, kCFNumberLongLongType, &pid) && pid == (long long)getpid()) {
                return; // Skip self-generated notification.
            }
        }
    }
    // Closing or opening the keyboard by hand is the user's decision: it stays that way until a keyboard comes or goes.
}

// ---------------------------------------------------------------- the keyboard follows the finger

static AXUIElementRef gSystem;
static OskTouch gTouch;
static bool gOnKeyboard;                    // this touch began on the keyboard
static unsigned gTap;                       // the newest one; looks for an older one are dropped
static CGPoint gFieldAt;                    // where the finger was in the field that is typed into, for one that does not say where it is; 0, 0: not known

static CGPoint desktopPoint(double u, double v) {
    const CGDirectDisplayID display = CGMainDisplayID();
    const CGRect all = CGDisplayBounds(display);
    double x, y;
    osk_to_desktop((int)(CGDisplayRotation(display) + 0.5), u, v, &x, &y);
    return CGPointMake(all.origin.x + x * all.size.width, all.origin.y + y * all.size.height);
}

// The program whose window is under p: of the ordinary windows and dialogs the frontmost one, not the Dock, the menu bar or the pointer.
static pid_t programAt(CGPoint p) {
    NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    for (NSDictionary *w in windows) {
        CGRect r;
        const int layer = [w[(id)kCGWindowLayer] intValue];
        if (layer < 0 || layer > 1000 || [w[(id)kCGWindowAlpha] doubleValue] < 0.05) continue;
        if (CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r) && CGRectContainsPoint(r, p))
            return [w[(id)kCGWindowOwnerPID] intValue];
    }
    return 0;
}

static bool keyboardAt(CGPoint p) {
    NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
    for (NSDictionary *w in windows) {
        CGRect r;
        if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r) || !CGRectContainsPoint(r, p)) continue;
        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:[w[(id)kCGWindowOwnerPID] intValue]];
        if ([app.bundleURL.lastPathComponent isEqualToString:@"Assistive Control.app"]) return true;
    }
    return false;
}

static id attribute(AXUIElementRef element, CFStringRef name) {
    CFTypeRef value = NULL;
    return AXUIElementCopyAttributeValue(element, name, &value) == kAXErrorSuccess ? CFBridgingRelease(value) : nil;
}

// The boxes for a code that was sent to another device (AuthKit's AKPinFieldView and the like): one view that takes the keys itself and shows
// each digit's box as a piece of static text.
static bool codeBox(AXUIElementRef element) {
    NSString *kind = attribute(element, kAXSubroleAttribute);
    return [kind isKindOfClass:NSString.class] && [kind isEqualToString:@"AXPasscodeBox"];
}
static bool takesText(AXUIElementRef element) {
    NSString *role = attribute(element, kAXRoleAttribute);
    if (![role isKindOfClass:NSString.class]) return false;
    if ([role isEqualToString:(id)kAXStaticTextRole] || [role isEqualToString:(id)kAXGroupRole]) return codeBox(element);
    if ([role isEqualToString:(id)kAXTextFieldRole] || [role isEqualToString:(id)kAXComboBoxRole]) {
        id enabled = attribute(element, kAXEnabledAttribute);
        return !enabled || [enabled boolValue];
    }
    if (![role isEqualToString:(id)kAXTextAreaRole]) return false;
    Boolean writable = false;
    if (AXUIElementIsAttributeSettable(element, kAXValueAttribute, &writable) == kAXErrorSuccess && writable) return true;
    pid_t pid = 0;      // a terminal's text cannot be set, but it takes typing
    AXUIElementGetPid(element, &pid);
    return [[NSRunningApplication runningApplicationWithProcessIdentifier:pid].bundleIdentifier isEqualToString:@"com.apple.Terminal"];
}

static AXError focusOf(pid_t pid, CFTypeRef *found) {
    if (pid <= 0) return kAXErrorInvalidUIElement;
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    if (!app) return kAXErrorFailure;
    AXUIElementSetMessagingTimeout(app, 0.6f);
    const AXError error = AXUIElementCopyAttributeValue(app, kAXFocusedUIElementAttribute, found);
    CFRelease(app);
    return error;
}

// Was the tap on this field, or next to it? A magnifying glass that opens into a search field is; a field that takes the focus by itself
// somewhere else in the window is not. An element that does not say where it is counts as touched.
static bool touched(AXUIElementRef element, CGPoint p) {
    CFTypeRef at = NULL, size = NULL;
    CGPoint o = CGPointZero;
    CGSize s = CGSizeZero;
    const bool known = AXUIElementCopyAttributeValue(element, kAXPositionAttribute, &at) == kAXErrorSuccess && CFGetTypeID(at) == AXValueGetTypeID() &&
        AXUIElementCopyAttributeValue(element, kAXSizeAttribute, &size) == kAXErrorSuccess && CFGetTypeID(size) == AXValueGetTypeID() &&
        AXValueGetValue(at, kAXValueTypeCGPoint, &o) && AXValueGetValue(size, kAXValueTypeCGSize, &s);
    if (at) CFRelease(at);
    if (size) CFRelease(size);
    // The focus is in one box of the row, the finger may have been on any of them.
    const double aside = codeBox(element) ? 12 * fmax(s.width, 20) : 16;
    return !known || CGRectContainsPoint(CGRectInset((CGRect){o, s}, -aside, -16), p);
}

// Some programs name only the scrolling area around the field as the one with the focus (the Apple Account pages in Settings, whose view belongs
// to another process). Then what is under the finger decides, and last the first such field inside that area.
static AXUIElementRef copyTextIn(AXUIElementRef element, int depth, int *left) {
    if (--*left < 0) return NULL;
    if (takesText(element)) return (AXUIElementRef)CFRetain(element);
    if (depth <= 0) return NULL;
    NSArray *children = attribute(element, kAXVisibleChildrenAttribute) ?: attribute(element, kAXChildrenAttribute);
    if (![children isKindOfClass:NSArray.class]) return NULL;
    for (id child in children) {
        AXUIElementRef found = copyTextIn((__bridge AXUIElementRef)child, depth - 1, left);
        if (found) return found;
    }
    return NULL;
}
static AXUIElementRef copyTextNear(AXUIElementRef focus, CGPoint p, const char **how) {
    AXUIElementRef under = NULL, found = NULL;
    if (AXUIElementCopyElementAtPosition(gSystem, (float)p.x, (float)p.y, &under) == kAXErrorSuccess && under) {
        if (takesText(under)) { *how = "under the finger"; return under; }
        // Its program may know better than the one that shows it.
        pid_t pid = 0, shown = 0;
        AXUIElementGetPid(under, &pid);
        AXUIElementGetPid(focus, &shown);
        CFTypeRef own = NULL;
        if (pid && pid != shown && focusOf(pid, &own) == kAXErrorSuccess && takesText((AXUIElementRef)own)) found = (AXUIElementRef)own, *how = "in the view's own program";
        else if (own) CFRelease(own);
        CFRelease(under);
        if (found) return found;
    }
    NSString *role = attribute(focus, kAXRoleAttribute);
    if (![@[(id)kAXScrollAreaRole, (id)kAXGroupRole] containsObject:role]) return NULL;
    int left = 60;
    found = copyTextIn(focus, 5, &left);
    if (found && ([attribute(found, kAXFocusedAttribute) boolValue] || touched(found, p))) *how = "inside the area";
    else if (found) { CFRelease(found); found = NULL; }         // it is only there: nobody is typing into it
    return found;
}

// The element with the focus. The system-wide question failed for every tap in the first test (-25204), so the program under the finger and
// the frontmost one are asked as well, and last which element is under the finger. errors: what each of the four said.
static AXError focused(CGPoint p, CFTypeRef *found, int errors[4], int *asked) {
    const pid_t under = programAt(p), front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    errors[0] = AXUIElementCopyAttributeValue(gSystem, kAXFocusedUIElementAttribute, found);
    if (errors[(*asked = 0)] == kAXErrorSuccess) return kAXErrorSuccess;
    errors[1] = focusOf(under, found);
    if (errors[(*asked = 1)] == kAXErrorSuccess) return kAXErrorSuccess;
    errors[2] = front == under ? errors[1] : focusOf(front, found);
    if (errors[(*asked = 2)] == kAXErrorSuccess) return kAXErrorSuccess;
    AXUIElementRef element = NULL;
    errors[3] = AXUIElementCopyElementAtPosition(gSystem, (float)p.x, (float)p.y, &element);
    if (errors[(*asked = 3)] == kAXErrorSuccess) {
        *found = element;
        return kAXErrorSuccess;
    }
    for (int i = 0; i < 4; ++i)
        if (errors[i] == kAXErrorNoValue) return kAXErrorNoValue;      // one did answer: nothing has the focus
    return errors[0];
}

// Main thread; the keyboard is on the screen. field: what is typed into; finger: CGPointZero without one.
static void makeRoom(AXUIElementRef field, CGPoint finger) {
    if (gApple || !gLook || !field || !baldurKeysShown() || !baldurKeysWide()) return;
    if (baldurKeysLifted()) {
        CFRetain(field);
        dispatch_async(gLook, ^{ @autoreleasepool {
            CGRect mark;
            if (baldurKeysShown() && baldurRoomMark(field, finger, &mark)) dispatch_async(dispatch_get_main_queue(), ^{ baldurKeysKeep(mark); });
            CFRelease(field);
        } });
        return;
    }
    double top = 0;
    const CGRect keyboard = baldurKeysFrame(&top);
    if (keyboard.origin.y < top + 40) return;       // it is at the top already
    CFRetain(field);
    dispatch_async(gLook, ^{ @autoreleasepool {
        if (baldurKeysShown())
            baldurRoomMake(field, finger, keyboard, top, note, ^{ dispatch_async(dispatch_get_main_queue(), ^{ baldurKeysToTop(); }); });
        CFRelease(field);
    } });
}
static void makeRoomForFocus(void) {        // the keyboard was opened by hand, or something about it has changed
    if (gApple || !gLook) return;
    const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    dispatch_async(gLook, ^{ @autoreleasepool {
        CFTypeRef found = NULL;
        if (focusOf(front, &found) != kAXErrorSuccess) return;
        if (!takesText((AXUIElementRef)found)) { CFRelease(found); return; }
        dispatch_async(dispatch_get_main_queue(), ^{ makeRoom((AXUIElementRef)found, baldurKeysLifted() ? gFieldAt : CGPointZero); CFRelease(found); });
    } });
}

static void look(unsigned tap, CGPoint p, bool first, bool last) {      // on gLook
    if (tap != __atomic_load_n(&gTap, __ATOMIC_RELAXED)) return;
    CFTypeRef found = NULL;
    int errors[4] = {1, 1, 1, 1}, asked = 0;
    // A password field switches secure input on for the whole system: that needs nobody's answer.
    const bool secret = IsSecureEventInputEnabled() != false;
    const AXError error = focused(p, &found, errors, &asked);
    if (!secret && error != kAXErrorSuccess && error != kAXErrorNoValue) {
        if (last) note("tap %u: focus unknown (%d %d %d %d)", tap, errors[0], errors[1], errors[2], errors[3]);
        return;         // no answer is not an answer
    }
    AXUIElementRef element = (AXUIElementRef)found;
    OskFocus f = {.last = last, .shown = keyboardShown(), .ours = gOurs};
    f.text = element ? takesText(element) : secret;
    const char *how = "it has the focus";
    if (element && !f.text) {
        AXUIElementRef near = copyTextNear(element, p, &how);
        if (near) {
            CFRelease(element);
            element = near;
            f.text = true;
        }
    }
    f.inside = f.text && (!element || touched(element, p));
    const OskAnswer answer = osk_focus(f);
    if (last || answer != OskKeep) {
        NSString *role = element ? attribute(element, kAXRoleAttribute) : nil;
        note("tap %u: %s (%s) way=%d (%d %d %d %d) secret=%d text=%d inside=%d shown=%d -> %s", tap,
             role.UTF8String ?: "no focus", how, asked, errors[0], errors[1], errors[2], errors[3], secret, f.text, f.inside, f.shown,
             answer == OskShow ? "SHOW" : answer == OskHide ? "HIDE" : "keep");
    }
    const bool other = answer == OskKeep && f.shown && f.text && f.inside && !first;     // another field, with the keyboard already there
    const bool code = f.text && f.inside && element && codeBox(element);
    if (answer == OskKeep && !other) {
        if (element) CFRelease(element);
        return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        if (tap == gTap) {              // else the user has gone on
            if (!other) {
                gOurs = answer == OskShow;
                setKeyboard(answer == OskShow, &p);
                if (code && !gApple) baldurKeysDigits();
            }
            gFieldAt = other && !baldurKeysLifted() ? CGPointZero : p;      // that window may have moved, and goes back
            if (answer != OskHide) makeRoom(element, p);
        }
        if (element) CFRelease(element);
    });
}

// How long reports take from the driver to here and are worked on here. Times only: never which key or where.
static void timed(uint64_t sent, uint64_t began) {
    static double way, wayMost, work, workMost;
    static unsigned n;
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    const double ms = 1e-6 * base.numer / base.denom, w = began > sent ? (double)(began - sent) * ms : 0, d = (double)(mach_absolute_time() - began) * ms;
    way += w, work += d;
    wayMost = fmax(wayMost, w), workMost = fmax(workMost, d);
    if (++n < 2000) return;
    note("%u touch reports: %.2f ms on the way (most %.1f), %.2f ms of work (most %.1f)", n, way / n, wayMost, work / n, workMost);
    way = wayMost = work = workMost = n = 0;
}

static void touchReport(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t id, uint8_t *report, CFIndex bytes, uint64_t sent) {
    (void)context; (void)sender; (void)type; (void)id;
    if (result != kIOReturnSuccess) return;
    const uint64_t began = mach_absolute_time();
    const OskTouchEvent event = osk_touch(&gTouch, report, bytes);
    if (event == OskTouchDown) {
        const CGPoint p = desktopPoint(gTouch.x, gTouch.y);
        gOnKeyboard = gApple ? gUa.isEnabled() && keyboardAt(p) : baldurKeysAt(p);
    }
    OskContact contact[OskSlots];
    if (osk_contacts(contact, report, bytes)) {
        CGPoint at[OskSlots] = {{0, 0}};
        for (int s = 0; s < OskSlots; ++s) if (contact[s].down) at[s] = desktopPoint(contact[s].x, contact[s].y);
        baldurKeysTouches(at, contact);
        timed(sent, began);
    }
    switch (event) {
        case OskTouchTap: {
            if (baldurLocked()) {       // the lock screen has macOS's own keyboard (appleAtLock); a tap asks for it again if it went away
                if (gApple || gOnKeyboard || gExternalCount || !gUa.ready || gUa.isEnabled()) break;
                appleAtLock(true);
                note("lock screen: tap -> Accessibility Keyboard");
                break;
            }
            if (!gFollow || gOnKeyboard || gExternalCount || !readAutoShowPref()) break;
            const unsigned tap = __atomic_add_fetch(&gTap, 1, __ATOMIC_RELAXED);
            const CGPoint p = desktopPoint(gTouch.x, gTouch.y);
            const int after[] = {40, 120, 400, 1200};   // ms: the program must have moved the focus first; most have after the first
            for (int i = 0; i < 4; ++i) {
                const bool last = i == 3;
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, after[i] * (int64_t)NSEC_PER_MSEC), gLook, ^{ @autoreleasepool { look(tap, p, i == 0, last); } });
            }
            break;
        }
        default: break;
    }
}

static void glassReport(const uint8_t *report, long bytes) {      // the same from the display driver: the fingers on a lifted keyboard, which macOS does not get
    OskContact contact[OskSlots];
    if (!osk_contacts(contact, report, bytes)) return;
    CGPoint at[OskSlots] = {{0, 0}};
    for (int s = 0; s < OskSlots; ++s) if (contact[s].down) at[s] = desktopPoint(contact[s].x, contact[s].y);
    baldurKeysGlass(at, contact);
}

static bool openTouchScreen(void) {     // for our own keys, and to know where a tap was
    static bool open;
    if (open) return true;
    static uint8_t buffer[256];
    IOHIDManagerRef manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    IOHIDManagerSetDeviceMatching(manager, (__bridge CFDictionaryRef)@{@kIOHIDVendorIDKey: @0x1af4, @kIOHIDProductIDKey: @0x5453});
    const IOReturn opened = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
    NSSet *devices = CFBridgingRelease(IOHIDManagerCopyDevices(manager));
    IOHIDDeviceRef screen = (__bridge IOHIDDeviceRef)devices.anyObject;
    note("touch screen: %lu found, open %#x", (unsigned long)devices.count, opened);
    if (opened != kIOReturnSuccess || !screen) {
        CFRelease(manager);
        return false;
    }
    CFRetain(screen);       // both for the life of the process
    IOHIDDeviceRegisterInputReportWithTimeStampCallback(screen, buffer, sizeof buffer, touchReport, NULL);
    IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    return open = true;
}
// Power and volume down pressed together: bit 3 in the report of the tablet's buttons (package/BaldurPlatform/BaldurButtons.cpp), for one report.
static void buttonReport(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t id, uint8_t *report, CFIndex bytes) {
    (void)context; (void)sender; (void)type; (void)id;
    if (result != kIOReturnSuccess || bytes < 1 || !(report[0] & 1u << 3)) return;
    note("power and volume down%s", baldurLocked() ? ": the screen is locked" : ": Shift-Command-3");
    baldurKeysPicture();
}
static void buttonsFound(void *context, IOReturn result, void *sender, IOHIDDeviceRef device) {
    (void)context; (void)result; (void)sender;
    static uint8_t buffer[64];
    CFRetain(device);           // there is one, for the life of the process
    IOHIDDeviceRegisterInputReportCallback(device, buffer, sizeof buffer, buttonReport, NULL);
    note("buttons: found");
}
static void openButtons(void) {
    IOHIDManagerRef manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);       // stays, for a device that comes later
    IOHIDManagerSetDeviceMatching(manager, (__bridge CFDictionaryRef)@{@kIOHIDVendorIDKey: @0x1af4, @kIOHIDProductIDKey: @0x5042});
    IOHIDManagerRegisterDeviceMatchingCallback(manager, buttonsFound, NULL);
    IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    const IOReturn opened = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
    if (opened != kIOReturnSuccess) note("buttons: open %#x", opened);
}
static bool follow(void) {
    const bool touch = openTouchScreen();
    if (!AXIsProcessTrusted()) {
        note("not trusted for Accessibility: the keyboard cannot follow the finger");
        return false;
    }
    if (!gSystem) {
        gSystem = AXUIElementCreateSystemWide();
        AXUIElementSetMessagingTimeout(gSystem, 0.6f);
        gLook = dispatch_queue_create(APP_ID ".look", DISPATCH_QUEUE_SERIAL);
    }
    return touch;
}

static void onNotify(const char *name, dispatch_block_t then) {
    int token = 0;
    notify_register_dispatch(name, &token, dispatch_get_main_queue(), ^(int t) { (void)t; then(); });
}
static void byHand(bool show) {         // it stays that way until the user or a hardware keyboard changes it
    __atomic_add_fetch(&gTap, 1, __ATOMIC_RELAXED);
    gOurs = false;
    gFieldAt = CGPointZero;
    setKeyboard(show, NULL);
    if (show) makeRoomForFocus();
    note("by hand -> %s", show ? "SHOW" : "HIDE");
}

// The lock screen takes keys only from keyboards it trusts: ours (the user-space device and the kernel's) typed nothing into the password field in
// rounds 59 to 64, a USB keyboard does. macOS's own Accessibility Keyboard types there, so the lock screen gets that one (as the Gen 4 port does),
// and ours comes back with the desktop.
static void appleAtLock(bool locked) {
    if (gApple || !gUa.ready) return;
    if (!locked) { putAppleAway("unlock"); return; }
    gUa.setEnabled(true, false, true, true);
    CFPreferencesAppSynchronize(UA_DOMAIN);
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:@"/bin/launchctl"];
    task.arguments = @[@"kickstart", [NSString stringWithFormat:@"gui/%u/com.apple.AssistiveControl", getuid()]];
    NSError *error = nil;
    const bool started = [task launchAndReturnError:&error];
    note("lock screen: Accessibility Keyboard asked for (on now %d, start %d)", gUa.isEnabled() ? 1 : 0, started ? 1 : 0);
}

static void later(double seconds, dispatch_block_t then) { dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC)), dispatch_get_main_queue(), then); }
// For a test without hands: notifyutil -p org.baldur.osk.lock-test. Locks the screen, shows the keyboard on it, types three letters and takes them
// back a good minute later: three dots in the password's field mean that typing works. The screen stays locked.
static void lockTest(void) {
    if (gApple) return;
    note("lock test: asked for the lock screen: %d", baldurLockNow());
    later(8, ^{
        note("lock test: locked %d", baldurLocked());
        if (!baldurLocked()) return;
        appleAtLock(true);
        later(4, ^{
            const bool running = [NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.inputmethod.AssistiveControl"].count > 0;
            note("lock test: Accessibility Keyboard enabled %d, running %d", gUa.ready && gUa.isEnabled() ? 1 : 0, running ? 1 : 0);
        });
    });
}

// The lock screen's own keyboard with the screen unlocked: five letters into whatever has the focus, then it is gone again. Tells whether what does not
// arrive on the lock screen is the keyboard's fault or the lock screen's. notifyutil -p org.baldur.osk.keys-test
static void keysTest(void) {
    if (baldurLocked()) return;
    baldurLockKeyboard(true, note);
    later(4, ^{
        bool sent = true;
        for (int i = 0; i < 5; ++i) sent = baldurLockKey(0, 0) && sent;
        note("keys test: five letters sent %d", sent);
        later(8, ^{ baldurLockKeyboard(baldurLocked(), note); });
    });
}

int main(int argc, char **argv) {
    @autoreleasepool {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        gLog = os_log_create(APP_ID, "osk");
        tb_osk_init(&gPolicy);
        bool doProbe = false, doOnce = false, doShow = false, doHide = false, doToggle = false;
        int automatic = -1, apple = -1, lift = -1, floating = -1, nine = -1, chinese = -1;
        for (int i = 1; i < argc; ++i) {
            if (!strcmp(argv[i], "--stderr")) gStderr = true;
            else if (!strcmp(argv[i], "--probe")) doProbe = true;
            else if (!strcmp(argv[i], "--once")) doOnce = true;
            else if (!strcmp(argv[i], "--show")) doShow = true;
            else if (!strcmp(argv[i], "--hide")) doHide = true;
            else if (!strcmp(argv[i], "--toggle")) doToggle = true;
            else if (!strcmp(argv[i], "--auto") && i + 1 < argc) automatic = !strcmp(argv[++i], "on");
            else if (!strcmp(argv[i], "--keyboard") && i + 1 < argc) apple = !strcmp(argv[++i], "apple");
            else if (!strcmp(argv[i], "--lift") && i + 1 < argc) lift = !strcmp(argv[++i], "on");
            else if (!strcmp(argv[i], "--float") && i + 1 < argc) floating = !strcmp(argv[++i], "on");
            else if (!strcmp(argv[i], "--nine") && i + 1 < argc) nine = !strcmp(argv[++i], "on");
            else if (!strcmp(argv[i], "--chinese") && i + 1 < argc) chinese = !strcmp(argv[++i], "on");
            else if (!strcmp(argv[i], "--where") && i + 1 < argc) {
                CGPoint p;
                if (!baldurKeysWhere(argv[++i], &p)) return 1;
                return printf("%.0f %.0f\n", p.x, p.y) < 0;
            } else {
                fprintf(stderr, "usage: baldur-osk [--probe|--once|--show|--hide|--toggle|--auto on|off|--keyboard own|apple|--lift on|off|--float on|off|--nine on|off|--chinese on|off|--where KEY] [--stderr]\n");
                return 2;
            }
        }

        if (!loadUaBackend()) note("Accessibility Keyboard: %s", gUa.error);

        if (automatic >= 0 || apple >= 0 || lift >= 0 || floating >= 0 || nine >= 0 || chinese >= 0) {
            if (automatic >= 0) CFPreferencesSetAppValue(CFSTR("AutoShow"), automatic ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            if (apple >= 0) CFPreferencesSetAppValue(CFSTR("AppleKeyboard"), apple ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            if (lift >= 0) CFPreferencesSetAppValue(CFSTR("Lift"), lift ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            if (floating >= 0) CFPreferencesSetAppValue(CFSTR("Floating"), floating ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            if (nine >= 0) CFPreferencesSetAppValue(CFSTR("NineKeys"), nine ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            if (chinese >= 0) CFPreferencesSetAppValue(CFSTR("Chinese"), chinese ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            CFPreferencesAppSynchronize(CFSTR(APP_ID));
            notify_post(PREFS_NOTIFY);
            return 0;
        }
        if (doShow || doHide || doToggle) {     // the agent does it
            notify_post(doShow ? SHOW_NOTIFY : doHide ? HIDE_NOTIFY : TOGGLE_NOTIFY);
            return 0;
        }

        armHidWatches();

        if (doProbe) {
            printf("ua_ready=%d lib=\"%s\" session=%s apple_shown=%d switch_ctrl=%d auto_show=%d apple=%d external_keyboards=%u\n",
                   gUa.ready, gUa.library ?: "",
                   (gUa.outsideLoginWindow && gUa.outsideLoginWindow()) ? "aqua" : "loginwindow",
                   gUa.ready && gUa.isEnabled() ? 1 : 0,
                   (gUa.switchControlEnabled && gUa.switchControlEnabled()) ? 1 : 0,
                   readAutoShowPref() ? 1 : 0, readApplePref() ? 1 : 0,
                   gExternalCount);
            for (unsigned i = 0; i < gExternalCount; ++i) {
                printf("  ext[%u]: id=%#llx transport=\"%s\" product=\"%s\"\n",
                       i, (unsigned long long)gExternals[i].regId,
                       gExternals[i].transport, gExternals[i].product);
            }
            return 0;
        }

        if (doOnce) {       // this process is gone right after, so only Apple's keyboard can be meant
            gApple = gUa.ready;
            if (gApple) reconcile("once");
            return 0;
        }

        const bool gpu = hardwareGpu();
        note("starting gpu=%d", gpu ? 1 : 0);
        if (!gpu) return 0;   // KeepAlive restarts only after a failure
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(),
                                        NULL, uaChangedCallback, UA_CHANGED, NULL,
                                        CFNotificationSuspensionBehaviorCoalesce);

        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
        gApple = readApplePref();
        baldurKeysPrepareLift(glassReport, ^{ makeRoomForFocus(); });
        baldurKeysPrepare(note, ^{
            __atomic_add_fetch(&gTap, 1, __ATOMIC_RELAXED);     // a look that is still to come must not bring it back
            gOurs = false;
            if (gLook) dispatch_async(gLook, ^{ @autoreleasepool { baldurRoomBack(note); } });
        }, ^{       // a window that had moved for it gets its place back, and moves again if it still has to
            if (gLook) dispatch_async(gLook, ^{ @autoreleasepool { baldurRoomBack(note); } });
            makeRoomForFocus();
        });
        note("keyboard=%s", gApple ? "apple" : "own");
        baldurLockWatch(note, ^(bool locked) {      // ours leaves with the desktop and with the lock screen; the lock screen gets macOS's own
            __atomic_add_fetch(&gTap, 1, __ATOMIC_RELAXED);
            gOurs = false;
            if (!gApple) setKeyboard(false, NULL);
            appleAtLock(locked);
        });
        putAppleAway("start");
        onNotify(TOGGLE_NOTIFY, ^{ byHand(!keyboardShown()); });
        onNotify(SHOW_NOTIFY, ^{ byHand(true); });
        onNotify(HIDE_NOTIFY, ^{ byHand(false); });
        onNotify(ROOM_NOTIFY, ^{        // for a test: notifyutil -p org.baldur.osk.room-test
            if (gApple || !gLook || !baldurKeysShown() || baldurKeysLifted()) return;
            double top = 0;
            const CGRect keyboard = baldurKeysFrame(&top);
            const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
            dispatch_async(gLook, ^{ @autoreleasepool { baldurRoomTest(front, keyboard, top, note); } });
        });
        onNotify(LOCK_NOTIFY, ^{ lockTest(); });
        onNotify(KEYS_NOTIFY, ^{ keysTest(); });
        onNotify(PREFS_NOTIFY, ^{
            const bool apple = readApplePref(), shown = keyboardShown();
            const bool lift = readPref(CFSTR("Lift"), true);
            if (lift == readPref(CFSTR("Lift"), false)) baldurKeysLift(lift);       // else nobody has chosen yet
            const bool floating = readPref(CFSTR("Floating"), true);
            if (floating == readPref(CFSTR("Floating"), false)) baldurKeysFloat(floating);      // a test docks the keyboard (--float off)
            if (readPref(CFSTR("NineKeys"), true) == readPref(CFSTR("NineKeys"), false) && readPref(CFSTR("Chinese"), true) == readPref(CFSTR("Chinese"), false))
                baldurKeysLayout(readPref(CFSTR("Chinese"), false), readPref(CFSTR("NineKeys"), false));     // both chosen: a test wants the 26 keys in English
            if (apple == gApple) return;
            if (shown) setKeyboard(false, NULL);        // the other one takes its place
            gApple = apple;
            if (shown) setKeyboard(true, NULL);
            note("keyboard=%s", gApple ? "apple" : "own");
        });

        gFollow = follow();
        openButtons();
        // Else once, after the desktop has been turned (baldur-rotated, 15 s).
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            gRunning = true;
            if (!gFollow) gFollow = follow();
            putAppleAway("25 s later");     // the session may have opened it after our start
            reconcile("startup");
        });
        [NSApp run];
    }
    return 0;
}
