// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelModes.h: what macOS is offered, the registers of every rate, the steps of a change, the answer to "which mode is on".
//   xcrun clang++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. panel_modes.cpp -o /tmp/panel_modes && /tmp/panel_modes
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "PanelModes.h"
using namespace baldur_panel;
static unsigned long checks;
#define CHECK(ok) do {if (!(ok)) {std::printf("FAILED line %d: %s\n", __LINE__, #ok); std::exit(1);} ++checks;} while (0)

static bool same(const Modes &m, std::initializer_list<uint32_t> hz)
{
    uint32_t i = 0;
    for (const uint32_t h : hz) if (i >= m.count || m.hz[i++] != h) return false;
    return i == m.count;
}

// A panel that does what the registers say, or does not.
struct Imitation {
    const Rate *on, *refuses = nullptr, *late = nullptr;
    bool closed = false;
    unsigned sets = 0, looks = 0, badMoments = 0;
    bool set(const Rate &r)
    {
        if (closed) return false;
        ++sets;
        if (&r != refuses) on = &r;
        return true;
    }
    Measured look()
    {
        ++looks;
        if (badMoments) return --badMoments, Measured{milliHertz(lineClocks(*on), frameLines(*on)) * 5 / 6, 9, 0};
        const uint32_t mhz = milliHertz(lineClocks(*on), frameLines(*on)), frames = mhz * 12 / 100000;
        return {mhz, frames, on == late ? frames : 0};
    }
};

