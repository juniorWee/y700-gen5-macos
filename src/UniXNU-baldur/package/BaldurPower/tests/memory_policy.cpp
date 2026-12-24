// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined -I.. memory_policy.cpp -o /tmp/memory_policy && /tmp/memory_policy
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../MemoryPolicy.h"
using namespace baldur_memory;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static uint32_t settle(Look l) { Governor g; for (int i = 0; i < 20; ++i) g.next(l); return g.rung(); }
static void boostChecks()
{
    Look l{{800, 1000}, {100, 100}, 300, true, true, false, false, true};
    CHECK(settle(l) == kTop);                                   // a finger with the boost: the top rung
    l.touched = false, l.moving = true;
    CHECK(settle(l) == kTop);
    l.moving = false;
    CHECK(settle(l) < kTop);                                    // nothing moves: as before
    l.boost = false, l.touched = true;
    CHECK(settle(l) == 4);                                      // without the boost: as before
}

static void floorChecks()
{
    using namespace baldur_memory;
    Look l{{787, 614}, {0, 0}, 0, true, true, false, false};
    l.floors = 1;
    Governor g;
    CHECK(g.next(l) == 2);                                      // touched: rung 2 instead of 4
    l.touched = false, l.moving = true;
    Governor h;
    CHECK(h.next(l) == 1);                                      // moving: 1 instead of 3
    l.floors = 2;
    Governor k;
    CHECK(k.next(l) == 0);                                      // no floor
    l.busy[0] = 900;
    Governor m;
    CHECK(m.next(l) == 1);                                      // a busy small core at 787 MHz is still served
}

int main()
{
    floorChecks();
    boostChecks();
    for (uint32_t r = 1; r <= kTop; ++r) CHECK(kRungs[r].memory > kRungs[r - 1].memory && kRungs[r].cache >= kRungs[r - 1].cache);
    // the device tree's own pairs
    CHECK(rungAt(kBig, 614) == 1 && rungAt(kBig, 615) == 2 && rungAt(kBig, 4366) == kTop && rungAt(kSmall, 3628) == 6 && rungAt(kSmall, 340) == 1);

    const Look rest = {{700, 700}, {50, 50}, 100, true, false, false, false};
    CHECK(settle(rest) == 0);
    Look l = rest;
    l.moving = true; CHECK(settle(l) == 3);
    l.touched = true; CHECK(settle(l) == 4);
    l.lit = false; CHECK(settle(l) == 0);
    l = rest; l.mhz[1] = 4386, l.busy[1] = 1000;
    l.bandwidth = 50; CHECK(settle(l) == 4);                    // only computes
    l.bandwidth = 700; CHECK(settle(l) == kTop);                // waits for the memory
    l.bandwidth = kUnknown; CHECK(settle(l) == kTop);
    l.saving = true; CHECK(settle(l) == 5);
    l.saving = false, l.lit = false; CHECK(settle(l) == 4);
    l = rest; l.bandwidth = 9900; CHECK(settle(l) == 3);        // two fifths of 24.9 GB/s at 1555 MHz
    l.bandwidth = 10000; CHECK(settle(l) == 4);
    l.bandwidth = 33000; CHECK(settle(l) == kTop);
    l.bandwidth = 200000; CHECK(settle(l) == kTop);
    // more bandwidth never means less
    for (uint32_t b = 0, last = 0; b < 60000; b += 97) { l.bandwidth = b; const uint32_t r = settle(l); CHECK(r >= last); last = r; }
    // up at once, down after five calm looks and then only to the most that was wanted meanwhile
    Governor g;
    l = rest; l.mhz[1] = 4386, l.busy[1] = 1000, l.bandwidth = 5000;
    CHECK(g.next(l) == kTop);
    Look calm = rest; calm.moving = true;
    for (int i = 0; i < 4; ++i) CHECK(g.next(calm) == kTop);
    CHECK(g.next(rest) == 3);
    for (int i = 0; i < 4; ++i) CHECK(g.next(rest) == 3);
    CHECK(g.next(rest) == 0);

    // votes, by the formula of Linux's bcm-voter
    const Bus bus = {0x50000, 4000000, 4};
    CHECK(vote(bus, 0) == 1u << 30 && vote(bus, 5333000) == (3u << 29 | 5333) && vote(bus, 547000) == (3u << 29 | 547));
    CHECK((vote({1, 1000, 32}, 5333000) & 0x3fff) == 0x3fff);

    // the command database: found, not found, and nothing read outside whatever stands in it
    std::vector<uint8_t> db(4096);
    auto put16 = [&](size_t at, uint32_t v) { db[at] = uint8_t(v), db[at + 1] = uint8_t(v >> 8); };
    auto put32 = [&](size_t at, uint32_t v) { put16(at, v & 0xffff), put16(at + 2, v >> 16); };
    put32(4, 0x0c0330db);
    put16(8, 5), put16(10, 0), put16(12, 96), put16(14, 2);
    std::memcpy(&db[144], "SH5", 3), put32(144 + 16, 0x50040), put16(144 + 20, 8), put16(144 + 22, 8);
    std::memcpy(&db[168], "MC4", 3), put32(168 + 16, 0x50010), put16(168 + 20, 8), put16(168 + 22, 0);
    put32(240, 4000000), put16(244, 4), put32(248, 16000000), put16(252, 16);
    Bus found = {};
    CHECK(find(db.data(), db.size(), "MC4", &found) && found.address == 0x50010 && found.unit == 4000000 && found.width == 4);
    CHECK(find(db.data(), db.size(), "SH5", &found) && found.address == 0x50040 && found.width == 16);
    CHECK(!find(db.data(), db.size(), "MC", &found) && !find(db.data(), db.size(), "MC40", &found) && !find(db.data(), 143, "MC4", &found));
    std::srand(1);
    for (int n = 0; n < 200000; ++n) {
        std::vector<uint8_t> bad(db.begin(), db.begin() + 256);
        for (int i = 0; i < 6; ++i) bad[8 + size_t(std::rand()) % 200] = uint8_t(std::rand());
        (void)find(bad.data(), bad.size(), "MC4", &found);
    }
    std::puts("memory policy: all right");
}
