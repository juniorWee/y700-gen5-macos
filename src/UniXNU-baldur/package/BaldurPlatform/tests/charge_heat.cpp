// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. charge_heat.cpp -o charge_heat && ./charge_heat
#include <cstdio>
#include <cstdlib>
#include "BaldurChargeHeat.h"
using namespace baldur_charge_heat;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// "qcom,thermal-mitigation" of this tablet's device tree, mA.
constexpr int32_t kAndroid[] = {12400, 12400, 12000, 11500, 11000, 10500, 10000, 9500, 9000, 8500, 8000, 7000, 6000, 5000, 4000, 3000, 2500, 2000, 1500, 500};
bool step(int32_t ma)
{
    for (int32_t a : kAndroid) if (a == ma) return true;
    return false;
}

// A battery manager that keeps property 10, and what it was sent.
struct Firmware {
    int32_t limit = 12400000, maximum = 12400000;
    bool refuses = false, ignores = false, silent = false;
    unsigned sets = 0, gets = 0;
    int32_t lastSet = 0;
};
struct Run {
    Keeper keeper;
    Firmware fw;
    uint64_t now = 100000;
    unsigned events[6] = {};
    bool mayWrite = true;
    void pass()
    {
        Request r = {};
        for (int n = 0; n < 8 && keeper.next(now, mayWrite, &r); ++n) {
            CHECK(r.word[0] == 0 && (r.word[1] == kIdLimit || r.word[1] == kIdMaximum));
            bool ok = !fw.silent;
            int32_t value = 0;
            if (r.opcode == 0x31) {
                const int32_t ma = int32_t(r.word[2]) / 1000;
                CHECK(mayWrite && r.word[1] == kIdLimit && r.word[2] % 1000 == 0);
                CHECK(ma >= kLastMa && ma <= kFirstMa && ma <= fw.maximum / 1000 && (step(ma) || ma == fw.maximum / 1000));
                ++fw.sets;
                fw.lastSet = ma;
                ok = ok && !fw.refuses;
                if (ok && !fw.ignores) fw.limit = int32_t(r.word[2]);
            } else {
                CHECK(r.opcode == 0x30 && r.word[2] == 0);
                ++fw.gets;
                value = r.word[1] == kIdLimit ? fw.limit : fw.maximum;
            }
            ++events[unsigned(keeper.answered(ok, value, now))];
            now += 10;
        }
    }
    // As the driver does it: a reading every 20 s, the messages in between.
    void minutes(int m, int32_t deci) { for (int n = 0; n < m * 3; ++n, now += 20000) keeper.reading(deci), pass(); }
    unsigned count(Event e) const { return events[unsigned(e)]; }
};

