// SPDX-License-Identifier: BSD-2-Clause-Patent
// The refresh rates macOS may choose from (System Settings, Displays), and what a change from one to another does. No kernel in here:
// tests/panel_modes.cpp; PanelScan.cpp as a whole runs against an imitated display controller in tests/panel_scan.cpp.
#pragma once
#include <stdint.h>
#include "PanelTiming.h"

namespace baldur_panel {

constexpr uint32_t kColourId = 100, kTimingId = 1000;               // NativeLegacyDisplay.cpp's numbers; a mode's is kTimingId + its place in the list
constexpr uint32_t kModes = 4;
constexpr uint32_t kTries = 3;                                      // a rate that has failed so often is not tried again: macOS may ask for ever

struct Modes {
    uint32_t count, hz[kModes];
};

inline const Rate *rateOf(uint32_t hz)
{
    for (const Rate &r : kRates)
        if (r.hz == hz) return &r;
    return nullptr;
}

// First the rate the panel has been running at since it was started: the only mode without a choice, and the one macOS takes by itself. Never a
// faster one: only that one has been measured. The slower ones are the boot loader's own and two of the vendor's.
inline Modes offered(uint32_t start, bool choice)
{
    Modes m = {1, {start}};
    if (!choice || !rateOf(start)) return m;
    constexpr uint32_t slower[kModes - 1] = {120, 90, 60};
    for (const uint32_t hz : slower)
        if (hz < start) m.hz[m.count++] = hz;
    return m;
}

constexpr uint32_t kMostLines = 13600;                              // the vendor's longest frame (30 Hz)

// How many lines a frame gets while nothing moves. level 0: the rate itself, 1: 60 Hz, 2: 30 Hz. Never fewer than the rate itself has.
constexpr uint32_t levelLines(const Rate &rate, uint32_t level)
{
    const uint32_t full = frameLines(rate), line = lineClocks(rate);
    const uint32_t lines = level == 0 ? full : kClocks / line / (level == 1 ? 60 : 30);
    return lines < full ? full : lines > kMostLines ? kMostLines : lines;
}

struct Measured {uint32_t milliHertz, frames, bad;};                // bad: the controller was too slow for them

// Does the panel do what it was told? Looser than at the start: now the whole system is working, so the measurement is rougher and a frame may come
// late, and the way back to the first rate must not fail because of that. The nearest two in a list are 131 and 120.
inline bool runs(const Measured &m, const Rate &rate)
{
    const uint64_t due = milliHertz(lineClocks(rate), frameLines(rate));
    return m.frames >= 3 && uint64_t(m.milliHertz) * 100 > due * 93 && uint64_t(m.milliHertz) * 100 < due * 107 && m.bad * 2 <= m.frames;
}

// One change. Panel::set writes a rate's registers (false: nothing has been written), Panel::look measures the frames that come; a bad moment does
// not count, three do. false: the old rate again.
template <class Panel> bool change(Panel &panel, const Rate &from, const Rate &to, Measured &seen)
{
    seen = {};
    if (!panel.set(to)) return false;
    for (uint32_t i = 0; i < 3; ++i) {
        seen = panel.look();
        if (runs(seen, to)) return true;
    }
    (void)panel.set(from);
    return false;
}

// QuartzCore asks which mode is on after every change and whenever the display is switched on (IOMobileFramebufferGetDigitalOutMode). Without an answer
// it takes the preferred one for it, the first. The question is a block of 0x2c bytes, number 0x41; the second word is the colour's number, the
// third the timing's. false: another question.
constexpr uint32_t kModeBlock = 0x41;
inline bool currentMode(uint32_t block, uint32_t offset, uint8_t *out, uint64_t size, uint32_t mode)
{
    if (block != kModeBlock || offset || !out || size < 12) return false;
    for (uint64_t i = 0; i < size; ++i) out[i] = 0;
    const uint32_t ids[2] = {kColourId, kTimingId + mode};
    __builtin_memcpy(out + 4, ids, sizeof ids);
    return true;
}

}  // namespace baldur_panel
