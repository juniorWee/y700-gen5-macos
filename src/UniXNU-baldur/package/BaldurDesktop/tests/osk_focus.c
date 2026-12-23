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
    {                                                        // CGDisplayConfiguration.h: 90 is clockwise, "what was the physical top is now the right side"
        double x, y;
        osk_to_desktop(90, 0.3, 0, &x, &y);
        assert(fabs(x - 1) < 1e-9 && fabs(y - 0.3) < 1e-9);
        osk_to_desktop(270, 0.3, 0, &x, &y);
        assert(fabs(x) < 1e-9 && fabs(y - 0.7) < 1e-9);
    }
    OskContact c[OskSlots];
    assert(!osk_contacts(c, report(2, true, 0.2, 0.7, false), 12));
    assert(osk_contacts(c, report(2, true, 0.2, 0.7, false), OskReportBytes) && c[2].down && !c[2].taken && !c[1].down && fabs(c[2].x - 0.2) < 0.001 && fabs(c[2].y - 0.7) < 0.001);
    uint8_t one[OskReportBytes];
    memcpy(one, report(2, true, 0.2, 0.7, false), sizeof one);
    one[1 + 6 * 2] = 0x03;                                                                 // a palm
    assert(osk_contacts(c, one, sizeof one) && !c[2].down && c[2].taken);
    one[1 + 6 * 2] = 0x0f;                                                                 // cancelled
    assert(osk_contacts(c, one, sizeof one) && !c[2].down && c[2].taken);
    one[1 + 6 * 2] = 0x04;                                                                 // lifted
    assert(osk_contacts(c, one, sizeof one) && !c[2].down && !c[2].taken);

    //                     text  inside last  shown ours
    assert(osk_focus((OskFocus){true, true, false, false, false}) == OskShow);     // also when tapped again after closing it
    assert(osk_focus((OskFocus){true, false, true, false, false}) == OskKeep);     // tapped elsewhere: the old field keeps the focus, or a search field took it
    assert(osk_focus((OskFocus){true, true, true, true, true}) == OskKeep);
    assert(osk_focus((OskFocus){false, false, false, true, true}) == OskKeep);     // too early
    assert(osk_focus((OskFocus){false, false, true, true, true}) == OskHide);
    assert(osk_focus((OskFocus){false, false, true, true, false}) == OskKeep);     // the user opened it from the menu
    puts("all passed");
}
