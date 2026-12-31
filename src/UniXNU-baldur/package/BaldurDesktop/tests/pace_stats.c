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
    CHECK(pace_pauses(&l, 0, 1000000) == 847000 && !pace_pauses(&l, 0, 100000) && !pace_pauses(&l, 2000000, 3000000));
    PaceGap top[12];
    CHECK(pace_top_gaps(&l, 0, 1000000, 6000, top) == 5 && pace_top_gaps(&l, 0, 100000, 20000, top) == 1 && top[0].us == 28000);
    CHECK(!pace_top_gaps(&l, 2000000, 3000000, 13000, top));
    static PaceList many;                 // thirty gaps of 13 to 42 ms and one pause: the twelve longest are those from 31 ms on, in order of time
    uint64_t at = 1000;
    for (unsigned i = 0; i <= 30; ++i) many.at[many.count++].us = at, at += 13000 + 1000 * (i * 7 % 30);
    many.at[many.count++].us = at + 400000;
    CHECK(pace_top_gaps(&many, 0, 2000000, 13000, top) == 30);
    uint32_t seen = 0;
    for (unsigned i = 0; i < 12; ++i) {
        CHECK(top[i].us >= 31000 && top[i].us <= 42000 && !(seen & 1u << (top[i].us / 1000 - 31)) && (!i || top[i].at > top[i - 1].at));
        seen |= 1u << (top[i].us / 1000 - 31);
    }
    CHECK(seen == 0xfff);
    many.count = 0, at = 1000;           // twelve gaps of 20 ms and then the longest of all: it takes the place of the last of them
    for (unsigned i = 0; i < 14; ++i) many.at[many.count++].us = at, at += i == 12 ? 138000 : 20000;
    CHECK(pace_top_gaps(&many, 0, 2000000, 13000, top) == 13 && top[11].us == 138000 && top[11].at == 241000);
    for (unsigned i = 0; i < 11; ++i) CHECK(top[i].us == 20000 && top[i].at == 1000 + 20000 * i);
    pace_gaps(&many, 0, 2000000, 13000);
    CHECK(pace_late(&many, 0, 2000000) == 13 && pace_late(&many, 0, 2000000) == pace_sum(&many, 0, 2000000).late60 && !pace_late(&many, 2000000, 3000000));
    CHECK(pace_late(&l, 0, 1000000) == pace_sum(&l, 0, 1000000).late60);
    PaceSum all = {0};
    pace_add(&all, pace_sum(&l, 0, 100000));
    pace_add(&all, pace_sum(&l, 0, 100000));
    CHECK(all.pictures == 10 && all.longest == 28000 && all.late120 == 4);
    pace_print("a tap", all);
    pace_total("taps", all, 2);
    puts("ok");
    return 0;
}
