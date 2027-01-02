// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// From "something is plugged in" to a picture and back. One thread calls step(); the display (BaldurDpDisplay.cpp) is told through Display.
//
// A monitor can leave at any moment. Every wait of the link asks gone(), which looks at the connector's newest report; after any failure everything
// that was done is undone in the opposite order, and nothing is tried again before the connector says something new or, twice, some seconds later.
#include "BaldurDpLink.h"
#include "BaldurDpPlug.h"
#include "BaldurDpScan.h"
#include "BaldurDpSmmu.h"
#include "BaldurDpSound.h"

namespace {

struct Display {                                                    // who draws into the frames
    void *context;
    bool (*connect)(void *context, const ModeList &list, unsigned chosen, const uint8_t *edid, uint32_t edidBytes);    // may draw from now on
    void (*disconnect)(void *context);                              // when it returns, nobody draws any more
    bool (*clear)(void *context, const Mode &mode);                 // both frames black, or the test picture; false: no memory
    void (*hold)(void *context);                                    // still connected, but when it returns nobody draws until release()
    void (*release)(void *context);
};

struct Engine {
    enum State : uint8_t {kEmpty, kNoMonitor, kShowing, kGaveUp, kRetry};

    PlugLine *plug;
    Display display;
    Link link;
    Scan scan;
    Translation translation;                                        // baldur-dp-direct: the controller reads macOS's surfaces through it
    uint64_t tablePa;                                               // its table (BaldurDpDirect.h, built by BaldurDp.cpp); 0: no direct scan-out
    uint32_t faults;                                                // accesses the SMMU refused since translation went on
    Sound sound;                                                    // on only between shows() and the next change of anything
    ModeList list;
    PlugReport now;                                                 // the bottom connector's last report
    void (*controller)(bool on);                                    // the display controller's clock is needed, or no longer: the panel may sleep meanwhile
    bool pulse, used, connected, plain, narrow;                     // pulse: the monitor wants to be asked; used: the session below runs
    bool usedReversed;
    uint8_t usedLanes;
    State state;
    unsigned level, chosen, failures, testMs, restarts;
    unsigned onScreen;                                              // which of the two pictures in memory is read: baldur_dp_show() notes it
    int wantedMode;                                                 // asked for by the display; -1: none
    uint64_t nextAt, tellAt, shownAt, trainedAt;                    // trainedAt: when the link was last trained for another mode; 0: long ago
    unsigned leaves;                                                // how often in a row the monitor left right after that
    uint32_t lastFrames, toldUnderruns, lastBase;

    Window plugSide;                                                // GPIO 60: high when the plug is upside down

    static bool goneCall(void *context) {return static_cast<Engine *>(context)->gone();}
    bool present() const {return now.display && now.hpd;}
    bool gone()
    {
        listen();
        return !present() || now.lanes() != usedLanes || (now.orientation == 1) != usedReversed;
    }

    void listen()
    {
        PlugReport r;
        while (plug->take(r)) {
            const uint8_t told = r.orientation;
            if (r.port == 0 && r.display && plugSide.open(kPins + kUpsideDown * kPinStride, kPinStride)) {
                const uint8_t pin = plugSide.get(4) & 1;
                if (told > 1) r.orientation = pin;
                else if (pin != told) dp_log("the firmware says orientation %u, GPIO %u says %u: the firmware is believed", told, kUpsideDown, pin);
            }
            const bool changed = memcmp(&r, &now, sizeof r) != 0;
            if (r.port != 0) {
                dp_log("side connector: mux %u, pins %u (carries no DisplayPort)", r.mux, r.pins);
                continue;
            }
            if (changed || r.irq)
                dp_log("connector: %s%s%s, mux %u, pins %c, %s", r.display ? "DisplayPort" : r.mux ? "no DisplayPort" : "empty", r.hpd ? ", monitor there" : r.display ? ", no monitor yet" : "",
                       r.irq ? ", pulse" : "", r.mux, r.pins ? 'A' + r.pins - 1 : '-', r.orientation == 1 ? "reversed" : r.orientation ? "orientation unknown" : "normal");
            if (r.display != now.display || r.hpd != now.hpd || r.orientation != now.orientation || r.pins != now.pins) {
                if (state == kGaveUp || state == kRetry) state = kEmpty;
                failures = 0;
            }
            if (r.irq) pulse = true;
            r.irq = false;
            now = r;
        }
    }

