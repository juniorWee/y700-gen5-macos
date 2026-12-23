// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portrait and landscape: who turns what (PanelHold.cpp, tests/panel_hold.cpp). No kernel headers.
//
// Three angles, all "which edge of the panel": 0 top, 90 left, 180 bottom, 270 right.
//   held     the edge that is up, as the accelerometer says (BaldurSensorsTurn.h)
//   turn     what this driver does to every picture (PanelTurn.h): the picture's top edge lies on that edge. 90 or 270, never 0 or 180
//   desktop  what macOS does before (CGDisplayRotation, clockwise): WindowServer draws the desktop turned into the same landscape picture
// The desktop's top edge lies on the edge turn + desktop. It is right when that is the edge that is up.
//
// So upright needs macOS: 952 x 1520 points instead of 1520 x 952, every window laid out again. Half a turn never does: this driver turns the
// picture over at once, as it always has. Exactly one of the two is needed for any change, because turn is never 0 or 180.
#pragma once
#include <stdint.h>

namespace baldur_hold {

constexpr uint32_t kUnknown = ~0u;
constexpr bool isAngle(uint32_t a) {return a < 360 && a % 90 == 0;}

// The edge the desktop's top lies on.
constexpr uint32_t shown(uint32_t turn, uint32_t desktop) {return (turn + desktop) % 360;}
// What the driver has to turn by; 0: that cannot make it right, macOS has to turn the desktop.
constexpr uint32_t turnFor(uint32_t held, uint32_t desktop)
{
    const uint32_t turn = (held + 360 - desktop) % 360;
    return isAngle(held) && isAngle(desktop) && turn % 180 == 90 ? turn : 0;
}
// What macOS has to turn by while the driver stays as it is; the angle it has already when that is not needed.
constexpr uint32_t desktopFor(uint32_t held, uint32_t turn, uint32_t desktop)
{
    return isAngle(held) && turn % 180 == 90 && !turnFor(held, desktop) ? (held + 360 - turn) % 360 : desktop;
}

// A point of the upright panel (or one the driver has turned) on the desktop: PanelTurn.h's point() with half a turn as well.
constexpr void point(uint32_t angle, int32_t width, int32_t height, int32_t &x, int32_t &y)
{
    const int32_t px = x, py = y;
    if (angle == 90) x = height - 1 - py, y = px;
    else if (angle == 180) x = width - 1 - px, y = height - 1 - py;
    else if (angle == 270) x = py, y = width - 1 - px;
}

}  // namespace baldur_hold

#if defined(KERNEL) || defined(BALDUR_HOLD_API)
class IOService;
class OSDictionary;
extern "C" {
bool baldur_panel_portrait(void);                       // boot argument baldur-portrait
void baldur_panel_held(uint32_t held);                  // from the accelerometer, when it has changed
uint32_t baldur_panel_shown(void);                      // turn + desktop: for what does not go through WindowServer's own turning (the pen)
uint32_t baldur_panel_desktop(void);                    // what macOS has turned the desktop by
void baldur_panel_hold_publish(IOService *service);     // the service whose properties the tools read and set; nullptr: the values have changed
bool baldur_panel_hold_told(OSDictionary *wishes);      // from that service's setProperties; true: it was for this file
}
#endif
