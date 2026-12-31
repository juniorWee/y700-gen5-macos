// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The tablet's own on-screen keyboard: a panel that is made once and then only shown and hidden (Apple's Accessibility Keyboard is a program
// that starts anew each time). The touch screen's reports drive it, all ten fingers; clicks count only when no finger is about (a mouse).
// Main thread only, except baldurKeysShown(). Nothing that is typed or touched is ever logged.
#import <AppKit/AppKit.h>
#include "BaldurOskFocus.h"

void baldurKeysPrepare(void (*log)(const char *format, ...), void (^closed)(void), void (^changed)(void));
    // closed: by its own key; changed: another size or form, by the user
void baldurKeysShow(CGPoint finger, bool hasFinger);        // finger: the small nine-key one takes a corner that leaves it visible (desktop, from the top left)
bool baldurKeysWide(void);                                  // it takes the whole width, at the bottom (BaldurRoom.h)
CGRect baldurKeysFrame(double *top);                        // from the top left; top: the menu bar's lower edge
void baldurKeysToTop(void);                                 // until it is hidden: the field at the bottom cannot be moved
bool baldurKeysLifted(void);                                // no window: the whole picture is up instead (BaldurLift.h)
void baldurKeysKeep(CGRect mark);                           // then: what must not be cut off (desktop, from the top left)
void baldurKeysLift(bool lift);                             // the user's choice between the two, kept
void baldurKeysFloat(bool floating);                        // floating or docked, as the key on the keyboard chooses; a test docks it (--float off)
void baldurKeysLayout(bool chinese, bool nine);             // the language and the 26 or nine keys, as the globe and the nine-key keys choose; a test sets them
bool baldurKeysWhere(const char *key, CGPoint *middle);     // for a test: where a key of the docked keyboard is on the glass, in the display's pixels
void baldurKeysDigits(void);                                // shown for a code: it starts with the digits
void baldurKeysHide(void);
void baldurKeysPicture(void);                               // Shift-Command-3, as from a real keyboard: what it does stays the user's to set
bool baldurKeysShown(void);
bool baldurKeysAt(CGPoint p);
// Every report, also while hidden: a finger that is down already when the keyboard appears must not type.
void baldurKeysTouches(const CGPoint at[OskSlots], const OskContact contact[OskSlots]);
void baldurKeysPrepareLift(void (*fingers)(const uint8_t *report, long bytes), void (^typed)(void));     // before baldurKeysPrepare; without it there is only the window
    // fingers: the reports of those on the lifted keyboard, for baldurKeysGlass(); typed: some time after a key, when what is being typed into may have
    // left the part of the picture that can be seen
void baldurKeysGlass(const CGPoint at[OskSlots], const OskContact contact[OskSlots]);       // at: as if the picture were where it always is