    void begin(PlugLine *line, unsigned atLevel, int mode, bool useNarrow, unsigned test)
    {
        plug = line;
        level = atLevel;
        plain = mode == 1080;
        narrow = useNarrow;
        testMs = test;
        wantedMode = -1;
        if (!link.rateLimit) link.rateLimit = kRates;
        link.gone = goneCall;
        link.context = this;
        state = kEmpty;
    }

    void pictureOff()
    {
        if (connected) {
            connected = false;
            display.disconnect(display.context);
        }
        sound.stop(link, true);
        link.idle();
        scan.stop();
        link.stopStream();
    }
    void allOff()
    {
        if (trainedAt && now.display && !now.hpd && dp_ms() - trainedAt < 2000 && ++leaves == 2)
            dp_log("the monitor leaves whenever its link is trained again: from now on a new mode keeps the link");
        trainedAt = 0;
        pictureOff();
        if (used) {
            link.down();
            used = false;
            if (controller) controller(false);
            dp_log("everything is given back");
        }
    }
    void failed(const char *what)
    {
        allOff();
        listen();
        if (!present()) {
            state = kEmpty;
            dp_log("%s: the monitor has left", what);
            return;
        }
        ++failures;
        state = failures < 3 ? kRetry : kGaveUp;
        nextAt = dp_ms() + 3000 * failures;
        dp_log("%s failed (%u of 3)%s", what, failures, state == kGaveUp ? ". Given up until the plug is pulled" : "");
    }

    void tellModes()
    {
        dp_log("monitor: %s \"%s\", %u modes%s%s", list.maker[0] ? list.maker : "-", list.name, list.count, list.dropped ? ", more than are kept" : "",
               list.placeholder ? ", the adapter's own list" : "");
        for (unsigned i = 0; i < list.count; ++i) {
            const Mode &m = list.mode[i];
            dp_log("mode %u: %ux%u at %u.%02u Hz, %u kHz%s%s%s%s%s%s", i, m.w, m.h, m.millihertz / 1000, m.millihertz % 1000 / 10, m.khz, m.preferred ? ", preferred" : "",
                   m.refused & kNoLink ? ", too much for the link" : "", m.refused & kNoTmds ? ", too much for the adapter" : "", m.refused & kNoRange ? ", outside the monitor's limits" : "",
                   m.refused & kNoWidth ? ", not by this driver" : "", m.refused & kNoWorking ? ", did not work" : "");
        }
    }
    void readMonitor()
    {
        if (link.readEdidBlocks() && readEdid(link.edid, link.edidBytes, list)) return sound.look(link.edid, link.edidBytes);
        memset(&list, 0, sizeof list);                              // the sizes every monitor knows
        for (const Known &k : kKnown)
            if ((k.w == 640 && k.h == 480) || k.w == 1024 || k.vic == 4) addMode(list, ofKnown(k));
        link.edidBytes = 0;
        dp_log("no usable EDID: three common sizes are offered");
        sound.look(link.edid, 0);
    }

    // keep: the size is the one before, so the pictures in memory still fit. macOS draws a still picture only once: cleared, it would stay black.
    bool showMode(unsigned index, bool keep = false)
    {
        const Mode &m = list.mode[index];
        dp_log("starting mode %u: %ux%u at %u.%02u Hz", index, m.w, m.h, m.millihertz / 1000, m.millihertz % 1000 / 10);
        next("pixel clock and picture on the link");
        if (!link.startStream(m)) return false;
        if (testMs && !link.wide) {
            dp_log("the DisplayPort block's own test picture for %u ms", testMs);
            for (unsigned t = 0; t < testMs && !gone(); t += 50) dp_pause(50000);
        }
        if (gone()) return false;
        if (!keep && !display.clear(display.context, m)) return false;
        if (tablePa && !translation.active()) {                     // once: it stays on, the panel's and our frames translate one to one
            next("translation for the display's stream");
            if (!translation.enable(tablePa)) {
                dp_log("the display's stream does not translate (%s): every picture is copied", translation.why ? translation.why : "no reason kept");
                tablePa = 0;
            }
        }
        next("display path");
        if (!scan.start(m, uint32_t(kFrame[onScreen]), m.w * 4)) return false;
        link.handOver();
        const uint32_t before = scan.frames();
        const uint64_t from = dp_ms();
        dp_pause(100000);
        (void)scan.late();                                          // the first frames may be late
        const uint32_t base = scan.underruns;
        for (unsigned i = 0; i < 8; ++i) {
            dp_pause(50000);
            (void)scan.late();
        }
        const uint32_t frames = scan.frames() - before, ms = uint32_t(dp_ms() - from), late = scan.underruns - base, expected = m.millihertz / 1000 * ms / 1000;
        dp_log("first frames: %u in %u ms (%u expected), %u of 8 looks saw an underrun", frames, ms, expected, late);
        toldUnderruns = scan.underruns;
        lastBase = lastFrames = scan.frames();
        return frames && frames >= expected / 2 && late < 6;
    }

