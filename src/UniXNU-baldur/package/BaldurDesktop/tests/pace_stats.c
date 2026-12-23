// SPDX-License-Identifier: BSD-2-Clause-Patent
// xcrun clang -O1 -Wall -Wextra -fsanitize=address,undefined package/BaldurDesktop/tests/pace_stats.c -o /tmp/pace && /tmp/pace
#include "../pace/PaceStats.h"
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); return 1; } } while (0)
int main(void)
{
    static PaceList l;
    char text[] = "lost 3\n1000 2000 0\n7000 1000 1\n19000 1500 1\nrubbish\n25000 1500 1\n53000 1000 1\n900000 500 1\n906000 500 0\n5 5\n";
    pace_parse(&l, text);
    CHECK(l.count == 7 && l.lost == 3 && l.at[2].us == 19000 && l.at[2].waited == 1500);
    PaceSum s = pace_sum(&l, 500, 1000000);
    CHECK(s.pictures == 7 && s.first == 500 && s.pauses == 1 && s.moving == 58000 && s.longest == 28000 && s.late120 == 2 && s.late60 == 1 && s.apart == 5 && s.waited == 8000);
    CHECK(s.kinds[0] == 3 && s.kinds[1] == 1 && s.kinds[4] == 1);
    s = pace_sum(&l, 7000, 19000);
    CHECK(s.pictures == 1 && !s.first && !s.moving && !s.longest);
    s = pace_sum(&l, 2000000, 3000000);
    CHECK(!s.pictures);
    pace_print("nothing", s);
    uint32_t length = 0;
    const uint64_t begins = pace_longest(&l, 0, 100000, &length);
    CHECK(length == 28000 && begins && pace_sum(&l, begins, begins + length + 1).pictures == 2);
    CHECK(!pace_longest(&l, 2000000, 3000000, &length) && !length);
    PaceSum all = {0};
    pace_add(&all, pace_sum(&l, 0, 100000));
    pace_add(&all, pace_sum(&l, 0, 100000));
    CHECK(all.pictures == 10 && all.longest == 28000 && all.late120 == 4);
    pace_print("a tap", all);
    pace_total("taps", all, 2);
    puts("ok");
    return 0;
}
