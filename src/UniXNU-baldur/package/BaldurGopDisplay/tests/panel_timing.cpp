// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. panel_timing.cpp -o /tmp/panel_timing && /tmp/panel_timing
#include <initializer_list>
#include "PanelTiming.h"
#include "PanelScan.h"
#include <cstdio>
#include <cstdlib>
using namespace baldur_panel;

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// What Linux's dpu_hw_intf_setup_timing_engine and dsi_timing_setup write for a rate (video mode, compressed, both edges of each field).
static Registers linuxWay(const Rate &r, uint32_t lines)
{
    const uint32_t line = lineClocks(r), begin = kPulse + r.hBack, top = kPulseLines + r.vBack, data = 159;
    Registers x = {};
    x.intf[kIntfHsync] = line << 16 | kPulse;
    x.intf[kIntfPeriod] = line * lines;
    x.intf[kIntfPulse] = kPulseLines * line;
    x.intf[kIntfStart] = top * line;
    x.intf[kIntfEnd] = (top + kLines) * line - 1;
    x.intf[kIntfH] = (begin + kActive - 1) << 16 | begin;
    x.intf[kIntfDataH] = (begin + data - 1) << 16 | begin;
    x.intf[kIntfFetch] = (lines - 20) * line + 1;
    x.dsi[kDsiActiveH] = (begin + kActive) << 16 | begin;
    x.dsi[kDsiActiveV] = (top + kLines) << 16 | top;
    x.dsi[kDsiTotal] = (lines - 1) << 16 | (line - 1);
    x.dsi[kDsiHsync] = kPulse << 16;
    x.dsi[kDsiVsync] = kPulseLines << 16;
    return x;
}

int main()
{
    const Registers found = linuxWay(kRates[4], frameLines(kRates[4]));
    CHECK(asExpected(found));
    for (const Rate &r : kRates) {
        const uint32_t lines = frameLines(r), mhz = milliHertz(lineClocks(r), lines);
        std::printf("%u Hz: %u clocks x %u lines = %u.%03u Hz\n", r.hz, lineClocks(r), lines, mhz / 1000, mhz % 1000);
        CHECK(mhz + 700 > r.hz * 1000 && mhz < r.hz * 1000 + 700);
        for (uint32_t n : {lines, lines * 2, lines * 3}) {
            const Registers want = linuxWay(r, n), got = timing(found, r, n);
            for (uint32_t i = 0; i < kIntfCount; ++i) if (want.intf[i] != got.intf[i]) std::printf("intf %u %#x %#x\n", i, want.intf[i], got.intf[i]), std::exit(1);
            for (uint32_t i = 0; i < kDsiCount; ++i) if (want.dsi[i] != got.dsi[i]) std::printf("dsi %u %#x %#x\n", i, want.dsi[i], got.dsi[i]), std::exit(1);
        }
    }
    const Registers back = timing(found, kRates[4], frameLines(kRates[4]));
    for (uint32_t i = 0; i < kIntfCount; ++i) CHECK(back.intf[i] == found.intf[i]);
    for (uint32_t i = 0; i < kDsiCount; ++i) CHECK(back.dsi[i] == found.dsi[i]);
    // What was on the tablet when macOS started (test 26), both engines.
    const Registers real = {{0x1a80010, 1441600, 1696, 141616, 1430575, 0, 0, 0x14d0050, 0, 0xee0050, 0, 1441177}, {0x14e0050, 0xd2e014e, 0xd4701a7, 0x100000, 0x40000}};
    CHECK(asExpected(real));
    const Registers same = timing(real, kRates[4], frameLines(kRates[4]));
    for (uint32_t i = 0; i < kIntfCount; ++i) CHECK(same.intf[i] == real.intf[i]);
    for (uint32_t i = 0; i < kDsiCount; ++i) CHECK(same.dsi[i] == real.dsi[i]);
    Registers other = found;
    other.intf[kIntfPeriod] += 424;
    CHECK(!asExpected(other));
    CHECK(kClocks / 1000000 == 172);
    // The clock numbers: Linux's table (PLL 1596 and 1800 MHz, divided by 3, field 5) and back.
    uint32_t l = 0, alpha = 0;
    pllFor(600000000, 0x105, l, alpha);
    CHECK(l == 0x5d && alpha == 0xc000 && coreClock(0x105, l, alpha) == 600000000);
    pllFor(532000000, 0x105, l, alpha);
    CHECK(l == 83 && coreClock(0x105, l, alpha) >= 532000000 - 100 && coreClock(0x105, l, alpha) < 532000200);
    CHECK(coreClock(0x005, l, alpha) == 0);
    // Three buffers, a panel that takes what it is handed at random moments: never draw into what is shown or handed.
    Rotation r;
    uint32_t onPanel = 0, handed = Rotation::kNone, seed = 1, shownNew = 0;
    for (uint32_t i = 0; i < 100000; ++i) {
        auto refresh = [&] { if (handed != Rotation::kNone) onPanel = handed, handed = Rotation::kNone, ++shownNew; };
        auto random = [&] { return seed = seed * 1103515245 + 12345, seed >> 16; };
        if (random() & 1) refresh();
        r.settle(handed == Rotation::kNone);
        const uint32_t draw = r.spare();
        CHECK(draw < 3 && draw != onPanel && draw != handed);
        if (random() & 1) refresh();
        CHECK(draw != onPanel);
        r.hand(draw, handed == Rotation::kNone);
        handed = draw;
    }
    CHECK(shownNew + r.replaced + 1 >= 100000 && r.replaced > 1000);
    std::puts("all passed");
}
