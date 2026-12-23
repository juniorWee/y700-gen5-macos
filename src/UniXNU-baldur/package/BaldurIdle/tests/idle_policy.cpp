// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. idle_policy.cpp -o /tmp/idle_policy && /tmp/idle_policy
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "IdlePolicy.h"
using namespace baldur_idle;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// One core living through idles of the given lengths (us). An idle ends at its length; the timer is known only to be at `timer`.
struct Life {
    Learned learned;
    uint64_t wfi = 0, ret = 0, wrong = 0, entries = 0;
    void idle(uint64_t length, uint64_t timer, uint32_t level, bool lit = true, uint64_t limit = 500)
    {
        const Wait w = choose({level, timer, limit, lit}, kSmallUs, learned);
        uint64_t deep = 0;
        if (w == Wait::Ret) deep = length, wfi += 0;
        else if (w == Wait::WfiThenRet && length > kSmallUs.residency) deep = length - kSmallUs.residency;
        wfi += length - deep, ret += deep;
        if (deep) ++entries, wrong += deep < kSmallUs.residency;
        if (timer >= kSmallUs.residency) learned.add(length >= kSmallUs.residency);
    }
};

int main()
{
    // level 0 and 1 never leave WFI
    for (uint32_t level : {0u, 1u}) CHECK(choose({level, kNever, kNever, false}, kSmallUs, {}) == Wait::Wfi);
    // a fresh core trusts its timer
    CHECK(choose({2, 560, 500, true}, kSmallUs, {}) == Wait::Ret);
    CHECK(choose({2, 559, 500, true}, kSmallUs, {}) == Wait::Wfi);
    CHECK(choose({2, 600, 500, true}, kLargeUs, {}) == Wait::Wfi);
    CHECK(choose({2, kNever, 500, true}, kLargeUs, {}) == Wait::Ret);
    // the latency limit
    CHECK(choose({3, kNever, 221, true}, kSmallUs, {}) == Wait::Wfi && choose({3, kNever, 222, true}, kSmallUs, {}) == Wait::Ret);
    CHECK(allowed(true, 10, 1000, 500, 100) == 100 && allowed(true, 1000, 1000, 500, 100) == 500 && allowed(false, 0, 1000, 500, 100) == kNever);
    CHECK(allowed(true, 10, 0, 500, 100) == 500 && allowed(true, 10, 1000, 50, 100) == 50);

    // a desktop at rest: 4 ms idles, now and then a short one
    Life rest;
    for (int n = 0; n < 1000; ++n) rest.idle(n % 10 ? 4000 : 100, 5000, 2);
    CHECK(rest.ret > rest.wfi * 50 && rest.wrong <= 100);
    // busy: interrupts every 200 us although the timer is far away. After the first few it stays out of the state
    Life busy;
    for (int n = 0; n < 1000; ++n) busy.idle(200, 10000, 2);
    CHECK(busy.entries <= 3);
    // the same, then quiet: level 2 needs a few long ones to believe it, level 3 loses no more than the first 560 us of each
    Life two = busy, three = busy;
    two.wfi = two.ret = three.wfi = three.ret = 0;
    for (int n = 0; n < 20; ++n) two.idle(20000, 50000, 2), three.idle(20000, 50000, 3);
    CHECK(two.ret >= 10 * 20000 && two.wfi >= 20000 && three.wfi <= 6 * 560);
    // a dark panel needs only half of them long
    Learned half;
    for (int n = 0; n < 100; ++n) half.add(n & 1);
    CHECK(choose({2, kNever, 500, true}, kSmallUs, half) == Wait::Wfi && choose({2, kNever, kNever, false}, kSmallUs, half) == Wait::Ret);
    // the counters stay bounded
    Learned full;
    for (int n = 0; n < 100000; ++n) full.add(true);
    CHECK(full.longs <= 1032 && full.shorts == 0);
    for (int n = 0; n < 100; ++n) full.add(false);
    CHECK(full.longs <= 7 && full.shorts > 1000 && !full.likely(false));

    // the cluster state
    CHECK(!wholeCluster(0x1f, 0x3f, kNever, 0, kClusterUs) && wholeCluster(0xff, 0x3f, kNever, 5, kClusterUs));
    CHECK(wholeCluster(0xc0, 0xc0, 10144, 1000, kClusterUs) && !wholeCluster(0xc0, 0xc0, 10143, 1000, kClusterUs));
    CHECK(!wholeCluster(0xc0, 0xc0, 999, 1000, kClusterUs) && !wholeCluster(0xc0, 0xc0, 1000, 1000, kClusterUs));

    // the power key in a system sleep: down since before, released, pressed, released
    SleepKey key;
    key.begin();
    for (int n = 0; n < 50; ++n) CHECK(!key.look(true, 10));
    CHECK(!key.look(false, 10) && !key.look(false, 10) && !key.look(true, 10) && !key.look(true, 10) && key.look(false, 10));
    key.begin();                                 // held: patience
    CHECK(!key.look(false, 3) && !key.look(true, 3) && !key.look(true, 3) && key.look(true, 3));
    // twenty looks a second: a tap of 60 ms is seen, and three seconds of holding wake without letting go
    key.begin();
    CHECK(!key.look(false, 60) && !key.look(true, 60) && key.look(false, 60));

    // when it wakes by itself: as asked; a key that cannot be read, or not any more, never leaves it asleep
    CHECK(sleepLimit(120, true, 0, 200) == 120 && sleepLimit(0, true, 200, 200) == 0 && sleepLimit(0, true, 201, 200) == 1);
    CHECK(sleepLimit(0, false, 0, 200) == 60 && sleepLimit(30, false, 0, 200) == 30 && sleepLimit(600, false, 0, 200) == 60);

    // the interrupt distributor: never the cores' own word, never the kernel's calls (1004 and up)
    CHECK(lineWords(0x037a041f) == 32 && lineWords(0x1e) == 31 && lineWords(0) == 0 && lineWords(0xffffffff) == 0);
    CHECK(!deviceLines(0, ~0u) && deviceLines(1, 0x80000001) == 0x80000001 && deviceLines(31, ~0u) == 0xfff && !deviceLines(32, ~0u));
    std::puts("idle policy: all right");
}
