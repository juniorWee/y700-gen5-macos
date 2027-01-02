// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's sleep while it is dark: the glass sleeps, nothing is sent to it, and the clocks for sending stand still. Until here a dark panel only
// had its light off: the controller read a picture from memory 120 times a second and sent it to a panel that nobody could see.
//
// Down: display off, sleep in (both links, low power, between two pictures), both timing engines stopped at the end of a picture, the links' hosts
// paused and reset; then, as deep as asked for, the clocks of the links, the controller's own, the links' transmitters (PanelSenders.h),
// the generators and supplies behind all of it (PanelSource.h), and the display's whole power domain (PanelDomain.h). Up: the same backwards. The glass keeps its supplies, and its registers survive, so the picture
// comes back with "sleep out" alone. The touch controller, which is a part of it, does not: with anew() the glass starts from its reset (PanelStart.h).
//
// Registers: Linux drivers/gpu/drm/msm (registers/display/dsi.xml, + 4 as every 6G host has them; dsi_host.c; dpu_hw_intf.c), dispcc-kaanapali.c. Order: the
// same, and UniXNU-sheng package/ShengDisplayStandby.cpp (two links in video mode as here). Times: the vendor's for this panel are shorter, 65 ms after sleep in.
//
// No register is touched here but through Io, so that tests/panel_sleep.cpp can take the place of the hardware:
//   uint32_t mdp(at), void mdp(at, value); uint32_t dsi(side, at), void dsi(side, at, value); uint32_t cc(at), void cc(at, value); void us(n), ms(n)
//   uint32_t phy(side, at), void phy(side, at, value): the transmitters      bool supply(lit), bool supplied(): PanelSource.h      top, bus, gcc, room: PanelDomain.h
//   uint32_t command(bytes, length): puts them where the links can read them and returns that address      void restart(): newest picture and settings, before the engines run
//   bool anew(): the glass shall start from its reset      bool line(high): its reset line
#pragma once
#include <stdint.h>
#include "PanelDomain.h"
#include "PanelSenders.h"
#include "PanelSource.h"
#include "PanelStart.h"

