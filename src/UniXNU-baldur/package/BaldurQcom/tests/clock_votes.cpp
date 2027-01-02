// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of ClockVotes.h: several drivers at one word, on processors of their own. Without the lock, or with half of it, votes get lost here within a moment.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
#include "ClockVotes.h"

namespace {
volatile uint32_t gWord;
std::atomic<uint32_t> gLost, gReady;
constexpr unsigned kDrivers = 4, kRounds = 200000;

// Gives its vote, looks whether it is still there while the others vote, takes it back, looks whether that came to stay.
void driver(unsigned n)
{
    const uint32_t mine = 0x11u << n;
    ++gReady;
    while (gReady < kDrivers) {}
    for (unsigned round = 0; round < kRounds; ++round) {
        {
            const BaldurClockVotes turn;
            gWord = gWord | mine;
        }
        for (int look = 0; look < 4; ++look)
            if ((gWord & mine) != mine) ++gLost;
        {
            const BaldurClockVotes turn;
            gWord = gWord & ~mine;
        }
        for (int look = 0; look < 4; ++look)
            if (gWord & mine) ++gLost;
    }
}
}  // namespace

int main()
{
    gWord = 0xff000000u;                                                        // the boot program's
    std::vector<std::thread> all;
    for (unsigned n = 0; n < kDrivers; ++n) all.emplace_back(driver, n);
    for (std::thread &one : all) one.join();
    if (gLost || gWord != 0xff000000u || baldur_clock_votes_busy) {
        std::printf("%u votes lost, the word ends as %08x, busy %u\n", gLost.load(), gWord, baldur_clock_votes_busy);
        return 1;
    }
    std::puts("clock_votes: ok");
    return 0;
}
