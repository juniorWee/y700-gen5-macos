// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// What the other drivers report about the two connectors, kept for the watch loop (BaldurUsb.cpp): per connector and source one word, written
// by that source's thread (baldur_usb_plug, any time, also before the host is up) and read by this driver's thread, which merges the sources
// into one Connector::Look. Source 0 is the DisplayPort driver (the power firmware's alternate mode notices: the bottom connector, with its
// pin assignment), source 1 the battery driver's UCSI reader (both connectors, baldur-typec=1). A source may withdraw what it said (the channel
// went, the reader gave up): the connector is then unknown again to it. Each arrival counts, so that a plug that went and came between two looks
// of the watch loop is seen as a new one. tests/usb_model.cpp drives it as the drivers would.
#include <stdint.h>
#include "BaldurUsbPorts.h"

struct PlugBoard {
    static constexpr unsigned kSources = 2;
    static constexpr uint32_t kKnown = 1, kPresent = 2, kMonitor = 4;
    // Bits 0..2 the flags (0: nothing known from this source), 3..23 a count of the reports that said "a plug" after "nothing" or after nothing
    // at all, 24..63 the ms of the last such report. One word, stored and loaded whole, so that the reader never sees the flags of one report
    // with the count or the time of another.
    uint64_t words[2][kSources];
    // The watch thread's own:
    uint32_t seen[2][kSources];
    uint8_t said[2][kSources];
    bool heard[2][kSources];
    bool sawPresent[2][kSources];                   // the source has said "a plug" since the plug last went (merged), or since it withdrew

    static uint32_t flagsOf(uint64_t w) {return uint32_t(w & 7u);}
    static uint32_t countOf(uint64_t w) {return uint32_t(w >> 3) & 0x1fffffu;}
    static uint64_t timeOf(uint64_t w) {return w >> 24;}

    // present < 0: the source withdraws its report. Called by one thread per source.
    void report(unsigned connector, unsigned source, int present, int monitor, uint64_t ms)
    {
        if (connector > 1 || source >= kSources) return;
        const uint64_t was = __atomic_load_n(&words[connector][source], __ATOMIC_RELAXED);      // this source's own last word
        const uint32_t flags = present < 0 ? 0u : kKnown | (present ? kPresent : 0u) | (present && monitor ? kMonitor : 0u);
        uint32_t count = countOf(was);
        uint64_t at = timeOf(was);
        if ((flags & kPresent) && !(flagsOf(was) & kPresent)) {
            count = (count + 1) & 0x1fffffu;
            at = ms & 0xffffffffffull;
        }
        __atomic_store_n(&words[connector][source], uint64_t(flags) | uint64_t(count) << 3 | at << 24, __ATOMIC_RELEASE);
    }

    // The sources merged: known when any knows, a plug when any says so; a monitor by the DisplayPort driver where it has seen the plug (it
    // reads the pin assignment), else by UCSI's "in an alternate mode". Logs what each source says when that changes, within the budget may()
    // grants (none: no lines).
    void merge(Connector::Look *look, uint64_t ms, bool (*may)())
    {
        look->known = look->present = look->monitor = look->replug = 0;
        look->arrivedAt[0] = look->arrivedAt[1] = 0;
        for (unsigned c = 0; c < 2; ++c) {
            uint32_t f[kSources];
            for (unsigned s = 0; s < kSources; ++s) {
                const uint64_t w = __atomic_load_n(&words[c][s], __ATOMIC_ACQUIRE);
                f[s] = flagsOf(w);
                const uint32_t count = countOf(w);
                const bool present = (f[s] & (kKnown | kPresent)) == (kKnown | kPresent);
                // Went and came unseen: the source counted an arrival since the last look, having had the plug before (it saw it go, between two
                // looks or while the other source still said "a plug"). A source that merely confirms a plug the other reported counts no arrival.
                if (present && count != seen[c][s] && sawPresent[c][s]) look->replug |= uint8_t(1u << c);
                seen[c][s] = count;
                if (present) {
                    const uint64_t at = timeOf(w);
                    if (at > look->arrivedAt[c]) look->arrivedAt[c] = at;
                }
                if (f[s] & kKnown) look->known |= uint8_t(1u << c);
                else sawPresent[c][s] = false;
                if (present) look->present |= uint8_t(1u << c);
                if (f[s] != said[c][s] || !heard[c][s]) {
                    if ((f[s] || heard[c][s]) && may && may()) {
                        usb_log("the %s connector: %s (%s)", connectorName(c),
                                !(f[s] & kKnown) ? "not known any more" : !(f[s] & kPresent) ? "nothing"
                                : (f[s] & kMonitor) ? (s == 0 ? "a plug, a DisplayPort monitor" : "a plug, in an alternate mode") : "a plug",
                                s == 0 ? "the DisplayPort driver" : "UCSI");
                    }
                    heard[c][s] = true;
                }
                said[c][s] = uint8_t(f[s]);
            }
            if (look->present & (1u << c)) {
                for (unsigned s = 0; s < kSources; ++s) if ((f[s] & (kKnown | kPresent)) == (kKnown | kPresent)) sawPresent[c][s] = true;
            } else {
                sawPresent[c][0] = sawPresent[c][1] = false;                  // the plug went, as far as anyone says
            }
            const bool dpSaw = (f[0] & (kKnown | kPresent)) == (kKnown | kPresent);
            if ((dpSaw ? f[0] : f[1]) & kMonitor) look->monitor |= uint8_t(1u << c);
            if (ms < look->arrivedAt[c]) look->arrivedAt[c] = ms;             // a clock the source read ahead of this one: no future arrivals
        }
    }
};
