// SPDX-License-Identifier: BSD-2-Clause-Patent
//   xcrun clang -Wall -Wextra -I package/BaldurDesktop/osk package/BaldurDesktop/tests/osk_focus.c -o /tmp/osk_focus && /tmp/osk_focus
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "BaldurOskFocus.h"

static const uint8_t *report(int slot, bool down, double u, double v, bool second) {
    static uint8_t r[OskReportBytes];
    memset(r, 0, sizeof r);
    r[0] = 1;
    uint8_t *p = r + 1 + 6 * slot;
    const unsigned x = (unsigned)(u * OskScale), y = (unsigned)(v * OskScale);
    p[0] = down ? 7 : 4; p[1] = (uint8_t)(slot + 1); p[2] = (uint8_t)x; p[3] = (uint8_t)(x >> 8); p[4] = (uint8_t)y; p[5] = (uint8_t)(y >> 8);
    if (second) { r[1 + 6 * 5] = 7; r[2 + 6 * 5] = 6; }
    return r;
}
int main(void) {
    OskTouch t = {0};
    assert(osk_touch(&t, report(0, false, 0, 0, false), OskReportBytes) == OskTouchNothing);
    assert(osk_touch(&t, report(0, true, 0.2, 0.7, false), 12) == OskTouchNothing);              // short
    assert(osk_touch(&t, report(0, true, 0.2, 0.7, false), OskReportBytes) == OskTouchDown);
    assert(fabs(t.x - 0.2) < 0.001 && fabs(t.y - 0.7) < 0.001);
    assert(osk_touch(&t, report(0, true, 0.205, 0.7, false), OskReportBytes) == OskTouchNothing);
    assert(osk_touch(&t, report(0, false, 0.205, 0.7, false), OskReportBytes) == OskTouchTap);
    assert(osk_touch(&t, report(3, true, 0.2, 0.7, false), OskReportBytes) == OskTouchDown);     // a drag
    osk_touch(&t, report(3, true, 0.2, 0.5, false), OskReportBytes);
    assert(osk_touch(&t, report(3, false, 0.2, 0.5, false), OskReportBytes) == OskTouchOther);
    osk_touch(&t, report(0, true, 0.2, 0.7, false), OskReportBytes);                             // two fingers
    osk_touch(&t, report(0, true, 0.2, 0.7, true), OskReportBytes);
    assert(osk_touch(&t, report(0, false, 0.2, 0.7, false), OskReportBytes) == OskTouchOther);

    for (int angle = -90; angle < 360; angle += 90) {        // four quarter turns lead back, corners stay corners
        double x = 0.2, y = 0.7;
        for (int i = 0; i < 4; ++i) osk_to_desktop(angle, x, y, &x, &y);
        assert(fabs(x - 0.2) < 1e-9 && fabs(y - 0.7) < 1e-9);
    }
    //                     text  inside changed last  shown ours
    assert(osk_focus((OskFocus){true, true, false, false, false, false}) == OskShow);     // tapped again after closing it
    assert(osk_focus((OskFocus){true, false, true, false, false, false}) == OskShow);     // a button opened a search field
    assert(osk_focus((OskFocus){true, false, false, true, false, false}) == OskKeep);     // tapped elsewhere, the old field keeps focus
    assert(osk_focus((OskFocus){true, true, true, true, true, true}) == OskKeep);
    assert(osk_focus((OskFocus){false, false, true, false, true, true}) == OskKeep);      // too early
    assert(osk_focus((OskFocus){false, false, true, true, true, true}) == OskHide);
    assert(osk_focus((OskFocus){false, false, true, true, true, false}) == OskKeep);      // the user opened it from the menu
    puts("all passed");
}
