// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The keyboard follows the finger: a tap that leads into a text field shows it, a tap that leads out of one hides it again. No system calls
// here (tests/osk_focus.c). The touch screen's reports are the board's own (BaldurTouch/TouchScreenHid.h): ID 1, then ten slots of 6 bytes:
// bit 0 the finger is down, bit 2 it is one (no palm); contact; X and Y, 0..32767 over the display as the driver publishes it (landscape).
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { OskReportId = 1, OskSlots = 10, OskReportBytes = 1 + OskSlots * 6, OskScale = 32767 };

typedef struct {
    double x, y;                // where the first finger landed, 0..1 of the display
    double moved;               // the farthest it went from there (largest of the two axes)
    unsigned fingers;           // the most at once
    bool down;
} OskTouch;
typedef enum { OskTouchNothing, OskTouchDown, OskTouchTap, OskTouchOther } OskTouchEvent;    // Other: a drag, or several fingers

static inline OskTouchEvent osk_touch(OskTouch *t, const uint8_t *report, long bytes) {
    if (bytes < OskReportBytes || report[0] != OskReportId) return OskTouchNothing;
    unsigned fingers = 0;
    double x = 0, y = 0;
    for (int s = OskSlots - 1; s >= 0; --s) {
        const uint8_t *p = report + 1 + 6 * s;
        if (!(p[0] & 1)) continue;
        ++fingers;
        x = (double)(p[2] | p[3] << 8) / OskScale;
        y = (double)(p[4] | p[5] << 8) / OskScale;
    }
    if (!fingers) {
        if (!t->down) return OskTouchNothing;
        t->down = false;
        return t->fingers == 1 && t->moved < 0.012 ? OskTouchTap : OskTouchOther;
    }
    if (!t->down) {
        *t = (OskTouch){x, y, 0, fingers, true};
        return OskTouchDown;
    }
    if (fingers > t->fingers) t->fingers = fingers;
    const double dx = x > t->x ? x - t->x : t->x - x, dy = y > t->y ? y - t->y : t->y - y;
    if (dx > t->moved) t->moved = dx;
    if (dy > t->moved) t->moved = dy;
    return OskTouchNothing;
}

// All ten slots, for the keyboard's own keys. taken: the touch turned out to be a palm, or the system cancelled it; it must do nothing.
typedef struct { double x, y; bool down, taken; } OskContact;

static inline bool osk_contacts(OskContact c[OskSlots], const uint8_t *report, long bytes) {
    if (bytes < OskReportBytes || report[0] != OskReportId) return false;
    for (int s = 0; s < OskSlots; ++s) {
        const uint8_t *p = report + 1 + 6 * s;
        const bool tip = p[0] & 1, good = (p[0] & 4) && !(p[0] & 8);
        c[s] = (OskContact){(double)(p[2] | p[3] << 8) / OskScale, (double)(p[4] | p[5] << 8) / OskScale, tip && good, (tip && !good) || (p[0] & 8)};
    }
    return true;
}

// From the display's own axes to the desktop, both 0..1. The angle is what macOS turns on top (CGDisplayRotation, clockwise: with 90 the
// display's top edge is the desktop's right one and its left edge the top); 0 in landscape as a rule, others when the tablet is held upright.
static inline void osk_to_desktop(int angle, double u, double v, double *x, double *y) {
    switch (((angle % 360) + 360) % 360) {
        case 90:  *x = 1 - v; *y = u;     break;
        case 180: *x = 1 - u; *y = 1 - v; break;
        case 270: *x = v;     *y = 1 - u; break;
        default:  *x = u;     *y = v;     break;
    }
}

typedef struct {
    bool text;                  // the focused element takes text
    bool inside;                // the tap was in it, or right next to it
    bool last;                  // the last look after this tap
    bool shown;                 // the keyboard is on the screen
    bool ours;                  // and this helper put it there
} OskFocus;
typedef enum { OskKeep, OskShow, OskHide } OskAnswer;

static inline OskAnswer osk_focus(OskFocus f) {
    if (f.text) return !f.shown && f.inside ? OskShow : OskKeep;     // a field that took the focus by itself asks for no keyboard
    return f.last && f.shown && f.ours ? OskHide : OskKeep;     // focus may still be on its way until the last look
}
