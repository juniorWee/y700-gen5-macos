// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of who may switch the panel off and on: BaldurScreen.cpp and package/BaldurGopDisplay/MacDisplayPower.cpp with the power key's
// rules (PowerKey.h), as BaldurButtons.cpp and NativeLegacyDisplay.cpp use them. scripts/run-host-tests.sh BaldurPlatform/screen
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <thread>
#include "BaldurPlatform.h"
#include "PowerKey.h"

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

extern "C" {
void sheng_display_standby_notify(bool off);
void native_legacy_power_transition(bool on);
void baldur_screen_idle(bool dark);
bool baldur_screen_left(void);
void baldur_screen_monitor(bool there);
void baldur_screen_monitor_black(bool black);
bool baldur_screen_nobody(void);
}
uint64_t testLater;
static bool gLight = true, gRest, gPanelLitBefore = true;
static unsigned gLightCalls;
extern "C" void baldur_backlight_lit(bool on) {gLight = on, ++gLightCalls;}
static void (*gMeanwhile)();                                // what another thread does just now
extern "C" void baldur_cpu_rest(bool on)
{
    gRest = on;
    if (void (*other)() = gMeanwhile) gMeanwhile = nullptr, other();
}
extern "C" void baldur_idle_panel(void) {}
// The panel: once it has slept it needs a moment before it shows pictures, and says so.
static bool gPanelAsleep, gPanelLit = true, gLightFirst;
extern "C" void baldur_screen_shows(void);
extern "C" bool baldur_panel_lit(bool on)
{
    if (!on && gLight) gLightFirst = true;                  // dark: the light has to be off before
    gPanelLit = gPanelLitBefore = on;
    return !gPanelAsleep;
}
static void panelWakes() {gPanelAsleep = false, baldur_screen_shows();}

// macOS as run 16 of 2026-12-27 showed it: after a while without anybody it puts its display to sleep with one black picture and says nothing
// else; it wakes from any key it is sent, with a new picture.
struct Mac {
    bool asleep = false;
    unsigned keysSeen = 0;
    void idle() {if (!asleep) asleep = true, sheng_display_standby_notify(true);}
    void key()
    {
        ++keysSeen;
        if (asleep) asleep = false, sheng_display_standby_notify(false);
    }
} mac;

// macOS and the lid: with a monitor it takes the tablet's display out of the desktop, and that display goes black like in a display sleep. Open again it comes
// back a moment later (lidSettles).
static struct {bool closed; unsigned told;} macLid;
extern "C" void baldur_lid_tell(bool closed) {CHECK(closed != macLid.closed); macLid.closed = closed, ++macLid.told;}
static void lidSettles() {sheng_display_standby_notify(macLid.closed);}

// The key thread of BaldurButtons.cpp, 20 ms a look.
static baldur_buttons::PowerKey power;
static uint64_t now = 1000;
static bool sent;
static void look(bool down)
{
    using Act = baldur_buttons::PowerKey::Act;
    now += 20;
    const Act act = power.update(down, now);
    if (act == Act::Long) baldur_platform_screen_on();
    if ((act == Act::Short && baldur_platform_screen_key()) || baldur_platform_screen_wake_asked()) power.tap(now);
    if (power.reported() != sent) {
        sent = power.reported();
        if (sent) mac.key();
    }
}
static void press()
{
    for (int i = 0; i < 6; ++i) look(true);
    for (int i = 0; i < 20; ++i) look(false);
}
static bool says(const char *what) {return !std::strcmp(baldur_screen_state(), what);}
static bool shows() {CHECK(gLight == baldur_screen_lit() && gRest == !gLight); return gLight && !mac.asleep;}

