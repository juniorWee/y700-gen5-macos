// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The keys of the tablet's own on-screen keyboard: where they are and what the fingers on them mean. No system calls (tests/osk_keys.c).
// The arrangement and the symbols are those of the iPad mini's keyboard (26 keys) and of the iPhone's nine-key Pinyin keyboard, measured in
// iPadOS 27. All lengths are in "iPad points", 1/163 inch: the view multiplies them with the display's points per iPad point, so the keys have
// the same size under the finger at every display setting.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef enum {
    OskText, OskNine, OskSpace, OskReturn, OskDelete, OskArrow, OskEscape, OskTab, OskCopy, OskPaste,      // these send something
    OskModifier,                                                                                         // code: an OskMod
    OskPage, OskGlobe, OskLayout, OskFloat, OskLift, OskDismiss, OskSplit, OskChoose, OskRetype, OskMore,     // these change the keyboard
    OskCandidates, OskList,                                                                              // areas that scroll
} OskKind;
typedef enum { OskShift, OskControl, OskOption, OskCommand, OskMods } OskMod;
typedef enum { OskLetters, OskNumbers, OskSymbols } OskPageName;

typedef struct { double x, y, w, h; } OskRect;
typedef struct {
    OskRect r;
    uint8_t kind;
    bool bar;                       // in the row above the keys
    uint16_t code;                  // OskNine: the digit; OskModifier: OskMod; OskPage: OskPageName; else the virtual key code
    const char *label, *flick;      // flick: the small symbol, typed by a swipe down on the key
} OskKey;
typedef struct {
    bool chinese, nine, composing;
    OskPageName page;
    bool floating;                  // 26 keys, as a block
    bool lifts;                     // docked: there is a key for the way in which the text stays visible (BaldurLift.h)
} OskMode;
typedef struct {
    OskKey key[64];
    int count, keys;                // the first keys are the keys; the row above comes last, because it changes while fingers are down
    double width, height;
    OskRect grip;                   // the middle of it: a block (nine keys, or floating) is moved by the strip at its lower edge, which also has
                                    // a corner at each end that changes its size; docked, it is in the row above the keys and changes the height
    bool block;
} OskBoard;
typedef enum { OskNoHandle, OskMoves, OskHeight, OskLeftCorner, OskRightCorner } OskHandle;

enum { OskMargin = 6, OskGap = 9, OskLineGap = 8, OskLine = 66, OskBar = 56, OskBottom = 7, OskGripRoom = 22, OskCorner = 64, OskNineWidth = 520, OskFloatWidth = 760 };

static inline double osk_height(bool block) { return OskBar + 4 * OskLine - OskLineGap + OskBottom + (block ? OskGripRoom : 0); }

static inline void osk_put(OskBoard *b, double x, double line, double w, double lines, uint8_t kind, uint16_t code, const char *label, const char *flick) {
    b->key[b->count++] = (OskKey){{x, OskBar + line * OskLine, w, lines * OskLine - OskLineGap}, kind, false, code, label, flick};
}

