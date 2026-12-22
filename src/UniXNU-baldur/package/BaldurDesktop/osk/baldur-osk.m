// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-osk (tb321fu-osk of y700-gen3-macos, adapted): event-driven LaunchAgent that shows macOS's native Accessibility Keyboard
// when no external physical keyboard is attached, and hides it when one connects.
// Runs in the Aqua session via /Library/LaunchAgents/org.baldur.osk.plist. Differences to y700-gen3-macos: only when the Adreno draws
// the desktop, and the keyboard follows the finger: a tap into a text field shows it, a tap out of one hides it (BaldurOskFocus.h). Where
// macOS does not let this tool see the focused element, the keyboard comes once, some time after login. The Y700 menu shows or hides it
// at any time and can switch the automatic part off.
// Requires entitlements: com.apple.private.accessibility.visuals, and com.apple.private.tcc.allow for Accessibility and ListenEvent.
//
// CLI:
//   baldur-osk --probe | --once | --show | --hide | --toggle | --auto on|off [--stderr]
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/IOMessage.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <notify.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "BaldurOskFocus.h"
#include "BaldurOskPolicy.h"
#include "HardwareGpu.h"

#define APP_ID "org.baldur.osk"
#define PREFS_NOTIFY APP_ID ".prefs"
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

static bool readAutoShowPref(void) {
    CFStringRef domain = CFSTR(APP_ID);
    CFPreferencesAppSynchronize(domain);
    Boolean valid = false;
    Boolean v = CFPreferencesGetAppBooleanValue(CFSTR("AutoShow"), domain, &valid);
    return valid ? (v != false) : true;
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
    if (!gUa.ready) return;
    CFPreferencesAppSynchronize(UA_DOMAIN);
    const bool enabled = gUa.isEnabled() != false;
    const bool switchCtrl = gUa.switchControlEnabled ? (gUa.switchControlEnabled() != false) : false;
    const bool autoShow = readAutoShowPref();
    const BaldurOskDecision d = tb_osk_evaluate(&gPolicy, gExternalCount, enabled, switchCtrl, autoShow);

    if (d.action == TB_OSK_SHOW) {
        if (gFollow) return;
        gUa.setEnabled(true, false, true, true);
        note("trigger=%s ext=%u -> SHOW (%s) enabled=%d->%d",
             trigger, gExternalCount, d.reason, enabled ? 1 : 0, gUa.isEnabled() ? 1 : 0);
    } else if (d.action == TB_OSK_HIDE) {
        gUa.setEnabled(false, false, true, true);
        note("trigger=%s ext=%u -> HIDE (%s) enabled=%d->%d",
             trigger, gExternalCount, d.reason, enabled ? 1 : 0, gUa.isEnabled() ? 1 : 0);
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

static AXUIElementRef gSystem, gLast;       // gLast: the element that had the focus after the tap before
static dispatch_queue_t gLook;              // questions to other programs' windows may take a while
static OskTouch gTouch;
static bool gOnKeyboard;                    // this touch began on the keyboard
static unsigned gTap;                       // the newest one; looks for an older one are dropped

static CGPoint desktopPoint(const OskTouch *t) {
    const CGDirectDisplayID display = CGMainDisplayID();
    const CGRect all = CGDisplayBounds(display);
    double x, y;
    osk_to_desktop((int)(CGDisplayRotation(display) + 0.5), t->x, t->y, &x, &y);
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

static bool takesText(AXUIElementRef element) {
    NSString *role = attribute(element, kAXRoleAttribute);
    if (![role isKindOfClass:NSString.class]) return false;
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

static bool contains(AXUIElementRef element, CGPoint p) {
    CFTypeRef at = NULL, size = NULL;
    CGRect r = CGRectNull;
    if (AXUIElementCopyAttributeValue(element, kAXPositionAttribute, &at) == kAXErrorSuccess && CFGetTypeID(at) == AXValueGetTypeID() &&
        AXUIElementCopyAttributeValue(element, kAXSizeAttribute, &size) == kAXErrorSuccess && CFGetTypeID(size) == AXValueGetTypeID()) {
        CGPoint o = CGPointZero;
        CGSize s = CGSizeZero;
        if (AXValueGetValue(at, kAXValueTypeCGPoint, &o) && AXValueGetValue(size, kAXValueTypeCGSize, &s)) r = (CGRect){o, s};
    }
    if (at) CFRelease(at);
    if (size) CFRelease(size);
    return CGRectContainsPoint(CGRectInset(r, -10, -10), p);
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

static void look(unsigned tap, CGPoint p, bool last) {      // on gLook
    if (tap != __atomic_load_n(&gTap, __ATOMIC_RELAXED)) return;
    CFTypeRef found = NULL;
    int errors[4] = {1, 1, 1, 1}, asked = 0;
    // A password field switches secure input on for the whole system: that needs nobody's answer.
    const bool secret = IsSecureEventInputEnabled() != false;
    const AXError error = focused(p, &found, errors, &asked);
    if (!secret && error != kAXErrorSuccess && error != kAXErrorNoValue) {
        if (last) note("tap %u at %.0f,%.0f: focus unknown (%d %d %d %d)", tap, p.x, p.y, errors[0], errors[1], errors[2], errors[3]);
        return;         // no answer is not an answer
    }
    AXUIElementRef element = (AXUIElementRef)found;
    OskFocus f = {.last = last, .shown = gUa.isEnabled() != false, .ours = gOurs};
    f.text = secret || (element && takesText(element));
    f.inside = secret || (f.text && contains(element, p));
    f.changed = element && (!gLast || !CFEqual(element, gLast));
    const OskAnswer answer = osk_focus(f);
    if (last || answer != OskKeep) {
        NSString *role = element ? attribute(element, kAXRoleAttribute) : nil;
        note("tap %u at %.0f,%.0f: %s way=%d (%d %d %d %d) secret=%d text=%d inside=%d changed=%d shown=%d -> %s", tap, p.x, p.y,
             role.UTF8String ?: "no focus", asked, errors[0], errors[1], errors[2], errors[3], secret, f.text, f.inside, f.changed, f.shown,
             answer == OskShow ? "SHOW" : answer == OskHide ? "HIDE" : "keep");
        if (gLast) CFRelease(gLast);
        gLast = element ? (AXUIElementRef)CFRetain(element) : NULL;
    }
    if (element) CFRelease(element);
    if (answer == OskKeep) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        gOurs = answer == OskShow;
        gUa.setEnabled(answer == OskShow, false, true, true);
    });
}

static void touchReport(void *context, IOReturn result, void *sender, IOHIDReportType type, uint32_t id, uint8_t *report, CFIndex bytes) {
    (void)context; (void)sender; (void)type; (void)id;
    if (result != kIOReturnSuccess) return;
    switch (osk_touch(&gTouch, report, bytes)) {
        case OskTouchDown:
            gOnKeyboard = gUa.isEnabled() && keyboardAt(desktopPoint(&gTouch));
            break;
        case OskTouchTap: {
            if (gOnKeyboard || gExternalCount || !readAutoShowPref()) break;
            const unsigned tap = __atomic_add_fetch(&gTap, 1, __ATOMIC_RELAXED);
            const CGPoint p = desktopPoint(&gTouch);
            const int after[] = {150, 500, 1200};       // ms: the program must have moved the focus first
            for (int i = 0; i < 3; ++i) {
                const bool last = i == 2;
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, after[i] * (int64_t)NSEC_PER_MSEC), gLook, ^{ @autoreleasepool { look(tap, p, last); } });
            }
            break;
        }
        default: break;
    }
}

static bool follow(void) {
    if (!AXIsProcessTrusted()) {
        note("not trusted for Accessibility: the keyboard cannot follow the finger");
        return false;
    }
    gSystem = AXUIElementCreateSystemWide();
    AXUIElementSetMessagingTimeout(gSystem, 0.6f);
    gLook = dispatch_queue_create(APP_ID ".look", DISPATCH_QUEUE_SERIAL);
    static uint8_t buffer[256];
    IOHIDManagerRef manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    IOHIDManagerSetDeviceMatching(manager, (__bridge CFDictionaryRef)@{@kIOHIDVendorIDKey: @0x1af4, @kIOHIDProductIDKey: @0x5453});
    const IOReturn opened = IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone);
    NSSet *devices = CFBridgingRelease(IOHIDManagerCopyDevices(manager));
    IOHIDDeviceRef screen = (__bridge IOHIDDeviceRef)devices.anyObject;
    note("touch screen: %lu found, open %#x", (unsigned long)devices.count, opened);
    if (opened != kIOReturnSuccess || !screen) return false;
    CFRetain(screen);       // both for the life of the process
    IOHIDDeviceRegisterInputReportCallback(screen, buffer, sizeof buffer, touchReport, NULL);
    IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    return true;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        gLog = os_log_create(APP_ID, "osk");
        tb_osk_init(&gPolicy);
        bool doProbe = false, doOnce = false, doShow = false, doHide = false, doToggle = false;
        int automatic = -1;
        for (int i = 1; i < argc; ++i) {
            if (!strcmp(argv[i], "--stderr")) gStderr = true;
            else if (!strcmp(argv[i], "--probe")) doProbe = true;
            else if (!strcmp(argv[i], "--once")) doOnce = true;
            else if (!strcmp(argv[i], "--show")) doShow = true;
            else if (!strcmp(argv[i], "--hide")) doHide = true;
            else if (!strcmp(argv[i], "--toggle")) doToggle = true;
            else if (!strcmp(argv[i], "--auto") && i + 1 < argc) automatic = !strcmp(argv[++i], "on");
            else {
                fprintf(stderr, "usage: baldur-osk [--probe|--once|--show|--hide|--toggle|--auto on|off] [--stderr]\n");
                return 2;
            }
        }

        if (!loadUaBackend()) {
            note("failed: %s", gUa.error);
            if (doProbe || doShow || doHide || doToggle) printf("ua_ready=0 error=\"%s\"\n", gUa.error);
            return 1;
        }

        if (automatic >= 0) {
            CFPreferencesSetAppValue(CFSTR("AutoShow"), automatic ? kCFBooleanTrue : kCFBooleanFalse, CFSTR(APP_ID));
            CFPreferencesAppSynchronize(CFSTR(APP_ID));
            return 0;
        }

        if (doShow || doHide || doToggle) {
            bool cur = gUa.isEnabled() != false;
            bool want = doShow ? true : doHide ? false : !cur;
            gUa.setEnabled(want, false, true, true);
            notify_post(PREFS_NOTIFY);
            printf("osk_enabled=%d->%d\n", cur ? 1 : 0, gUa.isEnabled() ? 1 : 0);
            return 0;
        }

        armHidWatches();

        if (doProbe) {
            printf("ua_ready=1 lib=\"%s\" session=%s osk_enabled=%d switch_ctrl=%d auto_show=%d external_keyboards=%u\n",
                   gUa.library,
                   (gUa.outsideLoginWindow && gUa.outsideLoginWindow()) ? "aqua" : "loginwindow",
                   gUa.isEnabled() ? 1 : 0,
                   (gUa.switchControlEnabled && gUa.switchControlEnabled()) ? 1 : 0,
                   readAutoShowPref() ? 1 : 0,
                   gExternalCount);
            for (unsigned i = 0; i < gExternalCount; ++i) {
                printf("  ext[%u]: id=%#llx transport=\"%s\" product=\"%s\"\n",
                       i, (unsigned long long)gExternals[i].regId,
                       gExternals[i].transport, gExternals[i].product);
            }
            return 0;
        }

        if (doOnce) {
            reconcile("once");
            return 0;
        }

        const bool gpu = hardwareGpu();
        note("starting gpu=%d", gpu ? 1 : 0);
        if (!gpu) return 0;   // KeepAlive restarts only after a failure
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(),
                                        NULL, uaChangedCallback, UA_CHANGED, NULL,
                                        CFNotificationSuspensionBehaviorCoalesce);

        int tok = 0;
        notify_register_dispatch(PREFS_NOTIFY, &tok, dispatch_get_main_queue(), ^(int t) {
            (void)t;
            gOurs = false;      // shown or hidden by hand
        });

        gFollow = follow();
        // Else once, after the desktop has been turned (baldur-rotated, 15 s).
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            gRunning = true;
            if (!gFollow) gFollow = follow();
            reconcile("startup");
        });
        CFRunLoopRun();   // also serves the main queue
    }
    return 0;
}
