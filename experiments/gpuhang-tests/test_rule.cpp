// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurGpuHang.h alone: one look every 500 ms, with every kind of job and hang.
#include "BaldurGpuHang.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do {if (!(x)) {std::fprintf(stderr, "test_rule line %d: %s\n", __LINE__, #x); std::exit(1);}} while (0)
static const uint32_t kWorking = BGH_STATUS_WORKING | 1u << 23 | 1u << 2, kCpOnly = 1u << 23 | 1u << 2;
struct Gpu {
    bgh_state s{};
    uint64_t now = 5000000;
    uint32_t cp[BGH_CP_WORDS]{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    bgh_verdict look(uint32_t fence, uint32_t status, bool move = false, uint64_t step = 500000) {
        now += step;
        if (move) ++cp[4];
        return bgh_look(&s, now, fence, cp, status);
    }
};
int main() {
    {   // A dispatch of 8 s: the command processor stands still, the status says work.
        Gpu g;
        for (int i = 0; i < 17; ++i) CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.s.old_rule && g.s.working == 17 && g.s.looks == 17);
        CHECK(g.look(8, kWorking) == BGH_GO_ON && !g.s.old_rule && g.s.looks == 1);    // it finished; the next job starts anew
    }
    {   // Work that never ends: 30 s after the first look, not before.
        Gpu g;
        int looks = 0;
        bgh_verdict v;
        while ((v = g.look(7, kWorking)) == BGH_GO_ON) ++looks;
        CHECK(v == BGH_HUNG_WORKING && looks == 60 && g.s.now_us - g.s.armed_us == 30000000);
    }
    {   // The cap from the word (baldur-gpuhang-long=10): 10 s, and a 12 s job of a heat-capped GPU is the end; with the default it lives.
        Gpu g;
        g.s.working_us = 10000000;
        int looks = 0;
        bgh_verdict v;
        while ((v = g.look(7, kWorking)) == BGH_GO_ON) ++looks;
        CHECK(v == BGH_HUNG_WORKING && looks == 20 && g.s.now_us - g.s.armed_us == 10000000);
        CHECK(g.s.working_us == 10000000);                                              // no look changes it
        Gpu h;
        for (int i = 0; i < 24; ++i) CHECK(h.look(7, kWorking) == BGH_GO_ON);
        CHECK(h.look(8, kWorking) == BGH_GO_ON && h.s.looks == 1);
    }
    {   // With the default cap the job lives at 29.5 s and hangs at 30 s.
        Gpu g;
        for (int i = 0; i < 59; ++i) CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kWorking) == BGH_HUNG_WORKING);
    }
    {   // With baldur-gpuhang-long=10 the job lives at 9.5 s and hangs at 10 s.
        Gpu g;
        g.s.working_us = 10000000;
        for (int i = 0; i < 19; ++i) CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kWorking) == BGH_HUNG_WORKING);
    }
    {   // After a recovery the next job still gets the 10 s from the word.
        Gpu g;
        g.s.working_us = 10000000;
        for (int i = 0; i < 20; ++i) CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kWorking) == BGH_HUNG_WORKING);
        bgh_rest(&g.s);
        CHECK(g.s.working_us == 10000000);
        for (int i = 0; i < 20; ++i) CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kWorking) == BGH_HUNG_WORKING);
        CHECK(g.s.working_us == 10000000);
    }
    {   // The deliberate hang (baldur-gpuhang): the command processor waits, nothing behind it works. The second look decides.
        Gpu g;
        CHECK(g.look(7, kCpOnly) == BGH_GO_ON);
        CHECK(g.look(7, kCpOnly) == BGH_HUNG_IDLE);
    }
    {   // A look held up by the lock (the period shorter than 500 ms) still counts, one after the other in a burst does not.
        Gpu g;
        CHECK(g.look(7, kCpOnly) == BGH_GO_ON && g.look(7, kCpOnly, false, 420000) == BGH_HUNG_IDLE);
        Gpu h;
        CHECK(h.look(7, kCpOnly) == BGH_GO_ON && h.look(7, kCpOnly, false, 1000) == BGH_GO_ON && h.look(7, kCpOnly) == BGH_HUNG_IDLE);
    }
    {   // One look that catches the GPU between two pieces of work decides nothing.
        Gpu g;
        for (int i = 0; i < 6; ++i) {
            CHECK(g.look(7, kWorking) == BGH_GO_ON);
            CHECK(g.look(7, kCpOnly) == BGH_GO_ON);
        }
    }
    {   // It works for 3 s and then stops: two looks without work.
        Gpu g;
        for (int i = 0; i < 6; ++i) CHECK(g.look(7, kWorking) == BGH_GO_ON);
        CHECK(g.look(7, kCpOnly) == BGH_GO_ON);
        CHECK(g.look(7, kCpOnly) == BGH_HUNG_IDLE);
    }
    {   // Many passes: the command processor moves at every look. Three such looks count; from the last one on the job has 30 s.
        Gpu g;
        int looks = 0;
        bgh_verdict v;
        while ((v = g.look(7, kWorking, true)) == BGH_GO_ON) ++looks;
        CHECK(v == BGH_HUNG_WORKING && looks == 63);
    }
    {   // It moves but nothing works: as msm, three more looks and then the end.
        Gpu g;
        int looks = 0;
        while (g.look(7, kCpOnly, true) == BGH_GO_ON) ++looks;
        CHECK(looks == 4);
    }
    {   // A long rest between two jobs is no hang of the second one.
        Gpu g;
        CHECK(g.look(7, kWorking) == BGH_GO_ON);
        bgh_rest(&g.s);
        CHECK(g.look(7, kWorking, false, 3600000000ull) == BGH_GO_ON && g.s.looks == 1);
        CHECK(g.look(7, kWorking) == BGH_GO_ON);
    }
    {   // Without a clock every look is one period.
        bgh_state s{};
        uint32_t cp[BGH_CP_WORDS]{};
        int looks = 0;
        while (bgh_look(&s, 0, 7, cp, kWorking) == BGH_GO_ON) ++looks;
        CHECK(looks == 60);
    }
    std::puts("PASS test_rule: 8 s of work live, 30 s are the end (10 with the word), a waiting command processor is caught at the second look");
    return 0;
}
