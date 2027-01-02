// SPDX-License-Identifier: BSD-2-Clause-Patent
// Whether the panel is lit. Four sides decide: macOS (its display sleep: brightness 0), the power key, a cover with a magnet, and Y700.app when nobody
// has used the tablet for a while. The panel is lit only while all want it. While it is dark the CPU clusters rest and touches do not reach macOS. macOS itself keeps running: this board has
// no system sleep yet, and downloads, music and Wi-Fi go on.
//   A short press of the power key   dark <-> lit, at once and without macOS; the screen lock is macOS's own business
//   Nobody was there for a while     Y700.app's doing, because macOS locks the screen after its own display sleep, and the owner may only have looked
//                                    away: a touch or the key lights it again. After five more minutes the app lets macOS's display sleep, too (IdleRest.h)
//   macOS turned the display off     the key or a touch wakes it: the key thread sends macOS a press of its power key too short to mean more
//   macOS turned the display on      somebody is there (a key of a keyboard, a mouse): lit, whoever had made it dark, unless a cover lies on it
//   A cover (switch baldur-cover)    on the glass: dark, and touches count for nothing. Taken off: lit, whoever had made it dark, as a Mac's lid does it.
//                                    The sensor hub says where the magnet is (package/BaldurSensors). Only a cover that was seen off and then on counts: a
//                                    sensor that says "near" from the start on has no say. The power key lights the panel under a cover too.
//
// The lid (switch baldur-lid, BaldurLid.cpp). Dark by the key while macOS has a monitor is a Mac with a closed lid: macOS takes the tablet's display out of
// the desktop, and the windows and the pointer go to the monitor. Then macOS turning this display off or on is the lid's doing and says nothing about
// anybody being there; the monitor's own pictures say that. A monitor that is pulled opens the lid, or macOS would have no display at all, and the
// tablet stays dark, because the key had made it dark.
#include "BaldurPlatform.h"

extern "C" {
void baldur_backlight_lit(bool on) __attribute__((weak_import));        // package/BaldurBacklight
bool baldur_panel_lit(bool on) __attribute__((weak_import));            // package/BaldurGopDisplay: false: it shows nothing yet and says so below
void baldur_screen_shows(void);
void baldur_cpu_rest(bool on) __attribute__((weak_import));             // package/BaldurPower
void baldur_idle_panel(void) __attribute__((weak_import));              // package/BaldurIdle: looks at baldur_screen_lit again
void baldur_ring_panel(void) __attribute__((weak_import));              // package/BaldurRing: dark with the panel
bool baldur_backlight_power(bool on);                                   // called by package/BaldurGopDisplay for macOS
void baldur_lid_tell(bool closed) __attribute__((weak_import));         // BaldurLid.cpp: tells macOS
}

