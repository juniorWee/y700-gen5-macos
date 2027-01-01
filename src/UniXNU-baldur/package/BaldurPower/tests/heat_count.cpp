// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: scripts/run-host-tests.sh heat_count. HeatCount.h beside the rule it watches: heat_rule.inc and heat_names.inc are lines of BaldurCpuFreq.cpp, cut
// out by the runner, so that what is counted here is what the kernel does. Every number is worked out a second time, from the whole record at once.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../HeatCount.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace {
#include "heat_names.inc"                                                   // kNoTemp .. kEmergency, kWarmBattery, kHotBattery, kSaving
}
static uint32_t iceland_pm_lpm;
static int gTemps[2];
static int32_t temps[2] = {-1000, -1000};
static int hottest(unsigned d) { return gTemps[d]; }
static struct { uint64_t warm[2]; } gLoads;
static baldur_heat::Watch gHeat;

struct Rule {                                                               // the variables of worker() that its rule uses
    uint32_t top[2] = {27, 26}, ceiling[2] = {27, 26}, now[2] = {27, 26}, set[2] = {27, 26}, battery = 100;
    int lastTemp[2] = {kNoTemp, kNoTemp};
    unsigned tick = 0;
    bool rested = false;
    void look(uint64_t ms, bool rest)
    {
#include "heat_rule.inc"                                                    // the loop over both clusters, with the call of the counter
        rested = rest;
        ++tick;
    }
};

struct Seen { uint64_t ms; int t; uint32_t before, given, allowed, other; };
struct Whole { unsigned drops = 0, steps = 0; uint64_t low = 0, back = 0, step = 0, blind = 0, held[4] = {}; std::vector<baldur_heat::Drop> list; };

// The same numbers from the record, one question after the other.
static Whole again(const std::vector<Seen> &r, uint32_t top)
{
    using namespace baldur_heat;
    Whole w;
    std::vector<size_t> at;
    int read = 0;                                                           // the last temperature there was
    for (size_t i = 0; i < r.size(); ++i) {
        if (r[i].t >= 1040 && r[i].before > 1) at.push_back(i);
        if (r[i].t >= 1000 && read < 1000) ++w.steps;
        if (r[i].t != kNoTemp) read = r[i].t;
        if (i + 1 == r.size()) break;
        const uint64_t passed = r[i + 1].ms - r[i].ms;
        if (r[i].t >= 1000 && r[i].t < 1040) w.step += passed;
        if (r[i].t == kNoTemp) w.blind += passed;
        else w.held[r[i + 1].given < r[i].allowed ? Work : r[i].allowed < r[i].other ? Heat : r[i].other < top ? Others : Top] += passed;
    }
    w.drops = unsigned(at.size());
    uint32_t goal = 0;
    bool over = true;
    for (size_t n = 0; n < at.size(); ++n) {
        const size_t i = at[n], next = n + 1 < at.size() ? at[n + 1] : r.size();
        const uint32_t mine = r[i].before;
        goal = over ? mine : std::max(goal, mine);
        Drop d{r[i].ms, r[i].t, 0, r[i].before, r[i].given, goal, 0, 0, false};
        size_t up = i, back = i;
        while (up < next && r[up].allowed == 1) ++up;
        for (back = up; back < next && r[back].allowed < std::min(goal, r[back].other);) ++back;
        over = back < next;
        const size_t end = back < next ? back : next < r.size() ? next : r.size() - 1;
        for (size_t k = i; k <= end && k < next; ++k) d.peak = std::max(d.peak, r[k].t);
        d.lowMs = uint32_t(r[std::min(up, end)].ms - r[i].ms), d.backMs = uint32_t(r[end].ms - r[i].ms), d.cut = !over;
        w.low += d.lowMs, w.back += d.backMs;
        if (over || next < r.size()) w.list.push_back(d);                   // else it is still open
    }
    return w;
}

static uint32_t gRandom = 1;
static uint32_t dice(uint32_t n) { return gRandom = gRandom * 1664525u + 1013904223u, (gRandom >> 8) % n; }

