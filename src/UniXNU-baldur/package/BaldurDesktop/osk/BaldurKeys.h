// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The tablet's own on-screen keyboard: a panel that is made once and then only shown and hidden (Apple's Accessibility Keyboard is a program
// that starts anew each time). The touch screen's reports drive it, all ten fingers; clicks count only when no finger is about (a mouse).
// Main thread only, except baldurKeysShown(). Nothing that is typed or touched is ever logged.
#import <AppKit/AppKit.h>
#include "BaldurOskFocus.h"

void baldurKeysPrepare(void (*log)(const char *format, ...), void (^closed)(void));     // closed: by its own key
void baldurKeysShow(CGPoint finger, bool hasFinger);        // finger: what was just tapped must stay visible (desktop, from the top left)
void baldurKeysHide(void);
bool baldurKeysShown(void);
bool baldurKeysAt(CGPoint p);
// Every report, also while hidden: a finger that is down already when the keyboard appears must not type.
void baldurKeysTouches(const CGPoint at[OskSlots], const OskContact contact[OskSlots]);
