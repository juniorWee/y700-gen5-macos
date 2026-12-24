// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The keyboard on the lock screen. macOS draws that in a space of its own above everything a program can show; a window gets there only through a
// space with a higher level (SkyLight, private); from Nothing1024/y700-gen3-macos e0b0047 (BSD-2-Clause-Patent), the code is new.
// What is typed there goes in as from a real keyboard, for the lock screen keeps secure input on: a HID keyboard made by IOHIDUserDevice, there
// while the screen is locked. Needs the entitlement com.apple.developer.hid.virtual.device. (Events handed straight to the HID system, as in that
// repository, need com.apple.private.hid.client.event-dispatch; the lock screen of 27.3 did not take them here.)
#import <AppKit/AppKit.h>
#include <stdbool.h>
#include <stdint.h>

void baldurLockWatch(void (*log)(const char *format, ...), void (^changed)(bool locked));     // main thread; says so at once when it is locked already
bool baldurLocked(void);                                    // as last seen; any thread
bool baldurLockRaise(NSWindow *window, bool above);         // false: this macOS does not have the calls
void baldurLockKeyboard(bool wanted, void (*log)(const char *format, ...));      // for a test: the lock screen's keyboard without a lock screen
bool baldurLockKey(uint16_t code, unsigned mods);           // mods: bits of OskMod. false: not sent, nothing happened. Never logs what
bool baldurLockNow(void);                                   // for a test: locks the screen

static inline uint32_t baldur_lock_usage(uint16_t code) {   // macOS's key code -> usage on the HID keyboard page, 0: none
    static const uint8_t usage[0x80] = {
        [0x00] = 0x04, [0x0b] = 0x05, [0x08] = 0x06, [0x02] = 0x07, [0x0e] = 0x08, [0x03] = 0x09, [0x05] = 0x0a, [0x04] = 0x0b, [0x22] = 0x0c,   // a to i
        [0x26] = 0x0d, [0x28] = 0x0e, [0x25] = 0x0f, [0x2e] = 0x10, [0x2d] = 0x11, [0x1f] = 0x12, [0x23] = 0x13, [0x0c] = 0x14, [0x0f] = 0x15,   // j to r
        [0x01] = 0x16, [0x11] = 0x17, [0x20] = 0x18, [0x09] = 0x19, [0x0d] = 0x1a, [0x07] = 0x1b, [0x10] = 0x1c, [0x06] = 0x1d,                  // s to z
        [0x12] = 0x1e, [0x13] = 0x1f, [0x14] = 0x20, [0x15] = 0x21, [0x17] = 0x22, [0x16] = 0x23, [0x1a] = 0x24, [0x1c] = 0x25, [0x19] = 0x26,   // 1 to 9
        [0x1d] = 0x27, [0x24] = 0x28, [0x35] = 0x29, [0x33] = 0x2a, [0x30] = 0x2b, [0x31] = 0x2c,                                                // 0, return, escape, delete, tab, space
        [0x1b] = 0x2d, [0x18] = 0x2e, [0x21] = 0x2f, [0x1e] = 0x30, [0x2a] = 0x31, [0x29] = 0x33, [0x27] = 0x34, [0x32] = 0x35, [0x2b] = 0x36,   // - = [ ] \ ; ' ` ,
        [0x2f] = 0x37, [0x2c] = 0x38, [0x7c] = 0x4f, [0x7b] = 0x50, [0x7d] = 0x51, [0x7e] = 0x52};                                              // . / and the arrows
    return code < 0x80 ? usage[code] : 0;
}
