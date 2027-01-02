// SPDX-License-Identifier: BSD-2-Clause-Patent
// The lid that this tablet does not have. BaldurScreen.cpp says when it is closed: dark by the power key or a cover. Told in the way a MacBook's
// lid sensor does it: IOPMrootDomain passes it on (AppleClamshellState), powerd asks the window server, and that takes the built-in display out of the desktop.
//   The trap: the same message lets the root domain put the whole system to sleep (shouldSleepOnClamshellClosed), and here macOS shall go on. So before every
//   closing the root domain hears kIOPMDisableClamshell, the drivers' way of saying "a closed lid is no reason to sleep". The messages keep their order (one
//   queue). What it made of that is told: AppleClamshellCausesSleep has to be No, and if it is not, the lid is opened again.
//   baldur-lid=<n>, sysctl debug.baldur_lid: 0 off (default): macOS never hears of a lid. 1: closed only while macOS has a monitor. 2: always; without a monitor
//   macOS itself only takes note, its display stays on and is drawn for nobody. Y700.app hears the same message and puts the display to sleep
//   (package/BaldurDesktop/menu/LidRest.h), and macOS then locks as the owner has set it.
//   baldur-cover=<n>, sysctl debug.baldur_cover: 0 off (default), 1: a cover with a magnet makes the panel dark and lights it (BaldurScreen.cpp)
#include <IOKit/pwr_mgt/RootDomain.h>
#include <pexpert/pexpert.h>
#include "BaldurPlatform.h"
#include "BaldurSwitch.h"

namespace {
uint32_t gOn, gTimes;
struct sysctl_oid gOid, gCoverOid, gStateOid;

// sysctl debug.baldur_screen: whether the panel is lit, and if not, who made it dark. To read, for everybody.
int stateSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    const char *state = baldur_screen_state();
    return SYSCTL_OUT(request, state, strlen(state) + 1);
}

int lidSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gOn, 0, 2, &wanted, &changed);
    if (error || !changed) return error;
    gOn = wanted;
    baldur_screen_lid(wanted);
    return 0;
}

int coverSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, baldur_screen_cover_wanted(), 0, 1, &wanted, &changed);
    if (!error && changed) baldur_screen_cover_switch(wanted);
    return error;
}

bool says(IOPMrootDomain *root, const char *key, bool what)
{
    OSObject *value = root->copyProperty(key);
    const bool same = value == (what ? kOSBooleanTrue : kOSBooleanFalse);
    OSSafeReleaseNULL(value);
    return same;
}
}  // namespace

extern "C" void baldur_lid_tell(bool closed)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    if (!root) return;
    if (closed) (void)root->receivePowerNotification(kIOPMDisableClamshell);
    (void)root->receivePowerNotification(closed ? kIOPMClamshellClosed : kIOPMClamshellOpened);
    bool taken = false;
    for (int i = 0; i < 50 && !(taken = says(root, kAppleClamshellStateKey, closed)); ++i) IOSleep(2);
    const bool sleeps = closed && taken && !says(root, kAppleClamshellCausesSleepKey, false);
    if (sleeps) (void)root->receivePowerNotification(kIOPMClamshellOpened);
    if (++gTimes <= 40 || sleeps) BP_LOG("lid: %s, macOS %s%s", closed ? "closed" : "open", taken ? "knows" : "has not answered yet", sleeps ? ", but would sleep: opened again" : "");
}

void baldur_platform_lid(void)
{
    (void)PE_parse_boot_argn("baldur-lid", &gOn, sizeof gOn);
    if (gOn > 2) gOn = 0;
    baldur_switch::publish(gOid, "baldur_lid", lidSysctl, "Dark by the power key is a closed lid: 0 off, 1 with a monitor, 2 always", baldur_switch::Who::Screen);
    uint32_t cover = 0;
    (void)PE_parse_boot_argn("baldur-cover", &cover, sizeof cover);
    baldur_switch::publish(gCoverOid, "baldur_cover", coverSysctl, "A cover with a magnet makes the panel dark and lights it: 0 off, 1 on", baldur_switch::Who::Screen);
    baldur_screen_cover_switch(cover != 0);
    baldur_switch::publishText(gStateOid, "baldur_screen", stateSysctl, "the panel: lit, or dark and by whom");
    baldur_screen_lid(gOn);
}