namespace {
constexpr uint32_t kMacDark = 1u << 0, kKeyDark = 1u << 1, kIdleDark = 1u << 2, kCoverDark = 1u << 3, kLeftDark = 1u << 4;
// Closed, not a display sleep: by somebody, or by itself after nobody was there for long (baldur_screen_left). Only the key or the cover opens it.
constexpr uint32_t kByHand = kKeyDark | kCoverDark | kLeftDark;
enum Cover : uint32_t {NoCover, CoverUnknown, CoverOff, CoverOn};       // NoCover: the switch is off, nobody asks for the sensor
volatile uint32_t gCover;
volatile uint32_t gDark, gWake, gAsks;
const char *volatile gWho;
// Only for the one thread that follows():
bool gIsDark;
uint32_t gTold;

constexpr uint32_t kLidSwitch = 1u << 0, kMonitor = 1u << 1, kMonitorBlack = 1u << 2;      // Black: macOS turned the monitor off
constexpr uint32_t kLidAlone = 1u << 3;                                 // a closed lid also without a monitor: macOS puts its display to sleep
constexpr uint64_t kLidOpensMs = 10000;                                 // so long after it opened the display's coming on is still its doing
volatile uint32_t gLid, gLidAsks;
volatile bool gLidClosed;
volatile uint64_t gLidOpened;

// One of the threads tells macOS, in the right order, and looks again before it leaves: as change() does it.
void lid()
{
    if (__atomic_fetch_add(&gLidAsks, 1u, __ATOMIC_ACQ_REL)) return;
    uint32_t asks;
    do {
        asks = __atomic_load_n(&gLidAsks, __ATOMIC_ACQUIRE);
        const uint32_t l = __atomic_load_n(&gLid, __ATOMIC_ACQUIRE);
        const bool closed = (l & kLidSwitch) && (l & (kMonitor | kLidAlone)) && (__atomic_load_n(&gDark, __ATOMIC_ACQUIRE) & kByHand);
        if (closed == __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE)) continue;
        if (!closed) __atomic_store_n(&gLidOpened, baldur_platform_ms(), __ATOMIC_RELEASE);
        __atomic_store_n(&gLidClosed, closed, __ATOMIC_RELEASE);
        if (baldur_lid_tell) baldur_lid_tell(closed);
    } while (!__atomic_compare_exchange_n(&gLidAsks, &asks, 0u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
}
void lidIs(uint32_t set, uint32_t clear)
{
    uint32_t before = __atomic_load_n(&gLid, __ATOMIC_ACQUIRE);
    while (!__atomic_compare_exchange_n(&gLid, &before, (before & ~clear) | set, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    lid();
}
bool lidsDoing()                                                        // macOS turned this display on, and nobody is meant by it
{
    if (__atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE)) return true;
    const uint64_t opened = __atomic_load_n(&gLidOpened, __ATOMIC_ACQUIRE);
    return opened && baldur_platform_ms() - opened < kLidOpensMs;
}

void follow(bool dark)
{
    gIsDark = dark;
    if (baldur_cpu_rest) baldur_cpu_rest(dark);
    if (baldur_idle_panel) baldur_idle_panel();
    if (dark && baldur_backlight_lit) baldur_backlight_lit(false);           // the light goes out before the picture and comes after it
    const bool shows = !baldur_panel_lit || baldur_panel_lit(!dark);
    if (!dark && shows) baldur_screen_shows();
    if (++gTold <= 40) BP_LOG("screen: %s by %s", dark ? "off" : "on", __atomic_load_n(&gWho, __ATOMIC_ACQUIRE));
}

// The key's thread, the touch screen's and macOS's come here, also at the same moment. One of them makes everything follow, and looks again before it
// leaves; the others only leave their wish. So the light, the panel and the processors always end as the last wish says, and nobody waits.
void screen(uint32_t set, uint32_t clear, const char *who)
{
    uint32_t before = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE), after;
    do after = (before & ~clear) | set;
    while (!__atomic_compare_exchange_n(&gDark, &before, after, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    if (!before == !after) return;
    __atomic_store_n(&gWho, who, __ATOMIC_RELEASE);
    if (__atomic_fetch_add(&gAsks, 1u, __ATOMIC_ACQ_REL)) return;
    uint32_t asks;
    do {
        asks = __atomic_load_n(&gAsks, __ATOMIC_ACQUIRE);
        const bool dark = !baldur_screen_lit();
        if (dark != gIsDark) follow(dark);
    } while (!__atomic_compare_exchange_n(&gAsks, &asks, 0u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
}
void change(uint32_t set, uint32_t clear, const char *who)
{
    screen(set, clear, who);                                            // first: a press is dark at once
    lid();
}
}  // namespace

bool baldur_backlight_power(bool on)
{
    if (on) change(0, lidsDoing() ? kMacDark : kMacDark | kKeyDark | kLeftDark | kIdleDark, "macOS");
    else change(kMacDark, 0, "macOS");
    return true;
}

// The panel has a picture: at once, or by its own thread when it has been asleep. Somebody may have made it dark again meanwhile.
void baldur_screen_shows(void)
{
    if (!baldur_backlight_lit) return;
    for (bool lit = baldur_screen_lit(), now;; lit = now) {
        baldur_backlight_lit(lit);
        if ((now = baldur_screen_lit()) == lit) return;
    }
}

bool baldur_screen_lit(void) {return !__atomic_load_n(&gDark, __ATOMIC_ACQUIRE);}

// For debug.baldur_screen: macOS itself does not know that the key or Y700.app made it dark.
const char *baldur_screen_state(void)
{
    const uint32_t dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    return !dark ? "lit" : dark & kCoverDark ? "dark by the cover" : dark & kKeyDark ? "dark by the power key" : dark & kLeftDark ? "closed by itself, nobody was there" : dark & kMacDark ? "dark by macOS" : "dark, nobody was there";
}

// Nobody has been there for a while, or macOS turned its displays off. The power key alone says nothing about a monitor: work goes on there.
extern "C" bool baldur_screen_nobody(void)
{
    const uint32_t l = __atomic_load_n(&gLid, __ATOMIC_ACQUIRE), dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    const bool atMonitor = __atomic_load_n(&gLidClosed, __ATOMIC_ACQUIRE) && (l & kMonitor);     // the tablet's display is off because of the lid
    return (dark & kIdleDark) || (atMonitor ? (l & kMonitorBlack) != 0 : (dark & kMacDark) != 0);
}

// From package/BaldurDp: macOS has a monitor or lost it, and turned it off (a black picture) or shows something again.
extern "C" void baldur_screen_monitor(bool there) {there ? lidIs(kMonitor, kMonitorBlack) : lidIs(0, kMonitor | kMonitorBlack);}
extern "C" void baldur_screen_monitor_black(bool black)
{
    if (black != bool(__atomic_load_n(&gLid, __ATOMIC_ACQUIRE) & kMonitorBlack)) black ? lidIs(kMonitorBlack, 0) : lidIs(0, kMonitorBlack);
}
void baldur_screen_lid(uint32_t level)
{
    const uint32_t bits = level >= 2 ? kLidSwitch | kLidAlone : level ? uint32_t(kLidSwitch) : 0u;
    lidIs(bits, (kLidSwitch | kLidAlone) & ~bits);
}

// true: the touch is macOS's. false: it is not, and one on a display that macOS turned off wakes it.
bool baldur_screen_touch(void)
{
    const uint32_t dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    if (dark & kByHand) return false;
    if (dark) __atomic_store_n(&gWake, 1u, __ATOMIC_RELEASE);                // also so that macOS counts it as somebody being there
    if (dark & kIdleDark) change(0, kIdleDark | kLeftDark, "a touch");   // kLeftDark: it may close in this very moment
    return !dark;
}

bool baldur_platform_screen_wake_asked(void) {return __atomic_exchange_n(&gWake, 0u, __ATOMIC_ACQ_REL) != 0;}

// A short press of the power key. true: macOS has to hear about it, because it thinks that nobody is there.
bool baldur_platform_screen_key(void)
{
    const uint32_t dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    const bool nobody = baldur_screen_nobody();
    if (dark) change(0, kByHand | kIdleDark, "the power key");
    else change(kKeyDark, 0, "the power key");
    return nobody;
}

void baldur_platform_screen_on(void) {change(0, kByHand | kIdleDark, "the power key");}

// Closed by hand, whatever macOS thinks; opened by hand, and macOS hears of somebody being there when it had turned its display off meanwhile.
bool baldur_screen_closed(void) {return __atomic_load_n(&gDark, __ATOMIC_ACQUIRE) & kByHand;}
void baldur_screen_open(const char *who)
{
    const bool nobody = baldur_screen_nobody();
    change(0, kByHand | kIdleDark, who);
    if (nobody) __atomic_store_n(&gWake, 1u, __ATOMIC_RELEASE);
}

// The cover. The switch and the sensors' thread may come at the same moment; after its last word an off switch leaves nothing dark.
bool baldur_screen_cover_wanted(void) {return __atomic_load_n(&gCover, __ATOMIC_ACQUIRE) != NoCover;}
void baldur_screen_cover_switch(bool on)
{
    uint32_t off = NoCover;
    if (on) {
        (void)__atomic_compare_exchange_n(&gCover, &off, uint32_t(CoverUnknown), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        return;
    }
    __atomic_store_n(&gCover, uint32_t(NoCover), __ATOMIC_RELEASE);
    change(0, kCoverDark, "the cover's switch");
}
void baldur_screen_cover(bool near)
{
    uint32_t before = __atomic_load_n(&gCover, __ATOMIC_ACQUIRE);
    do if (before == NoCover) return;
    while (!__atomic_compare_exchange_n(&gCover, &before, uint32_t(near ? CoverOn : CoverOff), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    if (near && before == CoverOff) {
        change(kCoverDark, 0, "the cover");
        if (!baldur_screen_cover_wanted()) change(0, kCoverDark, "the cover's switch");
    } else if (!near && before == CoverOn) {
        baldur_screen_open("the cover");
    }
}

extern "C" void baldur_screen_idle(bool dark)
{
    if (dark) change(kIdleDark, 0, "Y700.app: nobody there");
    else change(0, kIdleDark | kLeftDark, "Y700.app");                  // a keyboard or a mouse: somebody is there
}

// Still nobody, for so long that the tablet closes as by its key, and then sleeps like a closed one (package/BaldurIdle). False: somebody came meanwhile.
extern "C" bool baldur_screen_left(void)
{
    uint32_t dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    do if (!(dark & kIdleDark)) return false;
    while (!__atomic_compare_exchange_n(&gDark, &dark, dark | kLeftDark, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    lid();                                                              // dark it is already
    return true;
}