    void shows(unsigned index)
    {
        chosen = index;
        state = kShowing;
        shownAt = dp_ms();
        tellAt = shownAt + 1000;
        nextAt = shownAt + 1000;
    }
    // Another mode, or the same one after a fault, while macOS keeps its display and only waits: told as an unplug and a plug, macOS would choose a
    // mode again, and with a mode of the user's own the two never agree (2560x1440 and 3840x2160 in turn, on 2026-12-23).
    bool inPlace(unsigned index)
    {
        if (!connected) return false;
        const bool same = list.mode[index].w == list.mode[chosen].w && list.mode[index].h == list.mode[chosen].h;
        display.hold(display.context);
        sound.stop(link, false);
        link.idle();
        scan.stop();
        bool kept = false;
        if (leaves >= 2 && index != chosen) {                       // or macOS would see plugs and ask for its mode for ever
            link.stopStream();
            kept = showMode(index, same) && link.holds();
            if (!kept) {
                link.idle();
                scan.stop();
            }
        }
        if (!kept) {
            trainedAt = dp_ms();
            link.linkDown();                                        // Linux too trains again for every mode
            if (gone() || !link.train() || !showMode(index, same)) return false;
        }
        shows(index);
        display.release(display.context);
        dp_log("mode %u is shown, macOS goes on", index);
        sound.start(link, list);
        return true;
    }

    // The link is trained: the best mode that works, given to the display.
    bool picture(int wish)
    {
        for (unsigned tries = 0; tries < 3; ++tries) {
            int index = pickMode(list, link.rate, link.lanes, link.tmdsKhz, narrow ? kMixerWidth : 2 * kMixerWidth, plain);
            if (narrow)
                for (;;) {                                          // without the two-pixel path
                    if (index < 0 || !wideBus(list.mode[index])) break;
                    list.mode[index].refused |= kNoWorking;
                    index = pickMode(list, link.rate, link.lanes, link.tmdsKhz, kMixerWidth, plain);
                }
            if (!tries && wish >= 0 && unsigned(wish) < list.count && !list.mode[wish].refused) index = wish;
            if (!tries && wish < 0) tellModes();
            if (index < 0) {
                dp_log("no mode of this monitor fits");
                return false;
            }
            onScreen = 0;                                           // the display starts with the other one
            if (showMode(unsigned(index))) {
                if (gone()) return false;
                chosen = unsigned(index);
                __atomic_store_n(&wantedMode, -1, __ATOMIC_RELEASE);    // a wish from before this plug
                if (!display.connect(display.context, list, chosen, link.edid, link.edidBytes)) {
                    dp_log("the display is not taken by macOS; the first picture stays");
                } else connected = true;
                shows(chosen);
                sound.start(link, list);
                return true;
            }
            pictureOff();
            if (gone()) return false;
            list.mode[index].refused |= kNoWorking;
            dp_log("mode %d does not work", index);
        }
        return false;
    }

