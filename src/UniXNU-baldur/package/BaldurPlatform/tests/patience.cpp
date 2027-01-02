// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of Patience.h.
#include <cstdio>
#include <cstdlib>
#include "Patience.h"

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::printf("line %d: %s\n", __LINE__, #__VA_ARGS__); std::exit(1); } } while (0)
using baldur::Patience;

int main()
{
    {   // the power chip of the keys: silent for ten minutes, looked at every 50 ms: asked seldom, never given up
        Patience p(100, 1000, 1000);
        unsigned asked = 0, silent = 0, back = 0;
        uint64_t heardAt = 0;
        for (uint64_t now = 0; now < 1200000; now += 50) {
            if (!p.ask(now)) continue;
            const bool answers = now < 1000 || now >= 601000;
            if (!answers) ++asked;
            if (answers && now >= 601000 && !heardAt) heardAt = now;
            const auto news = p.heard(answers, now);
            silent += news == Patience::News::Silent, back += news == Patience::News::Back;
        }
        CHECK(asked >= 600 && asked <= 720 && silent == 1 && back == 1 && heardAt && heardAt <= 602000);
        for (unsigned n = 0; n < 1000; ++n) CHECK(p.ask(n) && p.heard(n % 100 == 99, n) == Patience::News::None);    // 99 in a row are nothing special
    }
    {   // the pauses double up to the limit, and begin anew after a good one
        Patience p(3, 60000, 900000);
        uint64_t now = 5;
        for (unsigned round = 0; round < 2; ++round) {
            CHECK(p.heard(false, now) == Patience::News::None && p.ask(now) && p.failing());
            CHECK(p.heard(false, now) == Patience::News::None && p.ask(now) && !p.left(now));
            CHECK(p.heard(false, now) == Patience::News::Silent && !p.ask(now));
            const uint32_t pauses[] = {60000, 120000, 240000, 480000, 900000, 900000, 900000};
            for (const uint32_t pause : pauses) {
                CHECK(p.left(now) == pause && !p.ask(now + pause - 1) && p.left(now + pause - 1) == 1 && p.ask(now + pause));
                now += pause;
                CHECK(p.heard(false, now) == Patience::News::None);
            }
            now += 900000;
            CHECK(p.heard(true, now) == Patience::News::Back && !p.failing() && p.ask(now) && p.heard(true, now) == Patience::News::None);
        }
    }
    std::puts("patience: ok");
}
