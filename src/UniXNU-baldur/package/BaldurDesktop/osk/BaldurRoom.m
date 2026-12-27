// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <AppKit/AppKit.h>
#include "BaldurRoom.h"

static struct { AXUIElementRef window; OskBox was, put; } gMoved[4];

static id ask(AXUIElementRef element, CFStringRef name) {
    CFTypeRef value = NULL;
    return AXUIElementCopyAttributeValue(element, name, &value) == kAXErrorSuccess ? CFBridgingRelease(value) : nil;
}
static bool boxOf(AXUIElementRef element, OskBox *box) {
    id at = ask(element, kAXPositionAttribute), size = ask(element, kAXSizeAttribute);
    CGPoint o;
    CGSize s;
    if (!at || !size || CFGetTypeID((__bridge CFTypeRef)at) != AXValueGetTypeID() || CFGetTypeID((__bridge CFTypeRef)size) != AXValueGetTypeID() ||
        !AXValueGetValue((__bridge AXValueRef)at, kAXValueTypeCGPoint, &o) || !AXValueGetValue((__bridge AXValueRef)size, kAXValueTypeCGSize, &s)) return false;
    *box = (OskBox){o.x, o.y, s.width, s.height};
    return true;
}
static void put(AXUIElementRef window, OskBox from, OskBox to) {
    CGPoint o = {to.x, to.y};
    CGSize s = {to.w, to.h};
    AXValueRef at = AXValueCreate(kAXValueTypeCGPoint, &o), size = AXValueCreate(kAXValueTypeCGSize, &s);
    if (from.x != to.x || from.y != to.y) AXUIElementSetAttributeValue(window, kAXPositionAttribute, at);
    if (from.w != to.w || from.h != to.h) AXUIElementSetAttributeValue(window, kAXSizeAttribute, size);
    CFRelease(at);
    CFRelease(size);
}

// The place of the insertion point. Many programs answer nothing useful for an empty range; then the character before it says enough.
static bool caret(AXUIElementRef field, OskBox whole, OskBox *mark) {
    id selected = ask(field, kAXSelectedTextRangeAttribute);
    CFRange range;
    if (!selected || CFGetTypeID((__bridge CFTypeRef)selected) != AXValueGetTypeID() || !AXValueGetValue((__bridge AXValueRef)selected, kAXValueTypeCFRange, &range)) return false;
    const CFRange tries[2] = {range, {range.location - 1, 1}};
    for (int i = 0; i < 2; ++i) {
        if (tries[i].location < 0) break;
        AXValueRef part = AXValueCreate(kAXValueTypeCFRange, &tries[i]);
        CFTypeRef found = NULL;
        CGRect r = CGRectZero;
        const bool known = AXUIElementCopyParameterizedAttributeValue(field, kAXBoundsForRangeParameterizedAttribute, part, &found) == kAXErrorSuccess &&
            CFGetTypeID(found) == AXValueGetTypeID() && AXValueGetValue(found, kAXValueTypeCGRect, &r);
        CFRelease(part);
        if (found) CFRelease(found);
        if (!known || r.size.height < 4 || r.size.height > 400) continue;
        if (r.origin.y < whole.y - 40 || r.origin.x < whole.x - 40 || r.origin.x > whole.x + whole.w + 40) continue;     // scrolled away, or nonsense
        *mark = (OskBox){r.origin.x, r.origin.y, r.size.width, r.size.height};
        return true;
    }
    return false;
}
// What has to stay visible: a small field whole, of a large one the insertion point, else where the finger was.
static bool markOf(AXUIElementRef field, CGPoint finger, OskBox *mark) {
    OskBox whole;
    if (field && boxOf(field, &whole) && whole.h > 0) {
        if (whole.h <= 80) return *mark = whole, true;
        if (caret(field, whole, mark)) return true;
    }
    if (finger.x == 0 && finger.y == 0) return false;
    *mark = (OskBox){finger.x, finger.y - 10, 1, 20};
    return true;
}

bool baldurRoomMark(AXUIElementRef field, CGPoint finger, CGRect *mark) {
    OskBox m;
    if (!markOf(field, finger, &m)) return false;
    *mark = CGRectMake(m.x, m.y, m.w, m.h);
    return true;
}