    void bring()
    {
        usedReversed = now.orientation == 1;
        usedLanes = now.lanes();
        if (!used && controller) controller(true);
        used = true;
        pulse = false;
        restarts = 0;
        dp_log("bringing up: %u lanes at most, plug %s", usedLanes, usedReversed ? "reversed" : "normal");
        if (!link.wake(usedReversed, usedLanes)) return failed("AUX path");
        if (!link.capabilities()) return failed("AUX");
        if (link.branch && link.sinks() == 0) {
            dp_log("the adapter has no monitor yet");
            state = kNoMonitor;
            nextAt = dp_ms() + 1000;
            return;
        }
        monitor();
    }
    void monitor()
    {
        int count = -1;
        for (unsigned same = 0, i = 0; same < 3 && i < 40 && !gone(); ++i) {    // an adapter needs a moment to read the monitor
            const int c = link.sinks();
            same = c == count ? same + 1 : 0;
            count = c;
            dp_pause(50000);
        }
        readMonitor();
        if (gone()) return failed("EDID");
        next("PHY at full speed, link clock, training");
        if (!link.train()) return failed("link training");
        if (!picture(-1)) return failed("picture");
    }
    // The link again, the same monitor and mode.
    void again(const char *why)
    {
        dp_log("%s: the link is started again", why);
        if (++restarts > 5) return failed("holding the link");
        if (inPlace(chosen)) return;
        if (gone()) return failed("link");
        pictureOff();
        link.linkDown();
        const int wish = int(chosen);
        if (!link.train()) return failed("link training");
        if (!picture(wish)) return failed("picture");
    }

    void watch()
    {
        if (link.left()) return;
        if (pulse) {
            pulse = false;
            if (link.branch && link.sinks() == 0) {
                dp_log("the adapter has lost its monitor");
                pictureOff();
                link.linkDown();
                state = kNoMonitor;
                nextAt = dp_ms() + 1000;
                return;
            }
            if (!link.holds() && !gone()) return again("the monitor lost step");
        }
        const int wish = __atomic_exchange_n(&wantedMode, -1, __ATOMIC_ACQ_REL);
        if (wish >= 0) {
            const bool known = unsigned(wish) < list.count && !list.mode[wish].refused;
            if (unsigned(wish) == chosen) {                         // there and back before this thread looked
                if (connected) display.release(display.context);
                return;
            }
            dp_log("macOS asks for mode %d", wish);
            if (known && inPlace(unsigned(wish))) return;
            if (gone()) return failed("mode change");
            const int then = connected ? -1 : wish;                 // no display of macOS's: nothing was tried yet
            if (known && connected) {
                list.mode[wish].refused |= kNoWorking;
                dp_log("mode %d does not work", wish);
            }
            pictureOff();
            link.linkDown();
            if (!link.train() || !picture(then)) return failed("mode change");
            return;
        }
        const uint64_t t = dp_ms();
        if (t < nextAt) return;
        nextAt = t + 1000;
        if (trainedAt && t - trainedAt >= 2000) {
            trainedAt = 0;
            if (leaves < 2) leaves = 0;
        }
        if (!link.displayAwake()) return failed("the display controller's clock");
        const uint32_t frames = scan.frames(), late = scan.late();
        uint64_t far = 0;
        uint32_t fsr = 0, syndrome = 0;
        if (translation.fault(&far, &fsr, &syndrome) && faults++ < 10)
            dp_log("the SMMU refused the display's access to %#llx (fault %08x, syndrome %08x; frame %u)", static_cast<unsigned long long>(far), fsr, syndrome, frames);
        if (frames == lastFrames) return again("no frames for a second");
        if (t >= tellAt) {
            const uint64_t shown = (t - shownAt) / 1000;
            dp_log("showing for %llu s: frame %u (+%u), %u looks with underruns (+%u), %u AUX retries", static_cast<unsigned long long>(shown), frames, frames - lastBase, late,
                   late - toldUnderruns, link.auxFailures);
            sound.tell(link);
            toldUnderruns = late;
            lastBase = frames;
            tellAt = t + (shown < 10 ? 10000 : shown < 120 ? 60000 : 600000);
            if (shown > 60) restarts = 0;
        }
        lastFrames = frames;
    }

    // One round; returns after how many milliseconds the next one is due.
    unsigned step()
    {
        listen();
        if (level < 2) return 200;
        if (used && gone()) {
            dp_log("the monitor has left");
            allOff();
            state = kEmpty;
        }
        const uint64_t t = dp_ms();
        switch (state) {
        case kEmpty:
            if (present()) bring();
            break;
        case kRetry:
            if (t >= nextAt) state = kEmpty;
            break;
        case kNoMonitor:
            if (pulse || t >= nextAt) {
                pulse = false;
                nextAt = t + 1000;
                if (link.sinks() > 0) monitor();
            }
            break;
        case kShowing:
            watch();
            break;
        case kGaveUp:
            break;
        }
        return state == kShowing || state == kNoMonitor ? 50 : 100;
    }
};

}  // namespace