typedef struct { const char *main[26], *flick[26]; } OskPlane;      // 10 keys, 9 keys, 7 keys
static const OskPlane OskPlanes[2][2] = {{
    {{"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "a", "s", "d", "f", "g", "h", "j", "k", "l", "z", "x", "c", "v", "b", "n", "m"},
     {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "@", "#", "$", "&", "*", "(", ")", "'", "\"", "%", "-", "+", "=", "/", ";", ":"}},
    {{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "@", "#", "$", "&", "*", "(", ")", "'", "\"", "%", "-", "+", "=", "/", ";", ":"},
     {"`", "±", "×", "÷", "≠", "≈", "°", "•", "–", "—", "€", "£", "¥", "_", "^", "[", "]", "{", "}", "§", "|", "~", "…", "\\", "<", ">"}},
}, {
    {{"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "a", "s", "d", "f", "g", "h", "j", "k", "l", "z", "x", "c", "v", "b", "n", "m"},
     {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "@", "#", "¥", "/", "（", "）", "“", "”", "’", "%", "-", "～", "…", "、", "；", "："}},
    {{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "@", "#", "¥", "/", "（", "）", "“", "”", "’", "%", "-", "～", "…", "、", "；", "："},
     {"^", "_", "|", "\\", "<", ">", "{", "}", ",", ".", "&", "$", "€", "*", "【", "】", "「", "」", "•", "`", "——", "+", "=", "·", "《", "》"}},
}};
static const char *const OskNineLabels[10] = {"", "", "ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ"};

static inline void osk_bar(OskBoard *b, OskMode m) {
    const double left = OskMargin, right = b->width - OskMargin;
#define OSK_BAR(x_, w_, kind_, code_, label_) b->key[b->count++] = (OskKey){{x_, 7, w_, OskBar - 14}, kind_, true, code_, label_, NULL}
    if (m.composing) {
        b->key[b->count++] = (OskKey){{left, 0, right - left - 60, OskBar}, OskCandidates, true, 0, NULL, NULL};
        OSK_BAR(right - 54, 54, OskMore, 0, NULL);
        return;
    }
    const bool few = m.nine || (!m.floating && b->width < 1000);    // no room for all; the space bar moves the cursor up and down as well
    const bool lifts = m.lifts && !b->block && !few;
    const double w = m.nine ? (right - left) / 11 : fmin(62, (right - left) / 13.5);
    double x = left;
    const struct { uint8_t kind; uint16_t code; const char *label; } first[] = {{OskEscape, 0x35, "esc"}, {OskTab, 0x30, NULL},
        {OskModifier, OskControl, NULL}, {OskModifier, OskOption, NULL}, {OskModifier, OskCommand, NULL}, {OskCopy, 0x08, NULL}, {OskPaste, 0x09, NULL}};
    for (int i = 0; i < 7; ++i, x += w) OSK_BAR(x, w, first[i].kind, first[i].code, first[i].label);
    static const uint16_t arrow[] = {0x7b, 0x7d, 0x7e, 0x7c};       // left, down, up, right
    const double free = x;
    x = m.nine ? x : right - ((few ? 4.4 : 6.4) + lifts) * w;
    if (!b->block && x - free > 60) b->grip = (OskRect){fmax(free + 6, b->width / 2 - 80), 0, 0, OskBar - OskLineGap / 2};
    if (b->grip.w == 0 && b->grip.h > 0) b->grip.w = fmin(x - 6 - b->grip.x, 160);
    for (int i = 0; i < 4; ++i) {
        if (few && (i == 1 || i == 2)) continue;
        OSK_BAR(x, w, OskArrow, arrow[i], NULL);
        x += w;
    }
    if (lifts) OSK_BAR(right - 3 * w, w, OskLift, 0, NULL);
    if (m.nine) OSK_BAR(right - 2 * w, w, OskLayout, 0, NULL);
    else OSK_BAR(right - 2 * w, w, OskFloat, 0, NULL);
    if (m.nine) OSK_BAR(right - w, w, OskDismiss, 0, NULL);
    else OSK_BAR(right - w, w, OskLayout, 0, NULL);
#undef OSK_BAR
}

static inline void osk_nine(OskBoard *b, OskMode m) {
    const double side = 86, x1 = OskMargin + side + OskGap, w = (b->width - 2 * OskMargin - 2 * side - 4 * OskGap) / 3, x4 = b->width - OskMargin - side;
    const bool digits = m.page != OskLetters;
    osk_put(b, OskMargin, 0, side, 3, OskList, 0, NULL, NULL);
    static const char *const number[10] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    for (int i = 0; i < 9; ++i) {
        const double x = x1 + (i % 3) * (w + OskGap);
        if (digits) osk_put(b, x, i / 3, w, 1, OskText, 0, number[i + 1], NULL);
        else if (i) osk_put(b, x, i / 3, w, 1, OskNine, i + 1, OskNineLabels[i + 1], number[i + 1]);
        else osk_put(b, x, 0, w, 1, OskSplit, 0, "分词", "1");
    }
    osk_put(b, x4, 0, side, 1, OskDelete, 0x33, NULL, NULL);
    if (digits) osk_put(b, x4, 1, side, 1, OskText, 0, ".", NULL);
    else osk_put(b, x4, 1, side, 1, OskRetype, 0, "重输", NULL);
    osk_put(b, x4, 2, side, 2, OskReturn, 0x24, NULL, NULL);
    osk_put(b, OskMargin, 3, side, 1, OskPage, digits ? OskLetters : OskNumbers, digits ? "拼音" : "123", NULL);
    if (digits) osk_put(b, x1, 3, w, 1, OskGlobe, 0, "中/英", NULL);
    else osk_put(b, x1, 3, w, 1, OskChoose, 0, "选拼音", NULL);
    if (digits) {
        osk_put(b, x1 + w + OskGap, 3, w, 1, OskText, 0, "0", NULL);
        osk_put(b, x1 + 2 * (w + OskGap), 3, w, 1, OskSpace, 0x31, NULL, NULL);
    } else {
        osk_put(b, x1 + w + OskGap, 3, w * 1.3, 1, OskSpace, 0x31, NULL, NULL);
        osk_put(b, x1 + 2 * w + 2 * OskGap + w * 0.3, 3, w * 0.7, 1, OskGlobe, 0, "中/英", NULL);
    }
}

static inline void osk_layout(OskBoard *b, OskMode m, double width) {       // width: of a docked one; a block has its own
    const bool block = m.nine || m.floating;
    if (block) width = m.nine ? OskNineWidth : OskFloatWidth;
    *b = (OskBoard){.width = width, .height = osk_height(block), .block = block};
    if (block) b->grip = (OskRect){OskCorner, b->height - OskGripRoom, width - 2 * OskCorner, OskGripRoom};
    if (m.nine) {
        osk_nine(b, m);
        b->keys = b->count;
        osk_bar(b, m);
        return;
    }
    const double pitch = (width - 2 * OskMargin + OskGap) / 11.25, w = pitch - OskGap, right = width - OskMargin;
    const OskPlane *p = &OskPlanes[m.chinese][m.page != OskLetters];
    static const struct { int first, keys; double inset; } line[3] = {{0, 10, 0}, {10, 9, 0.4}, {19, 7, 1}};
    double x = OskMargin;
    for (int l = 0; l < 3; ++l) {
        x = OskMargin + line[l].inset * pitch;
        for (int i = line[l].first; i < line[l].first + line[l].keys; ++i, x += pitch) {
            const char *main = m.page == OskSymbols ? p->flick[i] : p->main[i];
            osk_put(b, x, l, w, 1, OskText, 0, main, m.page == OskSymbols ? NULL : p->flick[i]);
        }
        if (l == 0) osk_put(b, x, 0, right - x, 1, OskDelete, 0x33, NULL, NULL);
        if (l == 1) osk_put(b, x, 1, right - x, 1, OskReturn, 0x24, NULL, NULL);
    }
    osk_put(b, x, 2, w, 1, OskText, 0, m.chinese ? "，" : ",", m.chinese ? "！" : "!");
    osk_put(b, x + pitch, 2, w, 1, OskText, 0, m.chinese ? "。" : ".", m.chinese ? "？" : "?");
    x += 2 * pitch;
    const bool letters = m.page == OskLetters;
    const char *other = m.page == OskSymbols ? "123" : "#+=", *page = letters ? "123" : m.chinese ? "拼音" : "ABC";
    for (int i = 0; i < 2; ++i) {
        const double at = i ? x : OskMargin, wide = i ? right - x : w;
        if (letters) osk_put(b, at, 2, wide, 1, OskModifier, OskShift, NULL, NULL);
        else osk_put(b, at, 2, wide, 1, OskPage, m.page == OskSymbols ? OskNumbers : OskSymbols, other, NULL);
    }
    const double small = 1.2 * pitch - OskGap, large = 1.45 * pitch - OskGap;
    osk_put(b, OskMargin, 3, small, 1, OskPage, letters ? OskNumbers : OskLetters, page, NULL);
    osk_put(b, OskMargin + small + OskGap, 3, small, 1, OskGlobe, 0, NULL, NULL);
    x = OskMargin + 2 * (small + OskGap);
    osk_put(b, x, 3, right - 2 * (large + OskGap) - x, 1, OskSpace, 0x31, NULL, NULL);
    osk_put(b, right - 2 * large - OskGap, 3, large, 1, OskPage, letters ? OskNumbers : OskLetters, page, NULL);
    osk_put(b, right - large, 3, large, 1, OskDismiss, 0, NULL, NULL);
    b->keys = b->count;
    osk_bar(b, m);
}

static inline double osk_outside(OskRect r, double x, double y) {       // how far a point is from a rectangle, 0 inside
    const double dx = fmax(fmax(r.x - x, x - r.x - r.w), 0), dy = fmax(fmax(r.y - y, y - r.y - r.h), 0);
    return hypot(dx, dy);
}
static inline OskHandle osk_handle(const OskBoard *b, double x, double y) {
    if (x < 0 || y < 0 || x >= b->width || y >= b->height) return OskNoHandle;
    if (!b->block) return b->grip.w > 0 && !osk_outside(b->grip, x, y) ? OskHeight : OskNoHandle;
    if (y <= b->height - OskGripRoom) return OskNoHandle;
    return x < OskCorner ? OskLeftCorner : x > b->width - OskCorner ? OskRightCorner : OskMoves;
}
// The nearest key: the gaps belong to their neighbours, so that no tap falls between two. Bar and keys do not mix.
static inline int osk_key_at(const OskBoard *b, double x, double y) {
    int best = -1;
    double least = 60;
    if (x < 0 || y < 0 || x >= b->width || y >= b->height) return -1;
    if (osk_handle(b, x, y)) return -1;
    for (int i = 0; i < b->count; ++i) {
        const double away = b->key[i].bar == (y < OskBar - OskLineGap / 2) ? osk_outside(b->key[i].r, x, y) : 1e9;
        if (away < least) least = away, best = i;
    }
    return best;
}

// ---------------------------------------------------------------- modifiers

// Held with one finger while another types; or tapped, then it counts for the next key; or tapped twice, then it stays until the next tap.
typedef struct { bool on, locked, used; unsigned fingers; double since; } OskSticky;
typedef void (*OskModChanged)(void *context, OskMod m, bool on);        // for the ones other programs want to see go down and up

static inline unsigned osk_mods(const OskSticky s[OskMods]) {
    unsigned mask = 0;
    for (int m = 0; m < OskMods; ++m) mask |= s[m].on ? 1u << m : 0;
    return mask;
}
static inline void osk_mod_off(OskSticky s[OskMods], int m, OskModChanged changed, void *context) {
    if (!s[m].on) return;
    s[m].on = s[m].locked = s[m].used = false;
    if (changed) changed(context, (OskMod)m, false);
}
static inline void osk_mod_down(OskSticky s[OskMods], int m, double now, OskModChanged changed, void *context) {
    ++s[m].fingers;
    if (!s[m].on) {
        s[m].on = true;
        s[m].since = now;
        if (changed) changed(context, (OskMod)m, true);
    } else if (s[m].fingers == 1 && !s[m].locked && !s[m].used && now - s[m].since < 0.4) {
        s[m].locked = true;
        s[m].on = false;                // pressed twice for macOS, too: it counts them (Control twice for Dictation; yzddmr6 292fbec)
        if (changed) changed(context, (OskMod)m, false);
        s[m].on = true;
        if (changed) changed(context, (OskMod)m, true);
    }
    else if (s[m].fingers == 1) osk_mod_off(s, m, changed, context);
}
static inline void osk_mod_up(OskSticky s[OskMods], int m, double now, OskModChanged changed, void *context) {
    if (s[m].fingers) --s[m].fingers;
    if (!s[m].fingers && s[m].on && !s[m].locked && (s[m].used || now - s[m].since > 0.5)) osk_mod_off(s, m, changed, context);
}
static inline void osk_mods_spent(OskSticky s[OskMods], OskModChanged changed, void *context) {     // a key was sent with them
    for (int m = 0; m < OskMods; ++m) {
        if (!s[m].on || s[m].locked) continue;
        if (s[m].fingers) s[m].used = true;
        else osk_mod_off(s, m, changed, context);
    }
}

// ---------------------------------------------------------------- fingers

// A key is typed when the finger leaves it, or when the next finger comes down: two thumbs overlap, and the order is that of the presses.
enum { OskFingers = 11 };           // ten touches and the mouse
typedef enum { OskPressed, OskReleased, OskTyped, OskTypedFlick, OskFlickChanged } OskEvent;
typedef void (*OskHandler)(void *context, int finger, int key, OskEvent event);
typedef struct {
    bool down, live, armed, flick;  // live: still going to type something; armed: the finger has not slid off
    int key;
    double x, y;
    unsigned long order;
} OskFinger;
typedef struct {
    OskFinger finger[OskFingers];
    unsigned long presses;
    OskHandler handler;
    void *context;
} OskHand;

static inline bool osk_types(const OskKey *k) { return k->kind == OskText || k->kind == OskNine; }

static inline void osk_type(OskHand *h, int f) {
    OskFinger *c = &h->finger[f];
    if (!c->live) return;
    c->live = false;
    if (c->armed) h->handler(h->context, f, c->key, c->flick ? OskTypedFlick : OskTyped);
}
static inline void osk_flush(OskHand *h) {        // the fingers that are still down type now, oldest first
    for (;;) {
        int oldest = -1;
        for (int i = 0; i < OskFingers; ++i)
            if (h->finger[i].live && (oldest < 0 || h->finger[i].order < h->finger[oldest].order)) oldest = i;
        if (oldest < 0) return;
        osk_type(h, oldest);
    }
}
static inline int osk_press(OskHand *h, const OskBoard *b, int f, double x, double y) {
    osk_flush(h);                   // may change the page: only then look which key it is
    const int key = osk_key_at(b, x, y);
    if (key < 0) return key;
    h->finger[f] = (OskFinger){true, true, true, false, key, x, y, ++h->presses};
    h->handler(h->context, f, key, OskPressed);
    return key;
}
static inline void osk_move(OskHand *h, const OskBoard *b, int f, double x, double y) {
    OskFinger *c = &h->finger[f];
    if (!c->down || !c->live) return;
    const OskKey *k = &b->key[c->key];
    const double dx = x - c->x, dy = y - c->y;
    if (k->flick) {
        const bool flick = c->flick ? dy > 9 : dy > 15 && dy > fabs(dx);
        if (flick != c->flick) {
            c->flick = flick;
            h->handler(h->context, f, c->key, OskFlickChanged);
        }
        if (flick) return;
    }
    const double away = osk_outside(k->r, x, y);
    if (osk_types(k)) {                     // slid to the next key, as on iOS
        const int next = away > 7 ? osk_key_at(b, x, y) : c->key;
        if (next < 0 || next == c->key || !osk_types(&b->key[next])) return;
        h->handler(h->context, f, c->key, OskReleased);
        c->key = next;
        c->x = x;
        c->y = y;
        h->handler(h->context, f, next, OskPressed);
    } else if (k->kind != OskModifier && k->kind != OskDelete && k->kind != OskArrow && c->armed != (away < 24)) {
        c->armed = !c->armed;               // slid off: nothing happens; those three have acted already and stay held
        h->handler(h->context, f, c->key, c->armed ? OskPressed : OskReleased);
    }
}
static inline void osk_lift(OskHand *h, int f, bool cancelled) {
    OskFinger *c = &h->finger[f];
    if (!c->down) return;
    c->down = false;
    if (cancelled) c->live = false;
    if (c->armed) h->handler(h->context, f, c->key, OskReleased);
    osk_type(h, f);
}

// ---------------------------------------------------------------- characters

// The key and Shift of a US keyboard for an ASCII character; false: it has to be sent as text.
static inline bool osk_ascii(uint32_t c, uint16_t *code, bool *shift) {
    static const char plain[] = "`1234567890-=[]\\;',./ abcdefghijklmnopqrstuvwxyz", upper[] = "~!@#$%^&*()_+{}|:\"<>?\1ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static const uint8_t codes[] = {0x32, 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1a, 0x1c, 0x19, 0x1d, 0x1b, 0x18, 0x21, 0x1e, 0x2a, 0x29, 0x27, 0x2b,
        0x2f, 0x2c, 0x31, 0x00, 0x0b, 0x08, 0x02, 0x0e, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25, 0x2e, 0x2d, 0x1f, 0x23, 0x0c, 0x0f, 0x01, 0x11, 0x20,
        0x09, 0x0d, 0x07, 0x10, 0x06};
    _Static_assert(sizeof plain == sizeof upper && sizeof plain == sizeof codes + 1, "one code for each character");
    if (c < 0x20 || c > 0x7e) return false;
    const char *at = strchr(plain, (int)c);
    *shift = !at;
    if (!at) at = plain + (strchr(upper, (int)c) - upper);
    *code = codes[at - plain];
    return true;
}
