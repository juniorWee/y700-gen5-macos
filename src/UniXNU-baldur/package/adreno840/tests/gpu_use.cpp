// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. gpu_use.cpp -o gpu_use && ./gpu_use
#include <cstdio>
#include <cstdlib>
#include "GpuUse.h"
using namespace baldur_use;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main()
{
    static Books b;
    int one, two, many[kRows];
    CHECK(b.open(&one, 1) && b.open(&two, 2));
    b.job(1, 3000, 10), b.job(2, 1000, 20), b.job(1, 2000, 30), b.job(0, 4000, 40), b.job(9, 0, 50);       // 0: the display's own turn, nobody's
    CHECK(b.row[0].us == 5000 && b.row[0].last == 30 && b.row[0].changed && b.row[1].us == 1000);
    CHECK(b.jobs == 5 && b.window(100000) == 10 && !b.jobs && b.window(100000) == 0);
    b.job(2, 0, 15);                            // given before the newest; no time, and still to be told
    CHECK(b.row[1].last == 20 && b.jobs == 1);
    b.job(1, 5000000, 60);
    CHECK(b.window(1000000) == 100 && b.window(0) == 0);
    CHECK(b.close(&one) && !b.close(&one));
    b.job(1, 7, 70);                            // a job that ends after its connection
    CHECK(b.row[0].us == 0 && !b.row[0].changed);
    CHECK(b.open(&one, 3) && b.row[0].us == 0);                                 // the row starts anew
    b.job(3, 8, 80);
    CHECK(b.row[0].us == 8);
    for (uint32_t i = 0; i < kRows - 2; ++i) CHECK(b.open(&many[i], 10 + i));
    CHECK(!b.open(&many[kRows - 1], 999));                                      // full: refused, and its jobs still count for the whole
    (void)b.window(0);
    b.job(999, 500, 90);
    CHECK(b.window(1000) == 50);
    std::puts("all passed");
}
