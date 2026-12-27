// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: scripts/run-host-tests.sh more_pages. The page test's bookkeeping against memory with faults of the kinds a wrong range would show.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <vector>
#include "../MorePages.h"
using namespace baldur_more;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

constexpr uint64_t kBase = 0x8b0000000;
constexpr uint32_t kPages = 5000;               // more than 16 MiB, for before()

// DRAM and a cache over it: a write stays in the cache until out(), a read takes the cache's word first.
struct Model {
    std::vector<uint64_t> dram = std::vector<uint64_t>(size_t(kPages) * kWords);
    std::map<uint64_t, uint64_t> cache;
    std::function<uint64_t(uint64_t)> place = [](uint64_t pa) { return pa; };           // where an address really lies
    std::set<uint64_t> refused, slow;           // pages
    uint64_t deaf = 0, eats = 0;                // a word that keeps 0; a page whose atomic instruction gives something else
    uint32_t swaps = 0, befores = 0, outs = 0;

    size_t at(uint64_t pa)
    {
        const uint64_t p = place(pa);
        CHECK(p >= kBase && p < kBase + uint64_t(kPages) * kPageBytes && !(p & 7));
        return (p - kBase) / 8;
    }
    bool store(uint64_t pa, uint64_t v)
    {
        CHECK(!(pa & 4095));
        if (refused.count(pa)) return false;
        write(pa, v);
        return true;
    }
    void write(uint64_t pa, uint64_t v) { CHECK(!refused.count(pa & ~4095ull)); cache[pa] = v; }
    uint64_t read(uint64_t pa)
    {
        const auto it = cache.find(pa);
        return it != cache.end() ? it->second : pa == deaf ? 0 : dram[at(pa)];
    }
    void out(uint64_t pa)
    {
        ++outs;
        for (auto it = cache.lower_bound(pa & ~4095ull); it != cache.end() && it->first < (pa & ~4095ull) + 4096; it = cache.erase(it)) dram[at(it->first)] = it->second;
    }
    bool quick(uint64_t pa) { return !slow.count(pa); }
    uint64_t swap(uint64_t pa, uint64_t v)
    {
        CHECK(slow.empty());                    // the instruction that would end macOS
        ++swaps;
        const uint64_t was = pa == eats ? 1 : read(pa);
        write(pa, v);
        return was;
    }
    void before(uint64_t pa) { CHECK((pa - kBase) % (16 << 20) == 0); ++befores; }
};

struct Round {
    Model m;
    std::vector<uint8_t> bad = std::vector<uint8_t>(PageTest<Model>::bytesFor(kPages));
    PageTest<Model> test{m, kBase, kPages, bad.data()};
    Reading first, second, third;
    // as the driver does it; `between` is what happens to the memory before the second reading
    void run(const std::function<void(Model &)> &between = {}, const std::function<void(Model &)> &later = {})
    {
        if (test.write()) {
            const bool sees = test.seesChange();
            first = test.read();
            if (!first.differ && sees) (void)test.isMemory();
        }
        if (between) between(m);
        second = test.read();
        if (later) later(m);
        third = test.read();
    }
};