// A run of the rule with the temperatures that `heat` makes; reports every `minute` looks, as the kernel's.
template <class Heat> static unsigned compare(unsigned looks, unsigned minute, bool others, Heat heat)
{
    static uint64_t ms = 5000;                                              // the counter goes on, as in the kernel
    Rule rule;
    std::vector<Seen> r[2];
    Whole sum[2];
    gHeat = {};
    bool rest = false;
    for (unsigned n = 0; n < looks; ++n) {
        ms += 250 + (dice(20) ? 0 : dice(40));
        if (others && !dice(400)) rest = !rest;
        if (others && !dice(400)) iceland_pm_lpm ^= 1;
        if (others && !dice(200)) rule.battery = dice(3) == 0 ? 55 : dice(2) ? 78 : 100;
        for (unsigned d = 0; d < 2; ++d) gTemps[d] = heat(d, rule.now[d], n), rule.set[d] = dice(3) ? rule.now[d] : 1 + dice(rule.now[d]);
        uint32_t before[2] = {rule.now[0], rule.now[1]};
        rule.look(ms, rest);
        for (unsigned d = 0; d < 2; ++d) {
            CHECK(temps[d] == gTemps[d]);                                      // the sysctl-visible sensor copy matches this look
            const uint32_t low = rule.top[d] / 3, warm = rule.top[d] * rule.battery / 100;
            uint32_t other = std::min(rule.ceiling[d], std::max(warm, low));                // written anew, not taken from the header
            if (iceland_pm_lpm) other = std::min(other, rule.top[d] * kSaving[d] / 100);
            if (rest) other = std::min(other, low);
            CHECK(rule.now[d] <= other);                                                    // the rule allows no more than that
            r[d].push_back({ms, gTemps[d], before[d], rule.set[d], rule.now[d], other});
        }
        if ((n + 1) % minute && n + 1 < looks) continue;
        gHeat.take();
        for (unsigned d = 0; d < 2; ++d) {
            const auto &c = gHeat.taken(d);
            CHECK(!gHeat.of(d).drops && !gHeat.of(d).over && !gHeat.of(d).lowMs && !gHeat.of(d).peak);
            sum[d].drops += c.drops, sum[d].steps += c.steps, sum[d].low += c.lowMs, sum[d].back += c.backMs, sum[d].step += c.stepMs, sum[d].blind += c.blindMs;
            for (int h = 0; h < 4; ++h) sum[d].held[h] += c.held[h];
            CHECK(c.over <= baldur_heat::kKept);
            for (unsigned k = 0; k < c.over; ++k) sum[d].list.push_back(c.list[k]);
        }
        // the report as text says the same, line by line, and ends
        char line[480];
        unsigned sums = 0, listed[2] = {};
        while (gHeat.next(line, sizeof line)) {
            const int length = int(strlen(line));
            CHECK(length < 440 && line[length - 1] == '\n' && strchr(line, '\n') == line + length - 1);
            unsigned d, report, count;
            unsigned long long to;
            if (sscanf(line, "BALDUR Heat: report %u to %llu ms, cluster %u: %u drops", &report, &to, &d, &count) == 4) {
                CHECK(d == sums++ && report == n / minute + 1 && to == ms && count == gHeat.taken(d).drops);
                continue;
            }
            CHECK(sscanf(line, "BALDUR Heat: report %u, cluster %u drops:", &report, &d) == 2 && d + 1 == sums && report == n / minute + 1);
            for (const char *p = strchr(line, ':') + 1, *q = strchr(p, ':') + 1; (p = strchr(q, ';')); q = p + 1) {
                unsigned long long at;
                unsigned allowed, given, t, t1, peak, peak1, low, back;
                const auto &x = gHeat.taken(d).list[listed[d]++];
                CHECK(sscanf(q, " %llu %u/%u %u.%u>%u.%u %u %u", &at, &allowed, &given, &t, &t1, &peak, &peak1, &low, &back) == 9);
                CHECK(at == x.ms && allowed == x.allowed && given == x.given && int(10 * t + t1) == x.temperature && int(10 * peak + peak1) == x.peak && low == x.lowMs && back == x.backMs);
                CHECK((p[-1] == '+') == x.cut);
            }
        }
        CHECK(sums == 2 && listed[0] == gHeat.taken(0).over && listed[1] == gHeat.taken(1).over);
    }
    unsigned drops = 0;
    for (unsigned d = 0; d < 2; ++d) {
        const Whole w = again(r[d], rule.top[d]);
        CHECK(w.drops == sum[d].drops && w.steps == sum[d].steps && w.low == sum[d].low && w.back == sum[d].back && w.step == sum[d].step && w.blind == sum[d].blind);
        uint64_t all = w.blind;
        for (int h = 0; h < 4; ++h) { CHECK(w.held[h] == sum[d].held[h]); all += w.held[h]; }
        CHECK(all == r[d].back().ms - r[d].front().ms);                                     // every millisecond has one holder
        CHECK(w.list.size() == sum[d].list.size());
        for (size_t k = 0; k < w.list.size(); ++k) {
            const auto &a = w.list[k], &b = sum[d].list[k];
            CHECK(a.ms == b.ms && a.temperature == b.temperature && a.peak == b.peak && a.allowed == b.allowed && a.given == b.given && a.goal == b.goal && a.lowMs == b.lowMs && a.backMs == b.backMs && a.cut == b.cut);
        }
        drops += w.drops;
    }
    iceland_pm_lpm = 0;
    return drops;
}

