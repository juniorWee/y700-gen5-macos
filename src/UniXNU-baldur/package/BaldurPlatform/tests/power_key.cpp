// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. power_key.cpp -o power_key && ./power_key
#include <cstdio>
#include <cstdlib>
#include "PowerKey.h"
using namespace baldur_buttons;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

struct Run {
    PowerKey key;
    uint64_t now = 1000;
    unsigned shorts = 0, longs = 0, reportedMs = 0;
    void hold(bool down, unsigned ms)
    {
        for (unsigned t = 0; t < ms; t += 20, now += 20) {
            const auto act = key.update(down, now);
            shorts += act == PowerKey::Act::Short;
            longs += act == PowerKey::Act::Long;
            if (key.reported()) reportedMs += 20;
        }
    }
};
int main()
{
    Run a;                                      // short: never reported
    a.hold(false, 200), a.hold(true, 300), a.hold(false, 500);
    CHECK(a.shorts == 1 && a.longs == 0 && a.reportedMs == 0 && !a.key.busy());
    Run b;                                      // just long enough: reported long enough for loginwindow although released at once
    b.hold(true, 940), b.hold(false, 1000);
    CHECK(b.shorts == 0 && b.longs == 1 && b.reportedMs >= kReportMs && b.reportedMs <= kReportMs + 40 && !b.key.busy());
    Run c;                                      // held for long: reported until the release
    c.hold(true, 3000), c.hold(false, 100);
    CHECK(c.longs == 1 && c.reportedMs >= 2000 && !c.key.busy());
    Run d;                                      // the wake-up press
    d.key.tap(d.now), d.hold(false, 400);
    CHECK(d.shorts == 0 && d.reportedMs >= 40 && d.reportedMs < 200 && !d.key.busy());
    Run e;                                      // a tap does not cut a real press short
    e.hold(true, 200), e.key.tap(e.now), e.hold(true, 200), e.hold(false, 100);
    CHECK(e.shorts == 1 && e.reportedMs == 0);
    std::puts("all passed");
}
