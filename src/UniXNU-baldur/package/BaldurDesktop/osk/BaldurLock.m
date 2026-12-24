// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "BaldurLock.h"
#include <dlfcn.h>
#include <IOKit/IOReturn.h>
#include <mach/mach_time.h>
#include <errno.h>
#include <sys/sysctl.h>

static int gKernelKeys = -1;        // 1: the kernel has debug.baldur_key, 0: not this kernel, -1: not asked yet

enum {LevelAboveLock = 500, KeyboardPage = 7};

static bool gLocked;

static bool lockedNow(void) {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return [session[@"CGSSessionScreenIsLocked"] boolValue];
}
bool baldurLocked(void) { return __atomic_load_n(&gLocked, __ATOMIC_RELAXED); }

static void keyboardThere(bool wanted, void (*log)(const char *, ...));
void baldurLockWatch(void (*log)(const char *, ...), void (^changed)(bool)) {
    void (^see)(bool, const char *) = ^(bool now, const char *why) {
        if (now == gLocked) return;
        __atomic_store_n(&gLocked, now, __ATOMIC_RELAXED);
        log("the screen is %s (%s)", now ? "locked" : "unlocked", why);
        keyboardThere(now, log);
        changed(now);
    };
    NSDistributedNotificationCenter *all = NSDistributedNotificationCenter.defaultCenter;
    [all addObserverForName:@"com.apple.screenIsLocked" object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { (void)n; see(true, "told"); }];
    [all addObserverForName:@"com.apple.screenIsUnlocked" object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { (void)n; see(false, "told"); }];
    // A notification may get lost while the machine sleeps.
    for (NSNotificationName name in @[NSWorkspaceScreensDidWakeNotification, NSWorkspaceSessionDidBecomeActiveNotification])
        [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:name object:nil queue:NSOperationQueue.mainQueue
                                                                usingBlock:^(NSNotification *n) { (void)n; see(lockedNow(), "seen at waking up"); }];
    see(lockedNow(), "at the start");
}

bool baldurLockRaise(NSWindow *window, bool above) {
    static int (*connection)(void);
    static uint64_t (*create)(int, int, CFDictionaryRef);
    static int (*level)(int, uint64_t, int);
    static void (*showSpaces)(int, CFArrayRef), (*hideSpaces)(int, CFArrayRef), (*add)(int, CFArrayRef, CFArrayRef), (*take)(int, CFArrayRef, CFArrayRef);
    static uint64_t space;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        void *skylight = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY | RTLD_LOCAL);
        if (!skylight) return;
        connection = (int (*)(void))dlsym(skylight, "SLSMainConnectionID");
        create = (uint64_t (*)(int, int, CFDictionaryRef))dlsym(skylight, "SLSSpaceCreate");
        level = (int (*)(int, uint64_t, int))dlsym(skylight, "SLSSpaceSetAbsoluteLevel");
        showSpaces = (void (*)(int, CFArrayRef))dlsym(skylight, "SLSShowSpaces");
        hideSpaces = (void (*)(int, CFArrayRef))dlsym(skylight, "SLSHideSpaces");
        add = (void (*)(int, CFArrayRef, CFArrayRef))dlsym(skylight, "SLSAddWindowsToSpaces");
        take = (void (*)(int, CFArrayRef, CFArrayRef))dlsym(skylight, "SLSRemoveWindowsFromSpaces");
        if (!connection || !create || !level || !showSpaces || !hideSpaces || !add || !take) return;
        space = create(connection(), 1, NULL);
        if (space) level(connection(), space, LevelAboveLock);
    });
    if (!space || window.windowNumber <= 0) return false;
    CFArrayRef windows = (__bridge CFArrayRef)@[@(window.windowNumber)], spaces = (__bridge CFArrayRef)@[@(space)];
    if (above) {
        showSpaces(connection(), spaces);
        add(connection(), windows, spaces);
    } else {
        take(connection(), windows, spaces);
        hideSpaces(connection(), spaces);
    }
    return true;
}

// ---- typing: a keyboard of our own on the HID bus, there only while the screen is locked; what the lock screen gets is a real keyboard's report ----

static const uint8_t kKeyboardReports[] = {     // the usual eight bytes: modifiers, nothing, six keys
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0};
static struct {
    CFTypeRef (*create)(CFAllocatorRef, CFDictionaryRef, IOOptionBits);
    void (*queue)(CFTypeRef, dispatch_queue_t), (*start)(CFTypeRef), (*stop)(CFTypeRef), (*onStop)(CFTypeRef, dispatch_block_t);
    IOReturn (*report)(CFTypeRef, uint64_t, const uint8_t *, CFIndex);
    dispatch_queue_t line;
    CFTypeRef keyboard;         // on the line only
} gHid;

