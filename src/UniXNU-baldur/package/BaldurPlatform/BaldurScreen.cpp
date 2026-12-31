// SPDX-License-Identifier: BSD-2-Clause-Patent
// Whether the panel is lit. Three sides decide: macOS (its display sleep: brightness 0), the power key, and Y700.app when nobody has used the
// tablet for a while. The panel is lit only while all want it. While it is dark the CPU clusters rest and touches do not reach macOS. macOS itself keeps running: this board has
// no system sleep yet, and downloads, music and Wi-Fi go on.
//   A short press of the power key   dark <-> lit, at once and without macOS; the screen lock is macOS's own business
//   Nobody was there for a while     Y700.app's doing, because macOS locks the screen after its own display sleep and wants a password
//                                    typed without a keyboard; a touch or the key lights it again
//   macOS turned the display off     the key or a touch wakes it: the key thread sends macOS a press of its power key too short to mean more
#include "BaldurPlatform.h"

extern "C" {
void baldur_backlight_lit(bool on) __attribute__((weak_import));        // package/BaldurBacklight
void baldur_cpu_rest(bool on) __attribute__((weak_import));             // package/BaldurPower
void baldur_idle_panel(void) __attribute__((weak_import));              // package/BaldurIdle: looks at baldur_screen_lit again
void baldur_ring_panel(void) __attribute__((weak_import));              // package/BaldurRing: dark with the panel
bool baldur_backlight_power(bool on);                                   // called by package/BaldurGopDisplay for macOS
}

namespace {
constexpr uint32_t kMacDark = 1u << 0, kKeyDark = 1u << 1, kIdleDark = 1u << 2;
volatile uint32_t gDark, gWake;
uint32_t gTold;

void change(uint32_t set, uint32_t clear, const char *who)
{
    uint32_t before = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE), after;
    do after = (before & ~clear) | set;
    while (!__atomic_compare_exchange_n(&gDark, &before, after, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    if (!before == !after) return;
    if (baldur_cpu_rest) baldur_cpu_rest(after != 0);
    if (baldur_idle_panel) baldur_idle_panel();
    if (baldur_backlight_lit) baldur_backlight_lit(after == 0);
    if (baldur_ring_panel) baldur_ring_panel();
    if (++gTold <= 40) BP_LOG("screen: %s by %s", after ? "off" : "on", who);
}
}  // namespace

bool baldur_backlight_power(bool on)
{
    if (on) change(0, kMacDark, "macOS");
    else change(kMacDark, 0, "macOS");
    return true;
}

bool baldur_screen_lit(void) {return !__atomic_load_n(&gDark, __ATOMIC_ACQUIRE);}

// true: the touch is macOS's. false: it is not, and one on a display that macOS turned off wakes it.
bool baldur_screen_touch(void)
{
    const uint32_t dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    if (dark & kKeyDark) return false;
    if (dark) __atomic_store_n(&gWake, 1u, __ATOMIC_RELEASE);                // also so that macOS counts it as somebody being there
    if (dark & kIdleDark) change(0, kIdleDark, "a touch");
    return !dark;
}

bool baldur_platform_screen_wake_asked(void) {return __atomic_exchange_n(&gWake, 0u, __ATOMIC_ACQ_REL) != 0;}

// A short press of the power key. true: macOS has to hear about it, because it thinks that nobody is there.
bool baldur_platform_screen_key(void)
{
    const uint32_t dark = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
    if (dark) change(0, kKeyDark | kIdleDark, "the power key");
    else change(kKeyDark, 0, "the power key");
    return dark & (kMacDark | kIdleDark);
}

void baldur_platform_screen_on(void) {change(0, kKeyDark | kIdleDark, "the power key");}

extern "C" void baldur_screen_idle(bool dark)
{
    if (dark) change(kIdleDark, 0, "Y700.app: nobody there");
    else change(0, kIdleDark, "Y700.app");
}
