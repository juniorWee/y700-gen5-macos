// SPDX-License-Identifier: BSD-2-Clause-Patent
// What baldur-rotated and Y700.app agree on about portrait, and when baldur-rotated has WindowServer turn the desktop (tests/rotate_follow.c).
// The kernel's half and the three angles: package/BaldurGopDisplay/PanelHold.h.
#pragma once
#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>

#define ROTATED_DOMAIN "org.baldur.rotated"
#define PORTRAIT_KEY "PortraitAllowed"
#define PORTRAIT_NOTIFY ROTATED_DOMAIN ".portrait"
// Until somebody has chosen in the menu. To be set to true once it has proved itself on the tablet.
#define PORTRAIT_DEFAULT false

static inline bool portraitAllowed(void) {
    CFPreferencesAppSynchronize(CFSTR(ROTATED_DOMAIN));
    Boolean known = false, on = CFPreferencesGetAppBooleanValue(CFSTR(PORTRAIT_KEY), CFSTR(ROTATED_DOMAIN), &known);
    return known ? on : PORTRAIT_DEFAULT;
}

typedef struct {
    int held, turn, desktop;    // which edge of the panel is up (-1: not known yet), what the kernel turns by, what macOS turns by
    bool follows;               // the direction is not locked
} RotateSees;

typedef struct {
    int held;                   // when the next three were set
    bool byHand;                // an angle chosen in the menu or in System Settings: holds until the tablet is turned to another edge
    int failures;
    double notBefore;           // after a turn that WindowServer did not carry out: 2 s, then twice as long each time, a minute at most
} RotateMemory;

static inline void rotateByHand(RotateMemory *m, RotateSees s) { *m = (RotateMemory){.held = s.held, .byHand = true}; }

static inline void rotateDone(RotateMemory *m, bool worked, double now) {
    if (worked) {
        m->failures = 0;
        m->notBefore = 0;
        return;
    }
    double wait = 2;
    for (int i = 0; i < m->failures && wait < 60; ++i) wait *= 2;
    m->notBefore = now + (wait > 60 ? 60 : wait);
    ++m->failures;
}

// The angle macOS has to turn the desktop by now, -1 when there is nothing to do. *again: seconds after which to ask once more, 0 for never.
// Half a turn is the kernel's: it has done it, or is about to, when this is called. Only upright against landscape is macOS's.
static inline int rotateWanted(RotateMemory *m, RotateSees s, double now, double *again) {
    *again = 0;
    if (!s.follows || s.held < 0 || s.turn % 180 != 90 || s.desktop < 0) return -1;
    if (s.held != m->held) *m = (RotateMemory){.held = s.held};
    if (m->byHand || (s.held - s.desktop) % 180 != 0) return -1;
    if (now < m->notBefore) {
        *again = m->notBefore - now;
        return -1;
    }
    return (s.held - s.turn + 360) % 360;
}