int main()
{
    // The list. Today's rate is always the first; nothing faster than it is ever offered.
    CHECK(same(offered(165, false), {165}));
    CHECK(same(offered(165, true), {165, 120, 90, 60}));
    CHECK(same(offered(154, true), {154, 120, 90, 60}));            // 165 was too fast for the controller at the start
    CHECK(same(offered(120, true), {120, 90, 60}));
    CHECK(same(offered(90, true), {90, 60}));
    CHECK(same(offered(60, true), {60}));
    CHECK(same(offered(77, true), {77}));                           // not one of ours
    for (const Rate &r : kRates) {
        const Modes m = offered(r.hz, true);
        CHECK(m.count >= 1 && m.count <= kModes && m.hz[0] == r.hz);
        for (uint32_t i = 0; i < m.count; ++i) CHECK(rateOf(m.hz[i]) && rateOf(m.hz[i])->hz == m.hz[i] && (!i || m.hz[i] < m.hz[i - 1]));
    }
    CHECK(rateOf(120) == &kRates[4]);                               // PanelScan.cpp and asExpected() use its place
    CHECK(!rateOf(0) && !rateOf(59));

    // The registers macOS's four rates end up with, from what the boot loader has left on the tablet (test 26). By hand: 172.992 MHz through 336 x 3120,
    // 424 x 3400, 616 x 3120 and 424 x 6800; a line is sync 16, back, 254 pixels, front; a frame is sync 4, back, 3040 lines, front.
    const Registers found = {{0x1a80010, 1441600, 1696, 141616, 1430575, 0, 0, 0x14d0050, 0, 0xee0050, 0, 1441177}, {0x14e0050, 0xd2e014e, 0xd4701a7, 0x100000, 0x40000}};
    CHECK(asExpected(found));
    struct {uint32_t hz, line, lines, begin, top;} const byHand[] = {{165, 336, 3120, 32, 54}, {120, 424, 3400, 80, 334}, {90, 616, 3120, 144, 54}, {60, 424, 6800, 80, 334}};
    for (const auto &h : byHand) {
        const Rate &rate = *rateOf(h.hz);
        CHECK(lineClocks(rate) == h.line && frameLines(rate) == h.lines);
        const uint64_t period = uint64_t(h.line) * h.lines;
        CHECK(uint64_t(kClocks) * 100 > (h.hz * 100ull - 3) * period && uint64_t(kClocks) * 100 < (h.hz * 100ull + 3) * period);    // within 0.03 Hz
        const Registers r = timing(found, rate, h.lines);
        CHECK(r.intf[kIntfHsync] == (h.line << 16 | 16) && r.intf[kIntfPeriod] == period && r.intf[kIntfPulse] == 4 * h.line);
        CHECK(r.intf[kIntfStart] == h.top * h.line && r.intf[kIntfEnd] == (h.top + 3040) * h.line - 1);
        CHECK(r.intf[kIntfH] == ((h.begin + 253) << 16 | h.begin) && r.intf[kIntfDataH] == ((h.begin + 158) << 16 | h.begin));
        CHECK(r.intf[kIntfFetch] == (h.lines - 1) * h.line + 1);    // one line early, as the boot loader has it
        CHECK(!r.intf[kIntfActiveStart] && !r.intf[kIntfActiveEnd] && !r.intf[kIntfActiveH] && !r.intf[kIntfActiveDataH]);
        CHECK(r.dsi[kDsiActiveH] == ((h.begin + 254) << 16 | h.begin) && r.dsi[kDsiActiveV] == ((h.top + 3040) << 16 | h.top));
        CHECK(r.dsi[kDsiTotal] == ((h.lines - 1) << 16 | (h.line - 1)) && r.dsi[kDsiHsync] == 0x100000 && r.dsi[kDsiVsync] == 0x40000);
        CHECK(h.lines - 1 <= 0xffff && r.intf[kIntfEnd] < period);  // the fields hold it, the picture ends before the frame does
        // While nothing moves: never faster than chosen, never slower than the vendor's 30 Hz.
        uint32_t last = 0;
        for (uint32_t level = 0; level < 3; ++level) {
            const uint32_t lines = levelLines(rate, level), mhz = milliHertz(h.line, lines);
            CHECK(lines >= h.lines && lines >= last && lines <= kMostLines && mhz >= 29990);
            CHECK(level != 0 || lines == h.lines);
            CHECK(level != 1 || (mhz >= 59990 && mhz <= 60030));
            last = lines;
        }
    }
    // The levels at the two rates the panel has had until now are what they were (sixty = kClocks / line / 60 lines, kMostLines).
    CHECK(levelLines(*rateOf(165), 1) == 8580 && levelLines(*rateOf(165), 2) == 13600 && levelLines(*rateOf(120), 1) == 6800 && levelLines(*rateOf(120), 2) == 13600);
    CHECK(levelLines(*rateOf(60), 1) == frameLines(*rateOf(60)));

    // Does it run? A measurement of 120 ms is a third of a percent off on the quiet tablet.
    for (const Rate &r : kRates) {
        const uint32_t due = milliHertz(lineClocks(r), frameLines(r));
        CHECK(runs({due, 7, 0}, r) && runs({due * 106 / 100, 20, 1}, r) && runs({due * 94 / 100, 20, 10}, r));
        CHECK(!runs({due * 108 / 100, 20, 0}, r) && !runs({due * 92 / 100, 20, 0}, r) && !runs({due, 20, 11}, r) && !runs({due, 2, 0}, r) && !runs({0, 0, 0}, r));
        const Modes m = offered(r.hz, true);                        // a rate is never taken for another one of the same list
        for (uint32_t i = 1; i < m.count; ++i) CHECK(!runs({m.hz[i] * 1000, 20, 0}, r) && !runs({r.hz * 1000, 20, 0}, *rateOf(m.hz[i])));
    }

    // A change: done, or everything as before. From every rate of every list to every other one of it.
    for (const Rate &first : kRates) for (uint32_t pair = 0; pair < kModes * kModes; ++pair) {
        const Modes m = offered(first.hz, true);
        const uint32_t a = pair / kModes, b = pair % kModes;
        if (a == b || a >= m.count || b >= m.count) continue;
        const Rate &from = *rateOf(m.hz[a]), &to = *rateOf(m.hz[b]);
        Measured seen;
        Imitation good{&from};
        CHECK(change(good, from, to, seen) && good.on == &to && good.sets == 1 && good.looks == 1 && seen.frames);
        Imitation busy{&from};
        busy.badMoments = 2;
        CHECK(change(busy, from, to, seen) && busy.on == &to && busy.sets == 1 && busy.looks == 3);
        Imitation deaf{&from};
        deaf.refuses = &to;                                         // takes the registers, goes on as before
        CHECK(!change(deaf, from, to, seen) && deaf.on == &from && deaf.sets == 2);
        Imitation slow{&from};
        slow.late = &to;                                            // every frame comes too late
        CHECK(!change(slow, from, to, seen) && slow.on == &from && slow.sets == 2);
        Imitation closed{&from};
        closed.closed = true;                                       // no moment to write: nothing to undo
        CHECK(!change(closed, from, to, seen) && closed.on == &from && !closed.sets && !closed.looks && !seen.frames);
    }

    // Which mode is on.
    uint8_t out[64];
    std::memset(out, 0xaa, sizeof out);
    CHECK(currentMode(0x41, 0, out, 0x2c, 2));
    uint32_t word[11];
    std::memcpy(word, out, sizeof word);
    CHECK(word[1] == 100 && word[2] == 1002 && out[0x2c] == 0xaa);
    for (unsigned i = 0; i < 11; ++i) CHECK(i == 1 || i == 2 || !word[i]);
    CHECK(!currentMode(0x40, 0, out, 0x2c, 0) && !currentMode(0x41, 0x1000, out, 0x2c, 0) && !currentMode(0x41, 0, nullptr, 0x2c, 0) && !currentMode(0x41, 0, out, 8, 0));
    std::printf("all passed, %lu checks\n", checks);
}