namespace baldur_panel {

enum : uint32_t {                                                   // how deep
    kAwake = 0, kGlass = 1, kLinks = 2, kController = 3, kSenders = 4, kSupplies = 5, kPath = 6, kDomain = 7, kDeepest = kDomain
};

template <class Io> class PanelSleep {
public:
    explicit PanelSleep(Io &with) : io(with), senders(with), source(with), domain(with) {}
    uint32_t depth = kAwake;                                        // as it is now
    const char *failed = nullptr;                                   // the last step that did not work out, and how often any did not
    uint32_t failures = 0, sleeps = 0;
    const Domain<Io> &power() const { return domain; }              // what the last way up found, for the log

    // As the boot loader left it and we use it: both links send video, both engines run, their clocks run. Remembered, because Up goes back to exactly this.
    bool recognize()
    {
        for (uint32_t side = 0; side < 2; ++side) {
            const Link now = {io.dsi(side, kControl), io.dsi(side, kClocks), io.dsi(side, kFetch), io.dsi(side, kLanes)};
            if (now.control == ~0u || (now.control & kVideoOn) != kVideoOn || !(io.mdp(kEngines[side]) & 1)) return false;
            found[side] = now;
        }
        running = 0;
        for (uint32_t i = 0; i < kClockCount; ++i)
            if (const uint32_t now = io.cc(kClock[i].at); now != ~0u && (now & 1) && !(now >> 31)) running |= 1u << i;
        return known = (running & kNeeded) == kNeeded;
    }

    // true: the panel sleeps, at least the glass. false: it is as it was, awake.
    bool down(uint32_t wanted)
    {
        if (depth || !wanted) return depth;
        if (!known && !recognize()) return fail("not as expected");
        if (!send(kDisplayOff, true)) return back("display off", false) && (deeper(wanted), true);
        io.ms(50);
        if (!send(kSleepIn, true)) return back("sleep in", true) && (deeper(wanted), true);
        io.ms(kSettle);
        if (!enginesOff()) return back("engines still run", true) && (deeper(wanted), true);
        quiet();
        return deeper(wanted), true;
    }

    // Another depth without waking the glass, when a monitor needs the controller for example. What cannot be switched off stays on: that costs power, no more.
    // false: what the clocks live on does not come back, then nothing has changed; or only the transmitters do not, then the links stand still as before and
    // everything that a monitor needs runs. The next call asks again.
    bool deeper(uint32_t wanted)
    {
        if (!depth || !wanted) return true;
        if (wanted >= kDomain && !domain.left) {                    // only a controller that runs can say what it is set to
            if (domain.refused >= kRefusals) wanted = kPath;
            else if (depth >= kController && !deeper(kGlass)) return false;
            else if (!domain.leave()) (void)fail(domain.failed), wanted = kPath;
        }
        if (wanted < kPath && narrow) {                             // before anything reads pictures; asked of the same controller as the supplies
            if (!io.path(true)) return fail("the way to the memory");
            narrow = false;
        }
        if (wanted < kSupplies && !source.up()) return fail(source.failed);
        if (wanted < kDomain && !domain.on()) return fail(domain.failed);
        const bool sending = wanted >= kSenders || senders.on();    // before the links' clocks, which come from them
        if (!sending) (void)fail(senders.failed);
        bool still = true;
        for (uint32_t i = 0; i < kClockCount; ++i)
            if (kClock[i].depth <= wanted && kClock[i].depth > depth && !clock(i, false)) still = fail(kClock[i].name);
        for (uint32_t i = kClockCount; i-- > 0;)
            if (kClock[i].depth > wanted && kClock[i].depth <= depth && (sending || kClock[i].depth != kLinks) && !clock(i, true)) (void)fail(kClock[i].name);
        if (wanted < kController) domain.controller();
        if (wanted >= kSenders && still && !senders.off()) (void)fail(senders.failed);
        if (wanted >= kSupplies && still && !source.down()) (void)fail(source.failed);
        if (wanted >= kPath && source.isDown && !narrow) {
            narrow = true;                                          // also without an answer: then nobody knows, and the way up asks in any case
            if (!io.path(false)) (void)fail("the way to the memory");
        }
        if (wanted >= kDomain) {
            const bool alone = still && senders.isOff && source.isDown;
            if (alone && !domain.off()) (void)fail(domain.failed);
            if (!domain.isOff) wanted = kPath;
        }
        depth = sending || wanted > kLinks ? wanted : uint32_t(kLinks);
        return sending;
    }

    // true: pictures are on the glass again. false: they are not; the glass is asked again by the next call, everything else runs.
    bool up()
    {
        if (!depth) return true;
        const bool anew = senders.isOff;
        if (!deeper(kGlass)) return false;
        domain.hosts();
        if (anew) senders.align(), reset();
        for (uint32_t side = 0; side < 2; ++side) {
            io.dsi(side, kClocks, found[side].clocks);
            io.dsi(side, kLanes, found[side].lanes);
            io.dsi(side, kControl, (found[side].control & ~kVideoMode) | kEnabled | kCommandMode);
        }
        io.us(200);
        if (const char *what = wake()) {                            // once more from a reset; the glass may have heard the first one, that does no harm
            fail(what);
            reset();
            for (uint32_t side = 0; side < 2; ++side) io.dsi(side, kControl, (found[side].control & ~kVideoMode) | kEnabled | kCommandMode);
            io.us(200);
            if ((what = wake())) return fail(what);
        }
        for (uint32_t side = 0; side < 2; ++side) io.dsi(side, kControl, found[side].control & ~kEnginesOn);
        io.us(50);
        restore();
        io.restart();
        for (const uint32_t at : kEngines) io.mdp(at, 1);
        if (!settled(true)) return fail("engines do not start");
        depth = kAwake;
        return true;
    }

private:
    struct Link {uint32_t control, clocks, fetch, lanes;};
    struct Clock {uint32_t at, depth; bool voted; const char *name;};
    static constexpr uint32_t kEngines[2] = {0x18e000, 0x18f000}, kEngineStatus = 0x26c, kEngineFrames = 0xac;          // INTF 1 and 2
    static constexpr uint32_t kControl = 0x04, kFetch = 0x3c, kFetchFrom = 0x48, kFetchBytes = 0x4c, kTrigger = 0x90, kLanes = 0xac, kEvents = 0x110,
                              kReset = 0x118, kClocks = 0x11c, kStatus = 0x08;                                          // DSI
    static constexpr uint32_t kEnabled = 1, kVideoMode = 2, kCommandMode = 4, kEnginesOn = 7, kVideoOn = 3;             // kControl
    static constexpr uint32_t kLowPower = 1u << 26, kFromMemory = 1u << 28, kBroadcast = 1u << 31;                      // kFetch
    static constexpr uint32_t kSent = 1, kPictureSent = 1u << 16, kMasks = 0x02220202;                                  // kEvents: the masks stay, a 1 clears an event
    static constexpr uint32_t kDisplayOff = 0x28, kDisplayOn = 0x29, kSleepIn = 0x10, kSleepOut = 0x11;                 // MIPI DCS
    static constexpr uint32_t kRefusals = 3;                                                                            // of the domain, then it stays on
    static constexpr uint32_t kSettle = 120;                                                                            // ms, the standard's longest between the two
    // Off in this order, on backwards. voted: other hardware may keep it running, so that it does not have to stop.
    static constexpr Clock kClock[] = {
        {0x8048, kLinks, false, "byte0 intf"}, {0x8050, kLinks, false, "byte1 intf"}, {0x8044, kLinks, false, "byte0"}, {0x804c, kLinks, false, "byte1"},
        {0x8004, kLinks, false, "pixel0"}, {0x8008, kLinks, false, "pixel1"}, {0x8054, kLinks, false, "escape0"}, {0x8058, kLinks, false, "escape1"},
        {0x8040, kController, false, "vsync"}, {0x8020, kController, true, "lut"}, {0x8010, kController, true, "core"},
    };
    static constexpr uint32_t kClockCount = sizeof kClock / sizeof kClock[0], kNeeded = 1u << 10 | 1u << 2 | 1u << 3;

    Io &io;
    Senders<Io> senders;
    Source<Io> source;
    Domain<Io> domain;
    bool narrow = false;                                            // the way from the display to the memory is asked for as in the dark
    Link found[2] = {};
    uint32_t running = 0;
    bool known = false;

    bool fail(const char *what) { failed = what; ++failures; return false; }

    // The glass wakes up. What did not work out, or nullptr.
    const char *wake()
    {
        const bool anew = io.anew();
        if (anew) {
            for (const LineStep &step : kLineSteps) {
                if (!io.line(step.high)) return "reset line";
                io.ms(step.ms);
            }
            uint8_t bytes[4 + sizeof kSetup[0].bytes + 3];
            for (const SetupCommand &command : kSetup)
                if (const uint32_t length = packLong(command, bytes); !send(bytes, length, false)) return "setup";
        }
        if (!send(kSleepOut, false)) return "sleep out";
        io.ms(anew ? kSetupSettle : kSettle);
        if (!send(kDisplayOn, false)) return "display on";
        io.ms(anew ? kSetupShown : 20);
        return nullptr;
    }

    // One short command without a parameter.
    bool send(uint32_t what, bool whileVideo)
    {
        const uint8_t bytes[4] = {uint8_t(what), 0, 0x05, 0x80};                // the hosts' format: command, parameter, type, "the last one"
        return send(bytes, sizeof bytes, whileVideo);
    }

    // To both halves of the glass; the second link first, as Linux does it (dsi_manager.c).
    bool send(const uint8_t *bytes, uint32_t length, bool whileVideo)
    {
        const uint32_t from = io.command(bytes, length);
        for (uint32_t side = 0; side < 2; ++side) {
            io.dsi(side, kFetch, (io.dsi(side, kFetch) & ~kBroadcast) | kFromMemory | kLowPower);
            io.dsi(side, kControl, io.dsi(side, kControl) | kEnabled | kCommandMode);
            io.dsi(side, kEvents, (io.dsi(side, kEvents) & kMasks) | kSent | kPictureSent);
        }
        for (uint32_t i = 0; whileVideo && i < 400 && !(io.dsi(0, kEvents) & kPictureSent); ++i) io.us(100);
        for (uint32_t side = 2; side-- > 0;) {
            io.dsi(side, kFetchFrom, from);
            io.dsi(side, kFetchBytes, length);
            io.dsi(side, kTrigger, 1);
        }
        uint32_t done = 0;
        for (uint32_t i = 0; i < 160 && done != 3; ++i) {                       // 2 ms close by, 120 more without haste: a slowed picture lasts 33
            for (uint32_t side = 0; side < 2; ++side)
                if (const uint32_t events = io.dsi(side, kEvents); !(done & 1u << side) && (events & kSent)) {
                    io.dsi(side, kEvents, (events & kMasks) | kSent);
                    done |= 1u << side;
                }
            if (done != 3) i < 40 ? io.us(50) : io.ms(1);
        }
        return done == 3;
    }

    bool settled(bool on)
    {
        const uint32_t first = io.mdp(kEngines[0] + kEngineFrames);
        for (uint32_t i = 0; i < 120; ++i) {
            const uint32_t both = io.mdp(kEngines[0] + kEngineStatus) & io.mdp(kEngines[1] + kEngineStatus) & 1,
                           any = (io.mdp(kEngines[0] + kEngineStatus) | io.mdp(kEngines[1] + kEngineStatus)) & 1;
            if (on ? both && io.mdp(kEngines[0] + kEngineFrames) != first : !any) return true;
            io.ms(1);
        }
        return false;
    }

    void reset()
    {
        for (uint32_t side = 0; side < 2; ++side) io.dsi(side, kClocks, found[side].clocks), io.dsi(side, kReset, 1);
        io.ms(20);
        for (uint32_t side = 0; side < 2; ++side) io.dsi(side, kReset, 0);
    }

    void restore()
    {
        for (uint32_t side = 0; side < 2; ++side) io.dsi(side, kFetch, found[side].fetch), io.dsi(side, kControl, found[side].control);
    }

    bool enginesOff()                                               // false: they still run, and shall
    {
        for (const uint32_t at : kEngines) io.mdp(at, 0);
        if (settled(false)) return true;
        for (const uint32_t at : kEngines) io.mdp(at, 1);
        return false;
    }
    void quiet()                                                    // the engines stand: the links do as well, and forget what was stuck in them
    {
        for (uint32_t side = 0; side < 2; ++side) io.dsi(side, kControl, found[side].control & ~kEnginesOn);
        reset();
        depth = kGlass;
        ++sleeps;
    }

    // Going down did not work out: the glass is told to wake up in case it heard anything, and video goes on: false. A glass that does not say that it heard THAT
    // would stay dark under running pictures while everybody takes it for awake. Then it sleeps, as was asked, and the way up starts it from the beginning: true.
    bool back(const char *what, bool asleep)
    {
        (void)fail(what);
        bool heard = true;
        if (asleep) heard = send(kSleepOut, true), io.ms(kSettle);
        heard = heard && send(kDisplayOn, true);
        if (!heard && enginesOff()) return quiet(), true;
        restore();
        return false;
    }

    bool clock(uint32_t i, bool on)
    {
        if (!(running & 1u << i)) return true;                      // was not running when we came
        const uint32_t at = kClock[i].at;
        io.cc(at, (io.cc(at) & ~1u) | on);
        for (uint32_t tries = 0; tries < 200; ++tries) {
            if (io.cc(at) >> 31 != uint32_t(on)) return true;
            io.us(5);
        }
        return !on && kClock[i].voted;
    }
};

}  // namespace baldur_panel
