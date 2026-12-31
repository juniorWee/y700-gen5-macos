// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of ImportSteps.inc and ImportSteps.h: without the word no clock is read and nobody is told; with it each call and each part is told once, with its times in order.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#define __improbable(x) (x)
#define __probable(x) (x)
static uint64_t clockNow = 1000;
static unsigned reads;
static uint64_t mach_absolute_time() { return ++reads, clockNow += 10; }
#include "../ImportSteps.inc"
uint32_t baldur_import_steps_on;
static std::vector<ImportStep> told;
static uint64_t ran = 500;
uint64_t thread_get_runtime_self(void) { return ++reads, ran; }
void baldur_import_steps_told(ImportStep *step) { told.push_back(*step); }

static bool books;
static void call(bool turnsOn = false)
{
    BaldurSteps outer(StepImport);
    outer.at(0);
    if (turnsOn) baldur_import_steps_on = 1;
    BaldurSteps inner(StepPages);
    inner.at(0), inner.at(1), inner.how(1), inner.at(2), inner.at(3), inner.ask(), inner.ask(), inner.at(4), inner.at(5), inner.how(2), inner.tell(3 << 20, 7);
    ran += 42;
    uint64_t mine[4] = {};
    baldurStepsBooks(nullptr, 0);
    if (books) baldurStepsBooks(mine, 0), ran += 5, baldurStepsBooks(mine, 1);
    outer.leave(33, 5, mine);
    BaldurSteps other(0);                                       // a call that is neither
    other.at(0), other.leave(1, 2, mine);
}
int main()
{
    call();
    assert(told.empty() && !reads);
    call(true);                                                 // it goes on in the middle of a call: that one is not told, its parts are
    assert(told.size() == 1 && told[0].kind == StepPages);
    told.clear(), clockNow = 1000, books = true;
    const uint64_t before = ran;
    call();
    assert(told.size() == 2);
    const ImportStep &pages = told[0], &whole = told[1];
    assert(pages.kind == StepPages && pages.how == 3 && pages.pages == 768 && pages.runs == 7 && pages.asks == 2);
    for (unsigned i = 0; i < 6; ++i) assert(pages.t[i] == 1020 + 10 * i && pages.ran[i] == before);
    assert(whole.kind == StepImport && whole.t[0] == 1010 && whole.t[1] == 1100 && whole.t[2] == 33 && whole.t[3] == 1080 && whole.t[4] == 1090 && whole.ran[0] == before && whole.ran[3] == before + 42 && whole.ran[4] == before + 47 && whole.ran[1] == before + 47 && whole.status == 5 && !whole.pages);
    assert(import_step_ended(&pages) == 1070 && import_step_ended(&whole) == 1100);
    ImportStep copy = {};
    ImportStep from = pages;
    from.seq = 9, from.tid = 77;
    import_step_copy(&copy, &from);
    assert(!copy.seq && copy.tid == 77 && copy.t[4] == 1060 && copy.kind == StepPages && copy.runs == 7);
    uint32_t old = 0, seen = 0;
    for (uint64_t end = 50000; end > 0 && old < ImportStepsEnough; end -= 10) {
        const ImportStep at = {{end - 5, end}, {}, 0, 0, 0, 0, 0, 0, 0, StepMap, 0, {}};
        seen += import_step_within(&at, 30000, 31000, &old);
    }
    assert(seen == 101 && old == ImportStepsEnough);
    puts("import steps: all right");
}