int main()
{
    // A panel that has slept: the light waits for its picture, and stays off when somebody has made it dark again meanwhile.
    press();
    CHECK(!gLight && !gPanelLit && !gLightFirst);
    gPanelAsleep = true;
    press();
    CHECK(!gLight && gPanelLit && baldur_screen_lit());
    panelWakes();
    CHECK(gLight);
    press();
    gPanelAsleep = true;
    press(), press();
    CHECK(!gLight && !gPanelLit);
    panelWakes();
    CHECK(!gLight);
    press();
    CHECK(gLight && shows());

    // The key alone: dark and lit again, and macOS hears nothing of it.
    press(); CHECK(!gLight && !mac.asleep && says("dark by the power key"));
    press(); CHECK(shows() && mac.keysSeen == 0 && says("lit"));

    // macOS's own display sleep: the light goes with it, and one press brings both back.
    mac.idle(); CHECK(!gLight && says("dark by macOS"));
    press(); CHECK(shows() && mac.keysSeen == 1);

    // The user's case: off by the key, minutes later macOS sleeps too, then one press.
    press(); mac.idle(); CHECK(!gLight);
    press(); CHECK(shows() && mac.keysSeen == 2);

    // A touch wakes it too, and that touch is not macOS's.
    mac.idle(); CHECK(!baldur_screen_touch());
    look(false); CHECK(shows() && baldur_screen_touch());

    // Off by the key: a touch does nothing. A keyboard wakes macOS, and with it the panel.
    press(); mac.idle(); CHECK(!baldur_screen_touch());
    for (int i = 0; i < 5; ++i) look(false);
    CHECK(!gLight && mac.asleep);
    mac.key(); CHECK(shows());
    press(); press(); CHECK(shows());

    // Nobody there (Y700.app), then macOS as well: one press.
    baldur_screen_idle(true); CHECK(!gLight && !mac.asleep && says("dark, nobody was there"));
    mac.idle(); press(); CHECK(shows());
    baldur_screen_idle(false); CHECK(shows());

    // Told twice, or both ways that macOS has: the light is switched once.
    const unsigned before = gLightCalls;
    sheng_display_standby_notify(true); native_legacy_power_transition(false); sheng_display_standby_notify(true);
    CHECK(gLightCalls == before + 1 && !gLight);
    native_legacy_power_transition(true); sheng_display_standby_notify(false);
    CHECK(gLightCalls == before + 2 && shows());

    // Two threads at once: macOS's display goes to sleep in the moment of a press or of a touch, and the other way round. The last word counts,
    // for the light, the panel and the processors alike.
    press(); press(); CHECK(shows());
    gMeanwhile = [] {sheng_display_standby_notify(false);};
    sheng_display_standby_notify(true);
    CHECK(baldur_screen_lit() && gLight && gPanelLit && !gRest);
    gMeanwhile = [] {(void)baldur_platform_screen_key(), sheng_display_standby_notify(false), (void)baldur_platform_screen_key();};
    sheng_display_standby_notify(true);
    CHECK(!baldur_screen_lit() && !gLight && !gPanelLit && gRest);
    gMeanwhile = [] {(void)baldur_platform_screen_key();};
    (void)baldur_platform_screen_key();
    CHECK(!baldur_screen_lit() && !gLight && !gPanelLit && gRest);
    (void)baldur_platform_screen_key();
    CHECK(shows() && gPanelLit);

    // The lid. Without the switch, or without a monitor, macOS never hears of one.
    const unsigned keys = mac.keysSeen;
    baldur_screen_monitor(true); press(); press(); CHECK(!macLid.told && shows());
    baldur_screen_monitor(false); baldur_screen_lid(1); press(); press(); CHECK(!macLid.told && shows());
    // With both: dark by the key is closed. The tablet's display goes black by that, and still somebody is there.
    baldur_screen_monitor(true); CHECK(!macLid.told);
    press(); CHECK(macLid.closed && !gLight && !baldur_screen_nobody());
    lidSettles(); CHECK(!gLight && !baldur_screen_nobody() && !baldur_screen_touch());
    // A program lights the tablet's display while the lid is closed: it stays dark, and closed.
    sheng_display_standby_notify(false); CHECK(!gLight && macLid.closed); lidSettles();
    // macOS's display sleep shows on the monitor now, and a key of the keyboard ends it. The tablet has no part in it.
    baldur_screen_monitor_black(true); CHECK(baldur_screen_nobody());
    baldur_screen_monitor_black(false); CHECK(!baldur_screen_nobody() && !gLight);
    // Nobody was there for a while: Y700.app says so, and takes it back.
    baldur_screen_idle(true); CHECK(baldur_screen_nobody()); baldur_screen_idle(false); CHECK(!baldur_screen_nobody() && !gLight && macLid.closed);
    // The next press opens it. The light comes with macOS's picture, and macOS is not sent a key, because it is awake.
    press(); CHECK(!macLid.closed && !gLight); lidSettles(); CHECK(shows() && mac.keysSeen == keys);
    // The same with the monitor asleep: now macOS needs the key.
    press(); lidSettles(); baldur_screen_monitor_black(true); press(); CHECK(!macLid.closed && mac.keysSeen == keys + 1);
    baldur_screen_monitor_black(false); lidSettles(); CHECK(shows());
    // The cable is pulled: macOS gets its display back, and the tablet stays dark, in the bag for instance. Later a keyboard lights it as ever.
    press(); lidSettles(); baldur_screen_monitor(false);
    CHECK(!macLid.closed && !gLight); lidSettles(); CHECK(!gLight && !gPanelLit && gRest);
    testLater += 11000000000ull;
    mac.idle(); CHECK(!gLight); mac.key(); CHECK(shows());
    // Plugged in while it is dark: closed at once. The switch turned off opens it.
    press(); baldur_screen_monitor(true); CHECK(macLid.closed); lidSettles();
    baldur_screen_lid(0); CHECK(!macLid.closed && !gLight); lidSettles(); CHECK(!gLight);
    press(); CHECK(shows());
    // Two threads: the monitor is pulled in the moment of a press.
    baldur_screen_lid(1);
    gMeanwhile = [] {baldur_screen_monitor(false);};
    press(); CHECK(!macLid.closed && !gLight && !gPanelLit); press(); CHECK(shows());
    baldur_screen_monitor(true), baldur_screen_monitor(false), baldur_screen_lid(0);

    // Level 2, without a monitor: a press closes the lid, macOS puts its display to sleep, and the next press opens it and wakes macOS.
    baldur_screen_lid(2); CHECK(!macLid.closed && shows());
    const unsigned seen = mac.keysSeen;
    press(); CHECK(macLid.closed && !gLight && !baldur_screen_nobody()); lidSettles(); CHECK(baldur_screen_nobody() && gRest);
    // A message lights macOS's display for a moment, nobody opened anything: dark.
    sheng_display_standby_notify(false); CHECK(!gLight && macLid.closed); lidSettles();
    press(); CHECK(!macLid.closed && !gLight && mac.keysSeen == seen + 1); lidSettles(); CHECK(shows());
    // Open again before macOS has turned anything off: it needs no key.
    press(); press(); CHECK(!macLid.closed && shows() && mac.keysSeen == seen + 1);
    // A monitor comes and goes while it is closed: closed all the time, and the monitor counts for "nobody there" only while it is there.
    press(); lidSettles(); const unsigned told = macLid.told;
    baldur_screen_monitor(true); CHECK(macLid.closed && !baldur_screen_nobody()); baldur_screen_monitor(false);
    CHECK(macLid.closed && macLid.told == told && baldur_screen_nobody() && !gLight);
    // Back to level 1 and off: open, and still dark, as the key left it.
    baldur_screen_lid(1); CHECK(!macLid.closed && !gLight); lidSettles(); CHECK(!gLight);
    press(); CHECK(shows()); baldur_screen_lid(0);

    // The key ends a sleep of the tablet (package/BaldurIdle), which sees it before the key's thread does: open, and macOS hears of it if it had turned its display off.
    CHECK(!baldur_screen_closed());
    press(); CHECK(baldur_screen_closed());
    {const unsigned heard = mac.keysSeen; baldur_screen_open("the power key"); for (int i = 0; i < 5; ++i) look(false); CHECK(shows() && !baldur_screen_closed() && mac.keysSeen == heard);}
    press(); mac.idle(); baldur_screen_open("the power key"); for (int i = 0; i < 5; ++i) look(false); CHECK(shows());
    mac.idle(); CHECK(!baldur_screen_closed()); press(); CHECK(shows());

    // Nobody was there for long: it closes by itself, and then it is as closed as by the key. Not when somebody came back before.
    baldur_screen_lid(2);
    CHECK(!baldur_screen_left() && shows() && !baldur_screen_closed());
    baldur_screen_idle(true); CHECK(!baldur_screen_closed() && !macLid.closed);
    CHECK(baldur_screen_left() && baldur_screen_closed() && macLid.closed && !gLight && says("closed by itself, nobody was there"));
    CHECK(baldur_screen_left() && !baldur_screen_touch() && !gLight);                       // asked again: nothing new; a touch in the bag: nothing
    lidSettles(); sheng_display_standby_notify(false); CHECK(!gLight && macLid.closed); lidSettles();       // a message does not open it
    {const unsigned heard = mac.keysSeen; press(); lidSettles(); CHECK(shows() && !baldur_screen_closed() && !macLid.closed && mac.keysSeen == heard + 1);}
    baldur_screen_idle(true); CHECK(baldur_screen_left()); baldur_screen_idle(false); lidSettles(); CHECK(shows() && !baldur_screen_closed());     // a mouse
    baldur_screen_idle(true); CHECK(!baldur_screen_touch()); CHECK(!baldur_screen_left()); for (int i = 0; i < 5; ++i) look(false); CHECK(shows());
    baldur_screen_idle(true); CHECK(baldur_screen_left()); baldur_screen_open("the power key"); lidSettles(); CHECK(!baldur_screen_closed() && gLight);
    for (int i = 0; i < 5; ++i) look(false);
    CHECK(shows()); baldur_screen_lid(0); mac.idle(); CHECK(!baldur_screen_left()); mac.key(); CHECK(shows());                // macOS's own display sleep is none
    testLater += 11000000000ull;                            // longer ago than the lid's own ten seconds
    baldur_screen_idle(true); CHECK(baldur_screen_left()); mac.idle(); mac.key(); CHECK(shows() && !baldur_screen_closed());       // without the lid macOS's own light opens it, as after the key

    // The cover. Without its switch nobody asks for the sensor, and what it says counts for nothing.
    testLater += 11000000000ull;
    CHECK(!baldur_screen_cover_wanted());
    baldur_screen_cover(false), baldur_screen_cover(true); CHECK(shows());
    baldur_screen_cover_switch(true); CHECK(baldur_screen_cover_wanted() && shows());
    // "Near" before it was ever far: a sensor the wrong way round, or one that sticks. It must not take the panel away.
    baldur_screen_cover(true); baldur_screen_cover(true); CHECK(shows());
    // On and off, and told twice.
    const unsigned untold = mac.keysSeen;
    baldur_screen_cover(false); CHECK(shows());
    baldur_screen_cover(true); CHECK(!gLight && !gPanelLit && gRest && says("dark by the cover") && !baldur_screen_touch());
    baldur_screen_cover(true); CHECK(!gLight);
    for (int i = 0; i < 5; ++i) look(false);
    CHECK(!gLight);
    baldur_screen_cover(false); for (int i = 0; i < 5; ++i) look(false);
    CHECK(shows() && mac.keysSeen == untold);               // macOS was awake: it hears nothing
    // macOS goes to sleep under the cover, and a key of a keyboard in the bag wakes it: the panel stays dark. Taken off: both are there, macOS by one key.
    baldur_screen_cover(true); mac.idle(); mac.key(); CHECK(!gLight && !mac.asleep);
    mac.idle(); const unsigned asleep = mac.keysSeen;
    baldur_screen_cover(false); for (int i = 0; i < 5; ++i) look(false);
    CHECK(shows() && mac.keysSeen == asleep + 1);
    // Dark by the key or by Y700.app first, then the cover on and off: lit, as with a Mac's lid.
    press(); baldur_screen_cover(true); baldur_screen_cover(false); CHECK(shows());
    baldur_screen_idle(true); baldur_screen_cover(true); baldur_screen_cover(false); for (int i = 0; i < 5; ++i) look(false);
    CHECK(shows());
    // The power key has the last word: it lights the panel under the cover, and makes it dark again. Taken off it is lit.
    baldur_screen_cover(true); press(); CHECK(shows()); baldur_screen_cover(true); CHECK(shows());
    press(); CHECK(!gLight && says("dark by the power key")); baldur_screen_cover(false); CHECK(shows());
    baldur_screen_cover(true); CHECK(!gLight); baldur_platform_screen_on(); CHECK(shows()); baldur_screen_cover(false); CHECK(shows());
    // The switch turned off under the cover: lit, and also when the sensor speaks in the same moment.
    baldur_screen_cover(true); baldur_screen_cover_switch(false); CHECK(shows() && !baldur_screen_cover_wanted());
    baldur_screen_cover(true); CHECK(shows());
    baldur_screen_cover_switch(true); baldur_screen_cover(false);
    gMeanwhile = [] {baldur_screen_cover_switch(false);};
    baldur_screen_cover(true); CHECK(shows() && gPanelLit && !gRest);
    // The same with two real threads, for the moments in between: whoever comes first, an off switch leaves the panel lit.
    static std::atomic<unsigned> round{0}, done{0};
    constexpr unsigned kRounds = 200000;
    std::thread other([] {
        for (unsigned i = 1; i <= kRounds; ++i) {
            while (round.load(std::memory_order_acquire) != i) {}
            for (volatile unsigned wait = i % 64; wait; wait = wait - 1) {}
            baldur_screen_cover_switch(false);
            done.store(i, std::memory_order_release);
        }
    });
    for (unsigned i = 1; i <= kRounds; ++i) {
        baldur_screen_cover_switch(true), baldur_screen_cover(false);
        round.store(i, std::memory_order_release);
        baldur_screen_cover(true);
        while (done.load(std::memory_order_acquire) != i) {}
        CHECK(baldur_screen_lit());
    }
    other.join();
    // With a monitor and the lid's switch a cover is a closed lid like the key; the work goes on there.
    baldur_screen_cover_switch(true); baldur_screen_lid(1); baldur_screen_monitor(true); baldur_screen_cover(false);
    baldur_screen_cover(true); CHECK(macLid.closed && !gLight && !baldur_screen_nobody()); lidSettles();
    baldur_screen_cover(false); CHECK(!macLid.closed); lidSettles(); CHECK(shows());
    std::puts("screen: ok");
}