int main()
{
    for (int n = 0; n < kCount; ++n) {                              // the table itself
        CHECK(step(kRows[n].ma));
        if (n) CHECK(kRows[n].deci > kRows[n - 1].deci && kRows[n].ma < kRows[n - 1].ma);
    }
    // Never above the lowest step Android was seen to use, at each temperature where one was seen (battery, tenths; mA).
    constexpr struct {int32_t deci, ma;} seen[] = {{295, 8000}, {297, 8000}, {309, 6000}, {315, 6000}, {337, 4000}, {341, 4000}, {347, 3000},
                                                   {355, 3000}, {361, 3000}, {371, 3000}, {383, 3000}, {407, 6000}};
    for (const auto &s : seen) {
        const int row = rowFor(-1, s.deci);
        CHECK(row >= 0 && kRows[row].ma <= s.ma);
    }
    CHECK(rowFor(-1, 257) == -1 && rowFor(-1, -100) == -1 && rowFor(-1, 289) == -1 && rowFor(-1, 290) == 0);
    CHECK(rowFor(-1, 410) == kCount - 1 && rowFor(-1, 900) == kCount - 1 && rowFor(-1, kUnknown) == kCount - 1);
    for (int32_t deci = -200; deci < 700; ++deci)                   // hotter is never more, wherever it comes from
        for (int before = -1; before < kCount; ++before) {
            CHECK(rowFor(before, deci) >= rowFor(-1, deci) && rowFor(before, deci + 1) >= rowFor(before, deci));
            CHECK(rowFor(before, deci) == rowFor(-1, deci) || rowFor(before, deci) <= before);
        }

    Run warm;                                                       // up and down again, each step once, left 2 C lower
    warm.minutes(3, 257);
    CHECK(warm.fw.sets == 0 && warm.count(Event::Surveyed) == 1 && warm.keeper.maximum == 12400 && !warm.keeper.mustUndo());
    for (int32_t deci = 257; deci <= 460; ++deci) warm.minutes(1, deci);
    CHECK(warm.fw.limit == 500000 && warm.fw.sets == unsigned(kCount) && warm.count(Event::Applied) == unsigned(kCount));
    warm.minutes(1, 391);
    CHECK(warm.fw.limit == 500000);
    warm.minutes(1, 389);
    CHECK(warm.fw.limit == 3000000 && warm.keeper.mustUndo() && warm.keeper.undo().word[2] == 12400000u && warm.keeper.undo().word[1] == 10);
    for (int32_t deci = 389; deci >= 260; --deci) warm.minutes(1, deci);
    CHECK(warm.fw.limit == 12400000 && warm.fw.sets == 2u * kCount && !warm.keeper.mustUndo() && warm.count(Event::Failed) == 0);
    const unsigned sets = warm.fw.sets;                             // a temperature that swings around a border: one message, not one a swing
    for (int n = 0; n < 60; ++n) warm.minutes(1, n & 1 ? 406 : 414);
    CHECK(warm.fw.sets == sets + 1 && warm.fw.limit == 500000);

    Run look;                                                       // level 1: reads, never writes, tells what the firmware does by itself
    look.mayWrite = false;
    look.minutes(10, 460);
    CHECK(look.fw.sets == 0 && look.fw.limit == 12400000 && look.count(Event::Surveyed) == 1 && look.count(Event::Changed) == 0);
    look.fw.limit = 2000000;
    look.minutes(3, 460);
    CHECK(look.count(Event::Changed) == 1 && look.keeper.now == 2000 && look.fw.sets == 0 && !look.keeper.mustUndo());

    Run left;                                                       // a hot macOS that stopped without a word left 0.5 A behind
    left.fw.limit = 500000;
    left.minutes(2, 250);
    CHECK(left.fw.limit == 12400000 && left.fw.sets == 1);
    left.keeper.reading(420);                                       // the battery manager restarts and forgets: told again
    left.pass();
    CHECK(left.fw.limit == 500000);
    left.fw.limit = 12400000;
    left.minutes(3, 420);
    CHECK(left.fw.limit == 500000 && left.count(Event::Changed) == 1);
    left.fw.limit = 12400000;
    left.keeper.restart();
    left.minutes(1, 420);
    CHECK(left.fw.limit == 500000 && left.count(Event::Surveyed) == 2);

    Run small;                                                      // a firmware that allows less than Android's first step
    small.fw.limit = small.fw.maximum = 5000000;
    small.minutes(3, 300);
    CHECK(small.fw.sets == 0);
    small.minutes(3, 360);
    small.minutes(3, 300);
    CHECK(small.fw.limit == 5000000 && small.fw.sets == 2 && small.fw.lastSet == 5000);

    Run none;                                                       // no such property, or nonsense: never written
    none.fw.silent = true;
    none.minutes(30, 460);
    CHECK(none.fw.sets == 0 && none.fw.gets == kTries && none.count(Event::NotHere) == 1);
    Run zero;
    zero.fw.maximum = 0;
    zero.minutes(30, 460);
    CHECK(zero.fw.sets == 0 && zero.count(Event::NotHere) == 1);

    Run deaf;                                                       // a refused or ignored step: tried again every 30 s, no flood
    deaf.fw.refuses = true;
    deaf.minutes(10, 460);
    CHECK(deaf.fw.limit == 12400000 && deaf.count(Event::Failed) >= 14 && deaf.fw.sets <= 21);
    deaf.fw.refuses = false, deaf.fw.ignores = true;
    deaf.minutes(10, 460);
    CHECK(deaf.fw.sets <= 42 && deaf.count(Event::Applied) == 0);
    deaf.fw.ignores = false;
    deaf.minutes(1, 460);
    CHECK(deaf.fw.limit == 500000 && deaf.count(Event::Applied) == 1);

    Run blind;                                                      // no temperature: as a hot battery
    blind.minutes(1, kUnknown);
    CHECK(blind.fw.limit == 500000);
    std::printf("OK: %d rows, 12.4 A below %d.%d C, 0.5 A from %d.%d C\n", kCount, kRows[0].deci / 10, kRows[0].deci % 10, kRows[kCount - 1].deci / 10,
                kRows[kCount - 1].deci % 10);
    return 0;
}
