// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's refresh rates. The boot loader starts it at 120 Hz; the others keep its link clock (173 MHz pixel clock on each of the two
// links) and change the blanking only, as the vendor's driver does (live device tree, qcom,dfps-timings). Registers of a timing engine (INTF)
// and of a DSI host are derived from the ones found, so that nothing about compression or bus width has to be assumed.
// Order of the steps and the DSI side: UniXNU-iceland ed9dc17, package/IcelandDpuDirect.cpp (same chip, 120/144 Hz proven on it), and
// tb323fu-linux patches 0065 and 0110 (this panel, 120/60/30 Hz). Names of the registers: Linux dpu_hw_intf.c, dsi.xml.h.
#pragma once
#include <stdint.h>

namespace baldur_panel {

constexpr uint32_t kActive = 254, kLines = 3040, kPulse = 16, kPulseLines = 4;   // of one link: compressed, 30 bits per clock
constexpr uint32_t kClocks = 424u * 3400u * 120u;                                // pixel clocks per second

struct Rate {
    uint32_t hz;                                        // as macOS is told
    uint32_t hFront, hBack, vFront, vBack;
};

// The first and the last of the fast ones are the vendor's. 144 is not: the vendor's has the short lines of its 165 Hz, so where those are
// too short for the display controller it would fail as well; these lines last longer and there are fewer.
constexpr Rate kRates[] = {
    {165, 50, 16, 26, 50}, {154, 66, 24, 26, 50}, {144, 80, 34, 26, 50}, {131, 90, 64, 26, 50}, {120, 90, 64, 26, 330}, {90, 218, 128, 26, 50},
    {60, 90, 64, 3426, 330},                            // the boot loader's lines, twice as many (tb323fu-linux patch 0110)
};

constexpr uint32_t lineClocks(const Rate &r) { return kPulse + r.hBack + kActive + r.hFront; }
constexpr uint32_t frameLines(const Rate &r) { return kPulseLines + r.vBack + kLines + r.vFront; }
constexpr uint32_t milliHertz(uint32_t clocks, uint32_t lines) { return uint32_t(uint64_t(kClocks) * 1000 / (uint64_t(clocks) * lines)); }

enum : uint32_t {
    kIntfHsync, kIntfPeriod, kIntfPulse, kIntfStart, kIntfEnd, kIntfActiveStart, kIntfActiveEnd, kIntfH, kIntfActiveH, kIntfDataH, kIntfActiveDataH,
    kIntfFetch, kIntfCount
};
constexpr uint32_t kIntfOffset[kIntfCount] = {0x08, 0x0c, 0x14, 0x1c, 0x24, 0x2c, 0x34, 0x3c, 0x40, 0x64, 0x68, 0x170};
enum : uint32_t {kDsiActiveH, kDsiActiveV, kDsiTotal, kDsiHsync, kDsiVsync, kDsiCount};
constexpr uint32_t kDsiOffset[kDsiCount] = {0x24, 0x28, 0x2c, 0x30, 0x38};      // the register names' offsets + 4, as every DSI 6G host has them

struct Registers {
    uint32_t intf[kIntfCount], dsi[kDsiCount];
};

// What the boot loader is expected to have left: 120 Hz with the vendor's line and frame lengths. Anything else is not touched.
inline bool asExpected(const Registers &r)
{
    constexpr uint32_t line = lineClocks(kRates[4]), lines = frameLines(kRates[4]);
    const uint32_t width = (r.dsi[kDsiActiveH] >> 16) - (r.dsi[kDsiActiveH] & 0xffff);
    return r.intf[kIntfHsync] >> 16 == line && r.intf[kIntfPeriod] == line * lines && r.intf[kIntfPulse] == kPulseLines * line &&
        !(r.intf[kIntfStart] % line) && r.intf[kIntfEnd] + 1 - r.intf[kIntfStart] == kLines * line && width >= kActive - 2 && width <= kActive + 2 &&
        (r.dsi[kDsiActiveV] >> 16) - (r.dsi[kDsiActiveV] & 0xffff) == kLines && r.dsi[kDsiTotal] == ((lines - 1) << 16 | (line - 1));
}

// The registers for a rate. lines: how long a frame lasts, at least frameLines(to); more of them is a longer front porch, a lower rate.
inline Registers timing(const Registers &found, const Rate &to, uint32_t lines)
{
    const uint32_t old = found.intf[kIntfHsync] >> 16, line = lineClocks(to), begin = kPulse + to.hBack, top = kPulseLines + to.vBack;
    // A field pair "end << 16 | start" moved so that a line's pixels start at begin; bit 31 is a switch.
    auto moved = [begin](uint32_t pair, uint32_t start) {
        const uint32_t by = begin - start;
        return pair ? (pair & 0x80000000u) | ((pair >> 16) + by & 0x7fff) << 16 | (pair + by & 0x7fff) : 0;
    };
    Registers r = found;
    r.intf[kIntfHsync] = line << 16 | (found.intf[kIntfHsync] & 0xffff);
    r.intf[kIntfPeriod] = lines * line;
    r.intf[kIntfPulse] = kPulseLines * line;
    r.intf[kIntfStart] = top * line;
    r.intf[kIntfEnd] = (top + kLines) * line - 1;
    if (found.intf[kIntfActiveStart]) r.intf[kIntfActiveStart] = (found.intf[kIntfActiveStart] & 0x80000000u) | top * line;
    if (found.intf[kIntfActiveEnd]) r.intf[kIntfActiveEnd] = (top + kLines) * line - 1;
    for (uint32_t i = kIntfH; i <= kIntfActiveDataH; ++i) r.intf[i] = moved(found.intf[i], found.intf[kIntfH] & 0x7fff);
    // The controller may start fetching a frame's first lines that many lines before the frame starts.
    if (const uint32_t at = found.intf[kIntfFetch], length = found.intf[kIntfPeriod]; at && at < length) {
        const uint32_t early = (length - at + old - 1) / old;
        r.intf[kIntfFetch] = (lines - early) * line + 1;
    }
    r.dsi[kDsiActiveH] = moved(found.dsi[kDsiActiveH], found.dsi[kDsiActiveH] & 0x7fff);
    r.dsi[kDsiActiveV] = (top + kLines) << 16 | top;
    r.dsi[kDsiTotal] = (lines - 1) << 16 | (line - 1);
    return r;
}

}  // namespace baldur_panel
