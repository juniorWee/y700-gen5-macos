// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The other way to keep what is being typed into visible (the first one: BaldurRoom.h): the whole picture goes up by the keyboard's height, as on
// a phone, and its top rows are cut off. The keyboard is no window then: it draws itself into memory, the display driver shows that below macOS's
// picture and hands over the fingers that are on it (docs/baldur-keyboard.md). Main thread only.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include "PanelLiftMessage.h"       // package/BaldurGopDisplay

// ---------------------------------------------------------------- numbers (tests/osk_lift.c). points: of the desktop; rows: of the display

enum { OskLiftMargin = 24, OskLiftSeen = 10 };      // points above a field when the picture stops for it, and what is enough while it stands

static inline uint32_t osk_lift_rows(double points, double scale, uint32_t most) {     // a keyboard's height: the next whole step
    const uint32_t rows = (uint32_t)ceil(points * scale / kBaldurLiftStep - 1e-6) * kBaldurLiftStep;
    return rows < most ? rows : most;
}
// How far up the picture goes, in points, for a keyboard `keys` high on a desktop `high`: all the way, unless what is being typed into, from `top` to
// `bottom`, would be cut off (the address bar of a browser). now: how far up it is already; it stays where it is while that can be seen. Below 0: it is not.
static inline double osk_lift_points(double top, double bottom, double high, double keys, double now) {
    const double seen = high - keys;
    if (now >= 0 && now <= keys && top - OskLiftSeen >= now && bottom + OskLiftSeen <= now + seen) return now;
    double up = fmin(keys, top - OskLiftMargin);
    up = fmax(up, bottom + OskLiftSeen - seen);         // of something higher than the room the lower end: there the text goes on
    return fmin(fmax(up, 0), keys);
}
static inline uint32_t osk_lift_shift(double points, double scale, uint32_t keys) {     // the last whole step before it
    const double rows = floor(points * scale / kBaldurLiftStep + 1e-6) * kBaldurLiftStep;
    return rows <= 0 ? 0 : rows >= keys ? keys : (uint32_t)rows;
}
// The steps of rows that lie between two heights on the keyboard, one bit each: 64 are more than half of any display here.
static inline uint64_t osk_lift_bands(double top, double bottom, double scale, uint32_t keys) {
    const int all = (int)(keys / kBaldurLiftStep), first = (int)fmax(floor(top * scale / kBaldurLiftStep), 0),
              end = (int)fmin(ceil(bottom * scale / kBaldurLiftStep), all);
    if (first >= end || all > 64) return 0;
    const uint64_t below = end == 64 ? ~0ull : (1ull << end) - 1;
    return below & ~((1ull << first) - 1);
}
static inline bool osk_lift_run(uint64_t *bands, uint32_t *first, uint32_t *rows) {     // the next ones that belong together, taken out
    if (!*bands) return false;
    const int at = __builtin_ctzll(*bands);
    const uint64_t from = ~(*bands >> at);
    const int n = from ? __builtin_ctzll(from) : 64;
    *bands &= n == 64 ? 0 : ~(((1ull << n) - 1) << at);
    *first = (uint32_t)at * kBaldurLiftStep;
    *rows = (uint32_t)n * kBaldurLiftStep;
    return true;
}

// ---------------------------------------------------------------- the display driver

// Whether it can be done now: this kernel, a display that is not scaled and not turned, on which the desktop with the menu bar is.
bool baldurLiftReady(struct BaldurLiftReady *ready);
// fingers: one report of those on the keyboard, on the main thread; at is 0..32767 over the glass (osk_contacts).
void baldurLiftPrepare(void (*log)(const char *, ...), void (*fingers)(const uint8_t *report, long bytes));
bool baldurLiftOpen(void);                          // early: the driver remembers the last picture from then on, so that it can move it at once
bool baldurLiftGive(struct BaldurLiftMessage m, const void *rows);      // magic is filled in here. false: it is not shown, and no part of it
void baldurLiftDown(void);                          // the picture goes back, whatever has happened
void baldurLiftClose(void);                         // the same at once, and another program can have the driver
