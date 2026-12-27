// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The keyboard stays at the bottom, and what is being typed into stays visible above it, as on a phone or an iPad: a window whose text field the
// keyboard would cover moves up as far as the menu bar and, when that is not enough, becomes lower. It gets its old place back with the
// keyboard gone, unless somebody has moved it since. All of this on one serial queue; the other program's answers may take a while.
#include <stdbool.h>

typedef struct { double x, y, w, h; } OskBox;             // desktop, from the top left
typedef enum { OskRoomEnough, OskRoomMade, OskRoomNone } OskRoom;
enum { OskRoomMargin = 10, OskRoomLeast = 160 };          // points; no window gets lower than that

// Where the window has to go so that `mark` in it is above `limit`, the keyboard's upper edge. top: the menu bar's lower edge.
static inline OskRoom osk_make_room(OskBox window, OskBox mark, double top, double limit, bool resizable, OskBox *to) {
    *to = window;
    const double need = mark.y + mark.h + OskRoomMargin - limit;
    if (need <= 0) return OskRoomEnough;
    double up = window.y - top;
    if (up < 0) up = 0;
    if (up > need) up = need;
    to->y = window.y - up;
    if (need - up < 0.5) return OskRoomMade;
    if (!resizable || limit - to->y < OskRoomLeast) return OskRoomNone;
    if (to->y + to->h > limit) to->h = limit - to->y;
    return OskRoomMade;
}
static inline bool osk_same_box(OskBox a, OskBox b) {
    const double d[4] = {a.x - b.x, a.y - b.y, a.w - b.w, a.h - b.h};
    for (int i = 0; i < 4; ++i) if (d[i] > 2 || d[i] < -2) return false;
    return true;
}

#ifdef __OBJC__
#import <ApplicationServices/ApplicationServices.h>
// field: what has the focus (or NULL); finger: where the tap was (or CGPointZero). none: called when the field cannot be brought above the keyboard.
void baldurRoomMake(AXUIElementRef field, CGPoint finger, CGRect keyboard, double top, void (*log)(const char *, ...), void (^none)(void));
bool baldurRoomMark(AXUIElementRef field, CGPoint finger, CGRect *mark);      // only what has to stay visible: for the other way, BaldurLift.h
void baldurRoomBack(void (*log)(const char *, ...));
void baldurRoomTest(pid_t pid, CGRect keyboard, double top, void (*log)(const char *, ...));     // the window as if its last line had the focus
#endif
