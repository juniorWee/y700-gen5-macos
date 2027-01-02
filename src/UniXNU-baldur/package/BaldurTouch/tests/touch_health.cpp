// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of TouchHealth.h: the driver's loop, a reading every 5 ms, against a controller that is fine, slow to start, or hung.
#include <cstdio>
#include <functional>
#include <vector>
#include "../TouchHealth.h"
using namespace baldur_touch;

static unsigned gFailures;
static void check(bool good, const char *what)
{
    if (!good && ++gFailures) printf("FAILED: %s\n", what);
}

struct Reading {Report report; bool announced;};
// The moments of the reloads. `sinceLoad`: ms since the firmware was loaded last.
static std::vector<uint64_t> run(Health &health, uint64_t from, uint64_t until, const std::function<Reading(uint64_t now, uint64_t sinceLoad)> &controller)
{
    std::vector<uint64_t> reloads;
    uint64_t loaded = from;
    for (uint64_t now = from; now < until; now += 5) {
        const Reading r = controller(now, now - loaded);
        if (!health.see(r.report, r.announced, now)) continue;
        reloads.push_back(now);
        now += 700;                                             // as long as it takes
        health.loaded(now);
        loaded = now;
    }
    return reloads;
}

int main()
{
    using enum Report;
    {
        Health h;
        check(run(h, 0, 60000, [](uint64_t now, uint64_t) {return Reading{Good, now % 10 == 0};}).empty() && !h.doubt(), "a good controller is left alone");
    }
    for (uint64_t start : {20, 100, 500, 2000}) {               // the wake of logs 22 and 24: an old report stands until the new firmware writes its first
        Health h;
        check(run(h, 100000, 160000, [=](uint64_t, uint64_t sinceLoad) {return Reading{sinceLoad < start ? Gone : Good, false};}).empty(),
              "a firmware that has only just started is loaded again");
    }
    {
        Health h;                                               // the watchdog's pattern now and then, ten times in a row at most, as Lenovo's driver allows
        check(run(h, 0, 60000, [](uint64_t now, uint64_t) {return Reading{now % 1000 < 50 ? Gone : Good, true};}).empty(), "ten announcements are not enough");
    }
    {
        Health h;                                               // hung until it is loaded again
        const auto at = run(h, 0, 60000, [](uint64_t now, uint64_t since) {return Reading{now > 10000 && since == now ? Gone : Good, true};});
        check(at.size() == 1 && at[0] <= 10000 + 60 && !h.reloads, "a hang that is announced: one reload, at once");
    }
    {
        Health h;                                               // the same, but nobody announces it
        const auto at = run(h, 0, 60000, [](uint64_t now, uint64_t since) {return Reading{now > 10000 && since == now ? Gone : Good, false};});
        check(at.size() == 1 && at[0] >= 13000 && at[0] <= 13010, "a silent hang: one reload after three seconds");
    }
    {
        Health h;
        const auto at = run(h, 0, 60000, [](uint64_t now, uint64_t since) {return Reading{now > 10000 && since == now ? Error : Good, false};});
        check(at.size() == 1 && at[0] <= 10000 + 255, "readings that fail");
    }
    for (Report kind : {Gone, Error}) {                         // nothing helps: it goes on trying, less and less often, and one day it works
        Health h;
        const uint64_t hour = 3600000;
        const auto at = run(h, 0, 2 * hour, [=](uint64_t now, uint64_t) {return Reading{now < hour ? kind : Good, true};});
        check(at.size() > 40 && at.size() < 80, "how often it tries in an hour");
        check(at.back() > hour - 62000 && at.back() < hour, "it does not give up");
        bool apart = true;
        for (size_t i = 7; i + 1 < at.size(); ++i) apart = apart && at[i + 1] - at[i] >= 60000;
        check(apart, "a minute between two tries in the end");
        check(!h.reloads && !h.doubt(), "forgotten once it works");
    }
    {
        Health h;                                               // a moment of good reports between two hangs does not make them the first again
        run(h, 0, 30000, [](uint64_t, uint64_t since) {return Reading{since > 1000 ? Gone : Good, true};});
        check(h.reloads >= 4, "good for a second is not calm");
    }
    printf(gFailures ? "%u FAILED\n" : "all good\n", gFailures);
    return gFailures ? 1 : 0;
}