// A count without the rule: temperature, given, allowed, what the rest allows.
static baldur_heat::Count feed(std::vector<Seen> v, uint64_t from = 1000)
{
    baldur_heat::Count c;
    for (const Seen &x : v) c.look({from + x.ms, x.t, x.given, x.allowed, x.other, 26});
    return c;
}

int main()
{
    using namespace baldur_heat;
    char line[480];
    int n;
    {
        Rule rule;
        gTemps[0] = 612, gTemps[1] = 947;
        rule.look(1000, false);
        CHECK(temps[0] == 612 && temps[1] == 947);
        gHeat = {};
    }
    // By hand, cluster 1 (26 levels): 104.3 C, one more hot look, then cool. 1, 1, then four levels a look: 5, 9, 13, 17, 21, 25, 26.
    {
        Rule rule;
        rule.tick = 100;
        const int t[] = {700, 1043, 1051, 700, 700, 700, 700, 700, 700, 700, 700};
        const uint32_t allowed[] = {26, 1, 1, 5, 9, 13, 17, 21, 25, 26, 26};
        for (unsigned k = 0; k < 11; ++k) {
            gTemps[0] = 500, gTemps[1] = t[k];
            rule.look(100000 + 250 * k, false);
            CHECK(rule.now[1] == allowed[k] && rule.now[0] == 27);
            rule.set[1] = rule.now[1];
        }
        CHECK(!gHeat.next(line, sizeof line));
        gHeat.take();
        const Count &c = gHeat.taken(1);
        CHECK(c.drops == 1 && c.over == 1 && c.steps == 1 && c.stepMs == 0 && c.lowMs == 500 && c.backMs == 2000 && c.peak == 1051);
        CHECK(c.held[Work] == 0 && c.held[Heat] == 2000 && c.held[Others] == 0 && c.held[Top] == 500 && !c.blindMs);
        const char *const wanted[] = {       // read_drops.py --test reads the same lines
            "BALDUR Heat: report 1 to 102500 ms, cluster 0: 0 drops to level 1, 0 ms there, 0 ms until back; 100 C 0 times, 0 ms; highest 50.0 C; "
            "held by the work 0, heat 0, battery or saving 0, nothing 2500, not known 0 ms; 0 over, open since 0 ms\n",
            "BALDUR Heat: report 1 to 102500 ms, cluster 1: 1 drops to level 1, 500 ms there, 2000 ms until back; 100 C 1 times, 0 ms; highest 105.1 C; "
            "held by the work 0, heat 2000, battery or saving 0, nothing 500, not known 0 ms; 1 over, open since 0 ms\n",
            "BALDUR Heat: report 1, cluster 1 drops: 100250 26/26 104.3>105.1 500 2000;\n"};
        for (const char *w : wanted) { const bool more = gHeat.next(line, sizeof line); CHECK(more && !strcmp(line, w)); }
        CHECK(!gHeat.next(line, sizeof line));
    }
    // A second drop on the way back: the first is cut, the second goes back as far as the first had to. The report in between loses nothing and says that one is open.
    {
        Rule rule;
        rule.tick = 100, gHeat = {};
        const int t[] = {700, 1040, 700, 700, 1045, 900, 900, 700, 700, 700, 700, 700, 700, 700};
        for (unsigned k = 0; k < 14; ++k) {
            gTemps[0] = 500, gTemps[1] = t[k], rule.look(1000 + 250 * k, false), rule.set[1] = rule.now[1];
            if (k != 5) continue;
            gHeat.take();
            const Count &c = gHeat.taken(1);
            CHECK(c.drops == 2 && c.over == 1 && c.list[0].cut && c.list[0].lowMs == 250 && c.list[0].backMs == 750);
            for (unsigned l = 0; l < 2; ++l) { const bool more = gHeat.next(line, sizeof line); CHECK(more); }
            CHECK(strstr(line, "; 1 over, open since 2000 ms\n"));
        }
        gHeat.take();                                                       // with a line of the first report untold: it is gone, and nothing is told twice
        const Count &c = gHeat.taken(1);
        CHECK(!c.drops && c.over == 1 && c.list[0].ms == 2000 && c.list[0].allowed == 9 && c.list[0].goal == 26 && !c.list[0].cut);
        CHECK(c.list[0].lowMs == 750 && c.list[0].backMs == 2250 && c.lowMs == 500);        // 1, 1, 1, then 5 .. 25, 26
        const bool more = gHeat.next(line, sizeof line);
        CHECK(more && !strncmp(line, "BALDUR Heat: report 2 to 4250 ms, cluster 0:", 44));
    }
    // 103.9 C between two hot looks, with level 1 kept: one drop.                       ms, t, -, given, allowed, other
    {
        const Count c = feed({{0, 900, 0, 26, 26, 26}, {250, 1040, 0, 26, 1, 26}, {500, 1039, 0, 1, 1, 26}, {750, 1040, 0, 1, 1, 26}, {1000, 900, 0, 1, 26, 26}});
        CHECK(c.drops == 1 && c.over == 1 && c.lowMs == 750 && c.backMs == 750 && c.steps == 1 && c.stepMs == 250 && c.list[0].given == 26);
    }
    // Hot at the very first look: a drop, from the level the cluster had. The work had it at 1 already: a drop of what is allowed, told as given 1.
    {
        Count c = feed({{0, 1050, 0, 20, 1, 26}, {250, 700, 0, 1, 20, 26}});
        CHECK(c.drops == 1 && c.over == 1 && c.list[0].allowed == 20 && c.list[0].backMs == 250);
        c = feed({{0, 700, 0, 1, 26, 26}, {250, 1050, 0, 1, 1, 26}, {500, 700, 0, 1, 26, 26}});
        CHECK(c.drops == 1 && c.list[0].allowed == 26 && c.list[0].given == 1);
    }
    // The battery takes the rest down to 20 while a drop is open: 20 is all there is, so it is over. Up again to 26 meanwhile: 26 it has to be.
    {
        Count c = feed({{0, 700, 0, 26, 26, 26}, {250, 1040, 0, 26, 1, 26}, {500, 700, 0, 1, 19, 20}, {750, 700, 0, 19, 20, 20}});
        CHECK(c.over == 1 && c.list[0].goal == 26 && c.list[0].backMs == 500 && !c.list[0].cut);
        c = feed({{0, 700, 0, 26, 26, 26}, {250, 1040, 0, 26, 1, 26}, {500, 700, 0, 1, 20, 20}, {750, 700, 0, 20, 26, 26}});
        CHECK(c.over == 1 && c.list[0].backMs == 250);
        c = feed({{0, 700, 0, 26, 26, 26}, {250, 1040, 0, 26, 1, 26}, {500, 700, 0, 1, 20, 26}, {750, 700, 0, 20, 26, 26}});
        CHECK(c.over == 1 && c.list[0].backMs == 500);
    }
    // No reading between two at 100 C: one step, and the time is nobody's. A level that was at 1 without heat: no drop.
    {
        Count c = feed({{0, 1000, 0, 26, 23, 26}, {250, kNoTemp, 0, 23, 8, 26}, {500, 1000, 0, 8, 8, 26}, {750, 700, 0, 8, 9, 26}});
        CHECK(c.steps == 1 && c.stepMs == 500 && c.blindMs == 250 && c.held[Heat] == 500 && !c.drops);
        c = feed({{0, kNoTemp, 0, 9, 9, 26}, {250, kNoTemp, 0, 9, 9, 26}, {500, 700, 0, 9, 1, 1}, {750, 700, 0, 1, 1, 1}});
        CHECK(!c.drops && !c.lowMs && !c.backMs && !c.steps && c.held[Others] == 250 && c.blindMs == 500);
    }
    // Sleep in the middle of a drop: it ends with the last look before, and the hours are not its.
    {
        const Count c = feed({{0, 700, 0, 26, 26, 26}, {250, 1040, 0, 26, 1, 26}, {500, 1040, 0, 1, 1, 26}, {9000000, 400, 0, 1, 26, 26}, {9000250, 400, 0, 26, 26, 26}});
        CHECK(c.drops == 1 && c.over == 1 && c.list[0].cut && c.list[0].backMs == 250 && c.lowMs == 250 && c.backMs == 250 && c.blindMs == 8999500 && c.held[Top] == 500);
    }
    // Low Power Mode comes with the drop and goes before the way back is over: 26 it has to be. A pause does not hide a drop from 26 that the work did not use.
    {
        Count c = feed({{0, 700, 0, 26, 26, 26}, {250, 1040, 0, 26, 1, 13}, {500, 700, 0, 1, 5, 26}, {750, 700, 0, 5, 13, 26}, {1000, 700, 0, 13, 26, 26}});
        CHECK(c.over == 1 && c.list[0].backMs == 750 && c.list[0].goal == 26);
        c = feed({{0, 700, 0, 1, 26, 26}, {90000, 1040, 0, 1, 1, 26}});
        CHECK(c.drops == 1);
        c = feed({{0, 1040, 0, 26, 1, 26}, {90000, 1040, 0, 26, 1, 26}});       // refused all the time: allowed was 1 and stays 1
        CHECK(c.drops == 1);
    }
    // More drops than there is room for: told as over, not listed, nothing written behind the list. The longest line there can be, and a buffer that is too small.
    {
        Count c;
        uint64_t ms = 0;
        c.look({ms, 700, 26, 26, 26, 26});
        for (unsigned k = 0; k < 2 * kKept + 1; ++k) c.look({ms += 250, 1040, 26, 1, 26, 26}), c.look({ms += 250, 700, 1, 26, 26, 26});
        CHECK(c.drops == 2 * kKept + 1 && c.over == 2 * kKept + 1);
        unsigned told = 0;
        for (unsigned from = 0; c.listed(line, sizeof line, 1, 1, from); from += kALine)
            for (const char *p = line; (p = strchr(p, ';')); ++p) ++told;
        CHECK(told == kKept);
        for (Drop &d : c.list) d = {~0ull, 1299, 1299, 26, 26, 26, ~0u, ~0u, true};
        c.drops = c.steps = c.over = c.lowMs = c.backMs = c.stepMs = c.blindMs = ~0u, c.peak = 1299;
        for (uint32_t &h : c.held) h = ~0u;
        n = c.listed(line, sizeof line, 1, ~0u, 0);
        CHECK(n == int(strlen(line)) && n < 479 && line[n - 1] == '\n');
        c.look({ms += 250, 1040, 26, 1, 26, 26});
        n = c.sums(line, sizeof line, 1, ~0u);
        CHECK(n == int(strlen(line)) && n < 479 && line[n - 1] == '\n' && !strstr(line, "since 0 ms"));
        for (unsigned long size = 1; size < 480; ++size) {
            std::vector<char> small(size);                                  // the sanitizer watches its end
            n = c.listed(small.data(), size, 1, 1, 0);
            CHECK(n >= 0 && n == int(strlen(small.data())));
            n = c.sums(small.data(), size, 1, 1);
            CHECK(n == int(strlen(small.data())));
        }
    }
    // The rule under made-up heat, twice worked out.
    int body[2] = {600, 600};
    unsigned drops = compare(200000, 240, false, [&](unsigned d, uint32_t level, unsigned) {             // a chip that warms with its level
        body[d] += (int(500 + level * 26) - body[d]) / 3 + int(dice(120)) - 45;
        return body[d];
    });
    drops += compare(200000, 240, true, [&](unsigned d, uint32_t level, unsigned) {                       // and battery, saving, dark panel beside it
        body[d] += (int(500 + level * 26) - body[d]) / 3 + int(dice(140)) - 45;
        return dice(500) ? body[d] : kNoTemp;
    });
    const unsigned wild = compare(100000, 20, true, [&](unsigned, uint32_t, unsigned) { return dice(20) ? 700 + int(dice(420)) : int(kNoTemp); });   // no chip does this
    CHECK(drops > 500 && wild > 1000);
    std::printf("ok: %u and %u drops counted twice\n", drops, wild);
}
