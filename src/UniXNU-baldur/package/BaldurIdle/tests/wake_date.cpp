// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of WakeDate.h: every day from 2020 to 2200 against this Mac's own calendar, and what a wish does to the length of a sleep.
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include "IdlePolicy.h"
#include "WakeDate.h"
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace baldur_idle;

int main()
{
    unsigned days = 0;
    for (time_t t = 1577836800 + 3661; ; t += 86400 - 1, ++days) {                                  // 2020-01-01 01:01:01; each a second earlier in its day
        struct tm u = {};
        gmtime_r(&t, &u);
        if (u.tm_year + 1900 > 2200) break;
        const Date d = {uint32_t(u.tm_year + 1900), uint32_t(u.tm_mon + 1), uint32_t(u.tm_mday), uint32_t(u.tm_hour), uint32_t(u.tm_min), uint32_t(u.tm_sec)};
        CHECK(secondsOf(d) == t);
    }
    CHECK(days > 66000);
    CHECK(!secondsOf({}) && !secondsOf({0, 1, 1, 0, 0, 0}) && !secondsOf({2027, 13, 1, 0, 0, 0}) && !secondsOf({2027, 1, 0, 0, 0, 0}) && !secondsOf({2027, 1, 1, 24, 0, 0}));

    const int64_t now = secondsOf({2027, 1, 1, 23, 0, 0});
    CHECK(untilDate(0, now) == 0 && untilDate(now, now) == 0 && untilDate(now - 1, now) == 0);      // none, or too late for it
    CHECK(untilDate(now + 1, now) == 1 && untilDate(now + 2, now) == 1 && untilDate(now + 3, now) == 1 && untilDate(now + 600, now) == 598);
    CHECK(untilDate(secondsOf({2199, 1, 1, 0, 0, 0}), now) == uint32_t(INT32_MAX));

    // A night with the alarm at seven and a limit of two hours: never past the alarm, and the last sleep ends at it.
    const int64_t alarm = secondsOf({2027, 1, 2, 7, 0, 0});
    int64_t at = now;
    unsigned sleeps = 0;
    while (const uint32_t until = untilDate(alarm, at)) {
        const uint32_t most = atMost(sleepMost(7200, false, true, false), until);
        CHECK(most && most <= 7200 && at + most < alarm);
        at += most + (at + most + kBack >= alarm ? kBack : 100), ++sleeps;
    }
    CHECK(at == alarm && sleeps == 4);
    CHECK(atMost(sleepMost(0, false, true, false), untilDate(alarm, now)) == 8 * 3600 - 2);         // without a limit of its own only the alarm counts
    CHECK(atMost(sleepMost(0, false, true, false), untilDate(0, now)) == 0);
    std::puts("wake date: good");
}