int main()
{
    // the pattern: one address per value, also far apart and in the other run
    for (uint64_t pa : {0x880000000ull, 0x8af6fcff8ull, 0x8b0000000ull, 0x8b84ffff8ull, 0xbffffffff8ull, 0x80000008ull}) {
        CHECK(addressOf(patternAt(pa)) == pa);
        for (int bit = 3; bit < 40; ++bit) CHECK(patternAt(pa) != patternAt(pa ^ 1ull << bit));
    }
    CHECK(PageTest<Model>::bytesFor(1) == 1 && PageTest<Model>::bytesFor(8) == 1 && PageTest<Model>::bytesFor(9) == 2 && PageTest<Model>::bytesFor(34048) == 4256);

    {   // good memory
        Round r;
        CHECK(r.test.verdict(0).kind == Verdict::unfinished);
        r.run();
        CHECK(r.first.looked == kPages && r.third.looked == kPages && !r.first.differ && !r.second.differ && !r.third.differ);
        CHECK(r.m.swaps == kPages && r.m.befores == 2 && r.test.readings() == 3);
        CHECK(r.test.verdict(3).kind == Verdict::good && r.test.verdict(3).pages == kPages);
        CHECK(r.test.verdict(4).kind == Verdict::unfinished && r.test.verdict(0).kind == Verdict::unfinished);
        for (size_t i = 0; i < r.m.dram.size(); i += 511) CHECK(r.m.dram[i] == patternAt(kBase + 8 * i));
    }
    {   // steps left out are never good
        Round r;
        CHECK(r.test.write());
        CHECK(!r.test.read().differ && r.test.verdict(1).kind == Verdict::blind);
        CHECK(r.test.seesChange() && r.test.verdict(1).kind == Verdict::notMemory);
        CHECK(r.test.isMemory() && r.test.verdict(1).kind == Verdict::good && r.test.verdict(2).kind == Verdict::unfinished);
        Round nothing;
        CHECK(!nothing.test.seesChange() && !nothing.test.isMemory() && !nothing.test.read().looked && nothing.test.verdict(1).kind == Verdict::unfinished);
    }
    {   // somebody else writes 12 pages later, two of them once more
        Round r;
        const auto spoil = [](std::initializer_list<uint32_t> pages) { return [=](Model &m) { for (uint32_t p : pages) m.dram[size_t(p) * kWords + 7] = 0xabcd, m.dram[size_t(p) * kWords + 9]++; }; };
        r.run(spoil({0, 1, 2, 3, 4, 5, 6, 7, 8, 4999}), spoil({3, 4, 100, 101}));
        CHECK(!r.first.differ && r.second.differ == 10 && r.third.differ == 12);
        CHECK(r.second.wrong[0].at == kBase + 56 && r.second.wrong[0].got == 0xabcd && r.second.wrong[0].words == 2 && r.second.wrong[7].at == kBase + 7 * 4096 + 56);
        CHECK(r.test.verdict(3).kind == Verdict::differs && r.test.verdict(3).pages == 12);
    }
    {   // a page that comes back right at the last reading still counts
        Round r;
        uint64_t was = 0;
        r.run([&](Model &m) { was = m.dram[600]; m.dram[600] = 5; }, [&](Model &m) { m.dram[600] = was; });
        CHECK(r.second.differ == 1 && r.third.differ == 0 && r.test.verdict(3).kind == Verdict::differs && r.test.verdict(3).pages == 1);
    }
    {   // two addresses, one memory: the later write wins, and the wrong value tells whose it is
        Round r;
        r.m.place = [](uint64_t pa) { return pa >= kBase + 0x800000 && pa < kBase + 0x802000 ? pa - 0x800000 : pa; };
        r.run();
        CHECK(r.first.differ == 2 && r.first.wrong[0].at == kBase && addressOf(r.first.wrong[0].got) == kBase + 0x800000 && r.first.wrong[0].words == kWords);
        CHECK(!r.m.swaps && r.test.verdict(3).kind == Verdict::differs);
    }
    {   // a word that keeps nothing
        Round r;
        r.m.deaf = kBase + 4096 * 77 + 8;
        r.run();
        CHECK(r.first.differ == 1 && r.first.wrong[0].at == r.m.deaf && r.first.wrong[0].got == 0 && r.test.verdict(3).pages == 1);
    }
    {   // ... in the page of the change
        Round r;
        r.m.deaf = kBase + 4096ull * (kPages - 1) + 4088;
        r.run();
        CHECK(!r.m.swaps && r.test.verdict(3).kind == Verdict::differs);
    }
    {   // a refused store: nothing behind it is written, nothing is read
        Round r;
        r.m.refused = {kBase + 4096 * 4000};
        r.run();
        CHECK(!r.first.looked && !r.second.looked && !r.m.swaps && r.test.verdict(3).kind == Verdict::refused && r.test.verdict(3).pages == 1000);
    }
    {   // uncached pages: no atomic instruction anywhere (Model::swap checks that)
        Round r;
        r.m.slow = {kBase + 4096 * 10, kBase + 4096 * 4999};
        r.run();
        CHECK(!r.second.differ && !r.m.swaps && r.test.verdict(3).kind == Verdict::notMemory && r.test.verdict(3).pages == 2);
    }
    {   // an atomic instruction that does not do its work
        Round r;
        r.m.eats = kBase + 4096 * 20;
        r.run();
        CHECK(r.m.swaps == 21 && r.test.verdict(3).kind == Verdict::notMemory && r.test.verdict(3).pages == kPages - 20);
    }

    CHECK(lastReadingAt(900, 100, 80) == 770 && lastReadingAt(900, 600, 80) == 270 && lastReadingAt(0, 0, 80) == 770);
    CHECK(lastReadingAt(300, 250, 80) == 80 && lastReadingAt(100, 200, 80) == 80 && lastReadingAt(900, 890, 80) == 80);
    std::printf("all passed\n");
}
