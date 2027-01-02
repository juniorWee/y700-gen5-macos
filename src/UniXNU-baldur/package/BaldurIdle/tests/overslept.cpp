// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../Overslept.h"
#include <cstdio>
#include <initializer_list>
using namespace baldur_idle;
static unsigned checks, bad;
#define CHECK(what) (++checks, (what) ? (void)0 : (void)(++bad, printf("line %d: %s\n", __LINE__, #what)))

struct Board {
    Nap naps[8] = {};
    unsigned calls[8] = {}, looks = 0;
    bool answers = true;
    Board() { for (Nap &n : naps) n.timer = kNoTimer; }
    Nap nap(unsigned n) { return naps[n]; }
    Lines line(unsigned) { return ++looks, Lines{true, true, false, true}; }
    void call(unsigned n) { ++calls[n]; if (answers) naps[n].since = 0; }
};

int main()
{
    CHECK(!overslept({0, 100}, 10000, 50));                     // awake
    CHECK(!overslept({100, kNoTimer}, ~0ull - 1, 50));          // it has no timer: it may sleep for ever
    CHECK(!overslept({100, 200}, 250, 50) && overslept({100, 200}, 251, 50));
    CHECK(!overslept({100, 200}, 150, 50));                     // not due yet
    CHECK(!overslept({300, 200}, 350, 50) && overslept({300, 200}, 351, 50));       // due before the nap began: it rings at once
    CHECK(callOf(0) == 1 && callOf(0x500) == (0x50000ull | 1) && callOf(0x10100) == (1ull << 32 | 0x10000 | 1));
    {
        Board board;
        Incident told[8] = {};
        for (unsigned n = 0; n < 8; ++n) board.naps[n] = {1000, 5000};
        board.naps[5].timer = 2000;
        CHECK(lookAfter(board, told, 0, 2050, 100) == 0 && !board.looks);
        CHECK(lookAfter(board, told, 0, 2200, 100) == 1 && board.calls[5] == 1 && told[5].calls == 1 && told[5].since == 1000 && told[5].line.active);
        CHECK(lookAfter(board, told, 0, 2400, 100) == 0 && told[5].calls == 1);             // it is back
        board.naps[5] = {3000, 3500};
        CHECK(lookAfter(board, told, 5, 9000, 100) == 7 && board.calls[5] == 1 && board.calls[0] == 1);     // not itself; all others, whose timers are over by now
        CHECK(told[5].since == 1000);
    }
    {   // one that does not answer is called with every look, and what its line said before the first call is kept
        Board board;
        Incident told[8] = {};
        board.answers = false;
        board.naps[5] = {1000, 2000};
        for (unsigned look = 1; look <= 4; ++look) CHECK(lookAfter(board, told, 1, 2000 + 1000 * look, 100) == 1 && told[5].calls == look);
        CHECK(board.looks == 1 && board.calls[5] == 4);
        board.naps[5] = {7000, 7100};                           // another nap is another incident
        CHECK(lookAfter(board, told, 1, 9000, 100) == 1 && told[5].calls == 1 && told[5].since == 7000 && board.looks == 2);
    }
    for (const uint32_t deaf : {0u, 1u << 5, 0xffu}) {         // a change of the firmware's rule: everyone out first
        struct Out : Board {
            uint32_t deaf = 0;
            uint64_t time = 5000;
            unsigned pauses = 0;
            uint64_t now() { return time; }
            void pause()
            {
                ++pauses, time += 1000;
                if (pauses == 1) naps[2].since = time - 990;            // had read the old rule, and went after it had changed
                if (pauses == 2) naps[3].since = time - 10;             // a new wait, under the new rule: that one may stay
            }
            void call(unsigned n) { ++calls[n]; if (!(deaf >> n & 1)) naps[n].since = 0; }
        } board;
        board.deaf = deaf;
        for (unsigned n = 0; n < 8; ++n) board.naps[n].since = n == 1 || n == 2 ? 0 : 1000 + n;
        CHECK(stillIn(board, 8, 50) == (deaf & ~(1u << 1 | 1u << 3)));
        CHECK(!board.calls[1] && board.calls[2] && board.calls[0] && board.calls[7]);
        CHECK(deaf ? board.pauses == 51 && board.calls[5] == 51 : board.pauses == 2);
    }
    printf("overslept: %u checks, %u bad\n", checks, bad);
    return bad != 0;
}