static void keyboardThere(bool wanted, void (*log)(const char *, ...)) {
    if (gKernelKeys) {
        size_t none = 0;
        if (sysctlbyname("debug.baldur_key", NULL, &none, NULL, 0) == 0 || errno != ENOENT) {
            if (gKernelKeys < 0) log("lock screen: the kernel's keyboard");
            gKernelKeys = 1;
            return;
        }
        gKernelKeys = 0;
    }
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        gHid.create = (CFTypeRef (*)(CFAllocatorRef, CFDictionaryRef, IOOptionBits))dlsym(RTLD_DEFAULT, "IOHIDUserDeviceCreateWithProperties");
        gHid.queue = (void (*)(CFTypeRef, dispatch_queue_t))dlsym(RTLD_DEFAULT, "IOHIDUserDeviceSetDispatchQueue");
        gHid.start = (void (*)(CFTypeRef))dlsym(RTLD_DEFAULT, "IOHIDUserDeviceActivate");
        gHid.stop = (void (*)(CFTypeRef))dlsym(RTLD_DEFAULT, "IOHIDUserDeviceCancel");
        gHid.onStop = (void (*)(CFTypeRef, dispatch_block_t))dlsym(RTLD_DEFAULT, "IOHIDUserDeviceSetCancelHandler");
        gHid.report = (IOReturn (*)(CFTypeRef, uint64_t, const uint8_t *, CFIndex))dlsym(RTLD_DEFAULT, "IOHIDUserDeviceHandleReportWithTimeStamp");
        gHid.line = dispatch_queue_create("org.baldur.osk.lock-keyboard", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    });
    if (!gHid.create || !gHid.queue || !gHid.start || !gHid.stop || !gHid.onStop || !gHid.report) {
        if (wanted) log("lock screen: this macOS has no way to make a keyboard");
        return;
    }
    dispatch_async(gHid.line, ^{
        if (wanted == (gHid.keyboard != NULL)) return;
        if (!wanted) {
            gHid.stop(gHid.keyboard);       // its handler lets go of it
            gHid.keyboard = NULL;
            return;
        }
        // Built in and of a known kind: then nothing takes it for a keyboard somebody plugged in, and macOS does not ask for the key beside Shift.
        NSDictionary *what = @{@"ReportDescriptor": [NSData dataWithBytes:kKeyboardReports length:sizeof kKeyboardReports], @"VendorID": @0x1209, @"ProductID": @0x0700,
            @"Product": @"Y700 lock screen keys", @"Manufacturer": @"baldur", @"Transport": @"Virtual", @"Built-In": @YES, @"CountryCode": @33, @"StandardType": @0,
            @"PrimaryUsagePage": @1, @"PrimaryUsage": @6};
        CFTypeRef made = gHid.create(kCFAllocatorDefault, (__bridge CFDictionaryRef)what, 0);
        log("lock screen: a keyboard of our own %s", made ? "is there" : "could not be made");
        if (!made) return;
        gHid.queue(made, gHid.line);
        gHid.onStop(made, ^{ CFRelease(made); });
        gHid.start(made);
        gHid.keyboard = made;
    });
}

// The older way, for a macOS that does not let us make a keyboard: events handed to the HID system without a device. On the tablet the lock screen did
// not take them (2026-12-24).
static bool dispatchKey(uint32_t usage, unsigned mods) {
    typedef CFTypeRef (*Create)(CFAllocatorRef);
    typedef CFTypeRef (*Key)(CFAllocatorRef, uint64_t, uint32_t, uint32_t, Boolean, uint32_t);
    typedef void (*Dispatch)(CFTypeRef, CFTypeRef);
    static CFTypeRef client;
    static Key key;
    static Dispatch dispatch;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const Create make = (Create)dlsym(RTLD_DEFAULT, "IOHIDEventSystemClientCreate");
        key = (Key)dlsym(RTLD_DEFAULT, "IOHIDEventCreateKeyboardEvent");
        dispatch = (Dispatch)dlsym(RTLD_DEFAULT, "IOHIDEventSystemClientDispatchEvent");
        if (make && key && dispatch) client = make(kCFAllocatorDefault);
    });
    if (!client) return false;
    static const uint32_t modifier[] = {0xe1, 0xe0, 0xe2, 0xe3};    // shift, control, option, command: OskMod's order
    void (^send)(uint32_t, bool) = ^(uint32_t which, bool down) {
        CFTypeRef event = key(kCFAllocatorDefault, mach_absolute_time(), KeyboardPage, which, down, 0);
        if (!event) return;
        dispatch(client, event);
        CFRelease(event);
    };
    for (int m = 0; m < 4; ++m) if (mods & 1u << m) send(modifier[m], true);
    send(usage, true);
    send(usage, false);
    for (int m = 3; m >= 0; --m) if (mods & 1u << m) send(modifier[m], false);
    return true;
}

void baldurLockKeyboard(bool wanted, void (*log)(const char *, ...)) { keyboardThere(wanted, log); }

bool baldurLockKey(uint16_t code, unsigned mods) {
    const uint32_t usage = baldur_lock_usage(code);
    if (!usage) return false;
    static const uint8_t bit[] = {0x02, 0x01, 0x04, 0x08};      // shift, control, option, command: OskMod's order
    unsigned held = 0;
    for (int m = 0; m < 4; ++m) if (mods & 1u << m) held |= bit[m];
    if (gKernelKeys) {
        int value = (int)(usage | held << 8);
        if (sysctlbyname("debug.baldur_key", NULL, NULL, &value, sizeof value) == 0) return gKernelKeys = 1, true;
        if (errno == ENOENT) gKernelKeys = 0;
    }
    __block bool sent = false;
    if (gHid.line) dispatch_sync(gHid.line, ^{
        if (!gHid.keyboard) return;
        const uint8_t reports[4][8] = {{(uint8_t)held}, {(uint8_t)held, 0, (uint8_t)usage}, {(uint8_t)held}, {0}};
        sent = true;
        for (int i = held ? 0 : 1; i < (held ? 4 : 3); ++i) sent = gHid.report(gHid.keyboard, mach_absolute_time(), reports[i], 8) == kIOReturnSuccess && sent;
    });
    return sent || dispatchKey(usage, mods);
}

bool baldurLockNow(void) {
    void *login = dlopen("/System/Library/PrivateFrameworks/login.framework/login", RTLD_LAZY | RTLD_LOCAL);
    int (*lock)(void) = login ? (int (*)(void))dlsym(login, "SACLockScreenImmediate") : NULL;
    return lock && lock() == 0;
}
