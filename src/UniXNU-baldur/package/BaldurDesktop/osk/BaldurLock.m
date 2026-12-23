// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "BaldurLock.h"
#include <dlfcn.h>
#include <mach/mach_time.h>

enum {LevelAboveLock = 500, KeyboardPage = 7};

static bool gLocked;

static bool lockedNow(void) {
    NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    return [session[@"CGSSessionScreenIsLocked"] boolValue];
}
bool baldurLocked(void) { return __atomic_load_n(&gLocked, __ATOMIC_RELAXED); }

void baldurLockWatch(void (*log)(const char *, ...), void (^changed)(bool)) {
    void (^see)(bool, const char *) = ^(bool now, const char *why) {
        if (now == gLocked) return;
        __atomic_store_n(&gLocked, now, __ATOMIC_RELAXED);
        log("the screen is %s (%s)", now ? "locked" : "unlocked", why);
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

bool baldurLockKey(uint16_t code, unsigned mods) {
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
    const uint32_t usage = baldur_lock_usage(code);
    if (!client || !usage) return false;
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

bool baldurLockNow(void) {
    void *login = dlopen("/System/Library/PrivateFrameworks/login.framework/login", RTLD_LAZY | RTLD_LOCAL);
    int (*lock)(void) = login ? (int (*)(void))dlsym(login, "SACLockScreenImmediate") : NULL;
    return lock && lock() == 0;
}
