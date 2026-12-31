// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of MousePlay.h: the commands, the even spread of a move, a drag's press, sway, turns and release, a stop, the record's ring.
// xcrun clang++ -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined tests/mouse_play.cpp -o /tmp/mouse_play && /tmp/mouse_play
#include <stdio.h>
#include <stdlib.h>
#include "../MousePlay.h"
using namespace baldur_mouse;
static int failed;
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); ++failed; } } while (0)

static bool parses(const char *text, Plan &plan, uint32_t &rate) { return parse(text, uint32_t(strlen(text)), plan, rate); }

// Plays a plan to its end at `rate` with the thread never late: every report, in order. Returns the count; `last` is the last report.
static uint32_t playOut(Player &p, const Plan &plan, uint64_t &now, Report *out, uint32_t most, uint32_t lateBy = 0)
{
    CHECK(p.start(plan, now));
    uint32_t n = 0;
    while (p.playing() && n < most) {
        const uint64_t due = p.due();
        if (now < due) now = due + lateBy;
        uint64_t dueAt = 0;
        Report r;
        if (!p.next(now, r, dueAt)) break;
        CHECK(dueAt == due);
        out[n++] = r;
    }
    return n;
}

int main()
{
    Plan plan;
    uint32_t rate;
    // The commands.
    CHECK(parses("rate 125", plan, rate) && rate == 125 && plan.what == Plan::Nothing);
    CHECK(parses("rate 1000\n", plan, rate) && rate == 1000);
    CHECK(!parses("rate 49", plan, rate) && !parses("rate 1001", plan, rate) && !parses("rate", plan, rate) && !parses("rate 125 7", plan, rate));
    CHECK(parses("move -300 20 25\n", plan, rate) && plan.what == Plan::MoveBy && plan.dx == -300 && plan.dy == 20 && plan.reports == 25 && rate == 0);
    CHECK(!parses("move 1 2 0", plan, rate) && !parses("move 1 2 2001", plan, rate) && !parses("move 40000 0 1", plan, rate) && parses("move 40000 0 2", plan, rate));
    CHECK(parses("drag 32 200 6000", plan, rate) && plan.what == Plan::Drag && plan.step16 == 32 && plan.amplitude == 200 && plan.ms == 6000);
    CHECK(!parses("drag 0 200 6000", plan, rate) && !parses("drag 32 0 6000", plan, rate) && !parses("drag 32 200 30001", plan, rate) && !parses("drag 32 200", plan, rate));
    CHECK(parses("stop", plan, rate) && plan.what == Plan::Halt && parses("stop\n", plan, rate) && plan.what == Plan::Halt);
    CHECK(!parses("stopp", plan, rate) && !parses("tap 1 2 3", plan, rate) && !parses("", plan, rate) && !parses("move 1 2 3 4", plan, rate));
    char longLine[80];
    memset(longLine, 'a', sizeof longLine);
    CHECK(!parse(longLine, sizeof longLine, plan, rate));
    // Bytes of a report: buttons, then X and Y little-endian.
    uint8_t bytes[kReportBytes];
    bytesOf({1, -2, 300, Sway}, bytes);
    CHECK(bytes[0] == 1 && bytes[1] == 0xfe && bytes[2] == 0xff && bytes[3] == 0x2c && bytes[4] == 0x01);
    CHECK(sizeof kDescriptor == 52 && kDescriptor[0] == 0x05 && kDescriptor[sizeof kDescriptor - 1] == 0xc0);

    // A move: 7,-3 over 3 reports, spread evenly, 8 ms apart at 125 a second.
    static Report out[20000];
    Player p;
    p.init();
    uint64_t now = 1000000000ull;
    CHECK(parses("move 7 -3 3", plan, rate));
    uint32_t n = playOut(p, plan, now, out, 20000);
    CHECK(n == 3 && out[0].dx == 2 && out[1].dx == 2 && out[2].dx == 3 && out[0].dy == -1 && out[1].dy == -1 && out[2].dy == -1);
    CHECK(out[0].kind == Move && out[0].buttons == 0 && !p.playing() && !p.down() && p.sequence() == 3);
    CHECK(now == 1000000000ull + 2 * 8000000ull);
    // A drag at 125 a second: 2 counts a report (32 sixteenths), turning at 200 counts, for 1000 ms: a press at 0, sways at 8 .. 992, the release at 1000.
    CHECK(parses("drag 32 200 1000", plan, rate));
    n = playOut(p, plan, now, out, 20000);
    CHECK(n == 126 && out[0].kind == Press && out[0].buttons == 1 && out[0].dx == 0 && out[125].kind == Release && out[125].buttons == 0 && out[125].dx == 0);
    int32_t pos = 0, most = 0, least = 0;
    bool allTwo = true;
    for (uint32_t i = 1; i < 125; ++i) {
        if (out[i].kind != Sway || out[i].buttons != 1 || out[i].dy != 0 || (out[i].dx != 2 && out[i].dx != -2)) allTwo = false;
        pos += out[i].dx;
        if (pos > most) most = pos;
        if (pos < least) least = pos;
    }
    CHECK(allTwo && most == 200 && least == 0 && pos == 152);       // 100 reports to the right, then 24 back: 200 - 48
    CHECK(!p.playing() && !p.down());
    // The same movement at 1000 a second: a quarter count a report (4 sixteenths), so one count in every fourth report, 800 to the turn.
    p.setRate(1000);
    CHECK(parses("drag 4 200 1000", plan, rate));
    n = playOut(p, plan, now, out, 20000);
    CHECK(n == 1001 && out[0].kind == Press && out[1000].kind == Release);
    pos = 0, most = 0;
    uint32_t ones = 0, zeros = 0, turnAt = 0;
    for (uint32_t i = 1; i < 1000; ++i) {
        pos += out[i].dx;
        if (out[i].dx == 1 || out[i].dx == -1) ++ones; else if (out[i].dx == 0) ++zeros; else CHECK(false);
        if (pos == 200 && !turnAt) turnAt = i;
        if (pos > most) most = pos;
    }
    CHECK(ones == 250 && zeros == 749 && most == 200 && turnAt == 800 && pos == 150);   // 800 reports up to 200, then 199 back: 50 counts (the first right after the turn: the floor)
    CHECK(out[4].dx == 1 && out[3].dx == 0 && out[1].dx == 0);
    // Late: the thread wakes 3 ms after each report is due; the due times stay on the grid.
    p.setRate(125);
    CHECK(parses("move 100 0 10", plan, rate));
    const uint64_t began = now;
    n = playOut(p, plan, now, out, 20000, 3000000);
    CHECK(n == 10 && now == began + 9 * 8000000ull + 3000000ull);
    // A stop in the middle of a drag: the next report releases, then nothing; a stop with nothing on: nothing at all.
    CHECK(parses("drag 32 200 5000", plan, rate));
    CHECK(p.start(plan, now));
    Report r;
    uint64_t dueAt;
    CHECK(p.next(now, r, dueAt) && r.kind == Press && p.down());
    now += 8000000ull;
    CHECK(p.next(now, r, dueAt) && r.kind == Sway);
    Plan other;
    CHECK(parses("move 1 1 1", other, rate) && !p.start(other, now));   // busy
    CHECK(parses("stop", other, rate) && p.start(other, now));
    now += 8000000ull;
    CHECK(p.next(now, r, dueAt) && r.kind == Release && r.buttons == 0 && !p.down() && !p.playing());
    CHECK(!p.next(now, r, dueAt));
    CHECK(p.start(other, now) && !p.playing() && !p.next(now + 1000000000ull, r, dueAt));
    // Nothing is due before its time.
    CHECK(parses("move 10 0 2", plan, rate) && p.start(plan, now));
    CHECK(p.next(now, r, dueAt) && !p.next(now + 7999999ull, r, dueAt) && p.next(now + 8000000ull, r, dueAt) && !p.playing());
    // A drag of 30 s at 1000 a second: 30001 reports, the ring would overflow if nobody read: the record says so.
    static Ring ring;                                               // zeroed, as the kernel's
    Handed h;
    uint64_t lost;
    for (uint32_t i = 0; i < kRing + 10; ++i) ring.add({i, 0, i, 0, 0, 0, 0});
    CHECK(ring.count() == kRing && ring.next(h, lost) && lost == 10 && h.seq == 0 && ring.next(h, lost) && lost == 0 && h.seq == 1);
    for (uint32_t i = 2; i < kRing; ++i) CHECK(ring.next(h, lost) && h.seq == i);
    CHECK(!ring.next(h, lost) && ring.count() == 0);
    ring.add({5, 7, 77, -1, 1, 1, Sway});
    CHECK(ring.next(h, lost) && h.ns == 5 && h.late == 7 && h.seq == 77 && h.dx == -1 && h.kind == Sway && !ring.next(h, lost));
    printf("mouse play: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