static AXUIElementRef CF_RETURNS_RETAINED windowOf(AXUIElementRef field) {
    CFTypeRef window = NULL;
    if (AXUIElementCopyAttributeValue(field, kAXWindowAttribute, &window) == kAXErrorSuccess && CFGetTypeID(window) == AXUIElementGetTypeID()) return (AXUIElementRef)window;
    if (window) CFRelease(window);
    return NULL;
}
static bool may(AXUIElementRef element, CFStringRef name) {
    Boolean can = false;
    return AXUIElementIsAttributeSettable(element, name, &can) == kAXErrorSuccess && can;
}
static int kept(AXUIElementRef window) {
    for (int i = 0; i < 4; ++i) if (gMoved[i].window && CFEqual(gMoved[i].window, window)) return i;
    return -1;
}
static void undo(int i) {
    OskBox now;
    if (boxOf(gMoved[i].window, &now) && osk_same_box(now, gMoved[i].put)) put(gMoved[i].window, now, gMoved[i].was);
    CFRelease(gMoved[i].window);
    gMoved[i].window = NULL;
}

// measure: where the mark is now.
static OskRoom room(AXUIElementRef window, bool (^measure)(OskBox *), double limit, double top, OskBox *was, OskBox *now) {
    OskBox mark, to;
    if (!boxOf(window, was) || !measure(&mark)) return OskRoomEnough;       // it does not say: nothing is moved on a guess
    *now = *was;
    if ([ask(window, CFSTR("AXFullScreen")) boolValue]) return mark.y + mark.h > limit ? OskRoomNone : OskRoomEnough;
    const bool movable = may(window, kAXPositionAttribute);
    const OskRoom answer = osk_make_room(*was, mark, movable ? top : was->y, limit, may(window, kAXSizeAttribute), &to);
    if (answer != OskRoomMade) return answer;
    int i = kept(window);
    if (i < 0) {
        for (i = 0; i < 3 && gMoved[i].window; ++i);
        if (gMoved[i].window) undo(i);
        CFRetain(window);
        gMoved[i].window = window;
        gMoved[i].was = *was;
    }
    put(window, *was, to);
    if (!boxOf(window, now)) *now = to;     // it may have a least height of its own
    gMoved[i].put = *now;
    return answer;
}

void baldurRoomMake(AXUIElementRef field, CGPoint finger, CGRect keyboard, double top, void (*log)(const char *, ...), void (^none)(void)) {
    AXUIElementRef window = field ? windowOf(field) : NULL;
    if (!window) return;
    const double limit = keyboard.origin.y;
    __block double moved = 0;
    OskBox was, now, mark;
    OskRoom answer = room(window, ^bool(OskBox *m) { return markOf(field, finger, m); }, limit, top, &was, &now);
    if (answer == OskRoomEnough) {
        CFRelease(window);
        return;
    }
    if (answer == OskRoomMade) {
        usleep(80000);          // the program lays itself out again
        moved = was.y - now.y;
        const CGPoint there = finger.x == 0 && finger.y == 0 ? finger : CGPointMake(finger.x, finger.y - moved);
        if (markOf(field, there, &mark) && mark.y + mark.h > limit) {
            AXUIElementPerformAction(field, CFSTR("AXScrollToVisible"));        // web pages know it
            usleep(80000);
            OskBox whole;
            const bool scrolls = boxOf(field, &whole) && whole.h > 80 && whole.y < limit - 40;       // a page of text follows its insertion point when one types
            if (!scrolls && markOf(field, there, &mark) && mark.y + mark.h > limit) answer = OskRoomNone;
        }
    }
    const int i = kept(window);
    if (answer == OskRoomNone && i >= 0) undo(i);
    log("room: the window went up by %.0f and is lower by %.0f%s", was.y - now.y, was.h - now.h, answer == OskRoomNone ? "; not enough, so the keyboard goes to the top" : "");
    CFRelease(window);
    if (answer == OskRoomNone) none();
}
void baldurRoomBack(void (*log)(const char *, ...)) {
    unsigned n = 0;
    for (int i = 0; i < 4; ++i) if (gMoved[i].window) undo(i), ++n;
    if (n) log("room: %u window%s back", n, n > 1 ? "s" : "");
}
void baldurRoomTest(pid_t pid, CGRect keyboard, double top, void (*log)(const char *, ...)) {
    AXUIElementRef app = AXUIElementCreateApplication(pid);
    CFTypeRef window = NULL;
    AXUIElementSetMessagingTimeout(app, 0.6f);
    const AXError error = AXUIElementCopyAttributeValue(app, kAXFocusedWindowAttribute, &window);
    if (error == kAXErrorSuccess) {
        AXUIElementRef one = (AXUIElementRef)window;
        OskBox was = {0}, now = {0};
        const OskRoom answer = room(one, ^bool(OskBox *m) {
            if (!boxOf(one, m)) return false;
            m->y += m->h - 40;
            m->h = 20;
            return true;
        }, keyboard.origin.y, top, &was, &now);
        log("room test: answer %d, window %.0f..%.0f, now %.0f..%.0f, keyboard from %.0f", answer, was.y, was.y + was.h, now.y, now.y + now.h, keyboard.origin.y);
        CFRelease(window);
    } else log("room test: no window (%d)", error);
    CFRelease(app);
}
