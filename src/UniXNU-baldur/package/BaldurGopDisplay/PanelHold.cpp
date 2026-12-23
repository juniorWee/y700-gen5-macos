// SPDX-License-Identifier: BSD-2-Clause-Patent
// How the tablet is held, in four directions, for the driver's own turn (PanelTurn.cpp) and for baldur-rotated, which has WindowServer turn the
// desktop (package/BaldurDesktop/rotate). PanelHold.h has the arithmetic. With macOS's desktop unturned everything here comes to what it was
// before: left or right edge up turns the picture over, upright changes nothing.
//
// Boot argument baldur-portrait: 0 or absent, nothing of this; 1, the sensor tells four directions and the tools may turn the desktop. Whether
// they do is the owner's choice in the menu (PortraitAllowed of org.baldur.rotated).
//
// Properties of the AppleARMBacklight service, which the menu talks to already:
//   BaldurPortrait     yes: this is there               BaldurHeld   the edge that is up; missing until the sensor has said it
//   BaldurTurn         the driver's turn                BaldurFollows   yes: the direction is not locked (set as BaldurTurnBySensor)
//   BaldurDesktop      set by baldur-rotated after every turn of the desktop, and read back
//   BaldurHeldAs       for tests, set only: 0, 90, 180 or 270 as if the tablet were held so, 360: as it is
// A change is told to whoever has asked for the service's general interest messages.
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include "PanelHold.h"

extern "C" uint32_t baldur_panel_turn(void);            // PanelTurn.cpp
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor);

namespace {

using baldur_hold::kUnknown;
uint32_t gPortrait = kUnknown, gSensed = kUnknown, gAs = kUnknown, gDesktop, gTold;
bool gFollows = true;
IOService *gService;

uint32_t held()
{
    const uint32_t as = __atomic_load_n(&gAs, __ATOMIC_ACQUIRE);
    return as != kUnknown ? as : __atomic_load_n(&gSensed, __ATOMIC_ACQUIRE);
}

// The half turn, if that is what is missing. Only when something has changed: a picture turned over by hand stays so until then.
void settle(const char *why)
{
    // Turning takes half a second, and the sensor and baldur-rotated can both be here: whoever comes back last has to have seen the newest values.
    for (uint32_t up = held(), desktop = baldur_panel_desktop(), rounds = 0; rounds < 4; ++rounds) {
        const uint32_t turn = baldur_hold::turnFor(up, desktop);
        if (up == kUnknown || !__atomic_load_n(&gFollows, __ATOMIC_ACQUIRE)) return;
        if (++gTold <= 60) IOLog("BALDUR Hold: %s: edge %u is up, macOS turns by %u, the driver by %u%s\n", why, up, desktop, baldur_panel_turn(),
                                 turn ? turn == baldur_panel_turn() ? ", right" : ", to be turned over" : ", macOS would have to turn");
        if (turn) baldur_panel_turn_request(turn, true);
        const uint32_t was = up, before = desktop;
        up = held(), desktop = baldur_panel_desktop();
        if (up == was && desktop == before) return;
    }
}

}  // namespace

extern "C" bool baldur_panel_portrait(void)
{
    uint32_t value = __atomic_load_n(&gPortrait, __ATOMIC_ACQUIRE);
    if (value == kUnknown) {
        value = 0;
        (void)PE_parse_boot_argn("baldur-portrait", &value, sizeof value);
        if (!baldur_panel_turn()) value = 0;            // baldur-rotate=0: the display is upright itself, a turn of the desktop makes it landscape
        __atomic_store_n(&gPortrait, value, __ATOMIC_RELEASE);
    }
    return value == 1;
}

extern "C" uint32_t baldur_panel_desktop(void) {return __atomic_load_n(&gDesktop, __ATOMIC_ACQUIRE);}
extern "C" uint32_t baldur_panel_shown(void) {return baldur_hold::shown(baldur_panel_turn(), baldur_panel_desktop());}

extern "C" void baldur_panel_held(uint32_t edge)
{
    if (!baldur_hold::isAngle(edge)) return;
    __atomic_store_n(&gSensed, edge, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gAs, __ATOMIC_ACQUIRE) != kUnknown) return;
    settle("the sensor");
    baldur_panel_hold_publish(nullptr);
}

extern "C" void baldur_panel_hold_publish(IOService *service)
{
    if (!baldur_panel_portrait()) return;
    if (service) {
        service->setProperty("BaldurPortrait", true);
        __atomic_store_n(&gService, service, __ATOMIC_RELEASE);         // never freed
    } else if (!(service = __atomic_load_n(&gService, __ATOMIC_ACQUIRE))) {
        return;
    }
    if (const uint32_t up = held(); up != kUnknown) service->setProperty("BaldurHeld", up, 32);
    else service->removeProperty("BaldurHeld");                         // after a test, with the tablet lying flat since the start
    service->setProperty("BaldurTurn", baldur_panel_turn(), 32);
    service->setProperty("BaldurDesktop", baldur_panel_desktop(), 32);
    service->setProperty("BaldurFollows", __atomic_load_n(&gFollows, __ATOMIC_ACQUIRE));
    (void)service->messageClients(kIOMessageServicePropertyChange);
}

// What this file adds to the service's setProperties. The lock is kept here and not in PanelTurn.cpp, which knows half turns only.
extern "C" bool baldur_panel_hold_told(OSDictionary *wishes)
{
    if (!baldur_panel_portrait()) return false;
    if (OSBoolean *follows = OSDynamicCast(OSBoolean, wishes->getObject("BaldurTurnBySensor"))) {
        const bool now = follows->isTrue(), before = __atomic_exchange_n(&gFollows, now, __ATOMIC_ACQ_REL);
        if (now && !before) settle("unlocked");
        baldur_panel_hold_publish(nullptr);
        return true;
    }
    if (OSNumber *desktop = OSDynamicCast(OSNumber, wishes->getObject("BaldurDesktop"))) {
        const uint32_t angle = desktop->unsigned32BitValue();
        if (baldur_hold::isAngle(angle) && __atomic_exchange_n(&gDesktop, angle, __ATOMIC_ACQ_REL) != angle) settle("baldur-rotated");
        baldur_panel_hold_publish(nullptr);
        return true;
    }
    if (OSNumber *as = OSDynamicCast(OSNumber, wishes->getObject("BaldurHeldAs"))) {
        const uint32_t angle = as->unsigned32BitValue();
        __atomic_store_n(&gAs, baldur_hold::isAngle(angle) ? angle : kUnknown, __ATOMIC_RELEASE);
        settle("a test");
        baldur_panel_hold_publish(nullptr);
        return true;
    }
    return false;
}
