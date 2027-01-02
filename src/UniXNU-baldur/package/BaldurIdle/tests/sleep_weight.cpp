// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of SleepWeight.h.
#include <cstdio>
#include <cstdlib>
#include "SleepWeight.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_idle;

int main()
{
    Weighed w = {};
    CHECK(w.milliwatts() == 0);
    CHECK(w.add({9000000, 4400, 1000, 0}, {8998333, 4400, 41000, 0}));                // 150 mA for 40 s at 4.4 V
    CHECK(w.milliwatts() == 660 && w.uah == 1667 && w.ms == 40000 && w.times == 1);
    CHECK(w.add({8998333, 4400, 50000, 0}, {8998333, 4400, 90000, 0}));               // nothing for as long: half on the mean, the time between does not count
    CHECK(w.milliwatts() == 330 && w.ms == 80000 && w.times == 2);
    CHECK(!w.add({9000000, 4400, 5, 0}, {8000000, 4400, 5, 0}) && !w.add({0, 4400, 1, 0}, {8000000, 4400, 5, 0}) && !w.add({9000000, 4400, 1, 0}, {-1, 4400, 5, 0}) &&
          !w.add({9000000, 0, 1, 0}, {8000000, 4400, 5, 0}) && w.times == 2 && w.milliwatts() == 330);
    Weighed fed = {};
    CHECK(fed.add({9000000, 4400, 0, 0}, {9010000, 4400, 36000, 0}) && fed.milliwatts() == -4400);      // charged meanwhile: it shows, and is not made nice
    Weighed most = {};
    for (int n = 0; n < 100; ++n) CHECK(most.add({20000000, 4600, 0, 0}, {1, 4600, 3600000, 0}));       // no overflow
    CHECK(most.milliwatts() > 91000 && most.milliwatts() < 93000);
    Weighed high = {};                                                          // the counter above "full": added up, but not to be believed
    CHECK(!high.sure());
    CHECK(high.add({8900000, 4400, 0, 9154000}, {8890000, 4400, 36000, 9154000}) && high.sure() && high.above == 0);
    CHECK(high.add({9154000, 4400, 0, 9154000}, {9150000, 4400, 36000, 9154000}) && high.sure());
    CHECK(high.add({9226000, 4400, 0, 0}, {9178000, 4400, 36000, 0}) && high.sure());     // full not known: nothing to say against it
    CHECK(high.add({9226000, 4400, 0, 9154000}, {9178000, 4400, 36000, 9154000}) && !high.sure() && high.above == 1 && high.times == 4);
    CHECK(weighedKind(false, false, false) == kInWfi && weighedKind(true, false, false) == kInRetention && weighedKind(true, true, false) == kInDeepest &&
          weighedKind(true, true, true) == kWithLists);
    std::puts("sleep_weight: ok");
    return 0;
}
