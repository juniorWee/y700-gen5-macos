// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelPace.h: the ring with a writer that is faster than the reader, and the one command.
//   xcrun clang++ -std=c++20 -O2 -Wall -Wextra package/BaldurGopDisplay/tests/panel_pace.cpp -o /tmp/pace && /tmp/pace
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include "../PanelPace.h"
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
int main()
{
    using namespace baldur_pace;
    static Ring r;
    Picture p;
    uint64_t lost = 0, seen = 0, gone = 0;
    CHECK(!r.next(p, lost) && !lost);
    r.add({7, 8, 1});
    CHECK(r.next(p, lost) && p.us == 7 && p.waited == 8 && p.apart == 1 && !lost && !r.next(p, lost));
    for (uint64_t i = 1; i <= 10000; ++i) r.add({i, uint32_t(i), 0});
    CHECK(r.next(p, lost) && lost == 10000 - (Ring::kSize - 64) && p.us == lost + 1);
    while (r.next(p, lost)) CHECK(!lost);
    CHECK(p.us == 10000);
    constexpr uint64_t kMany = 20000000;
    std::thread writer([] { for (uint64_t i = 1; i <= kMany; ++i) r.add({i, uint32_t(i * 3), uint32_t(i * 5)}); });
    uint64_t before = 0;
    while (before < kMany) {
        const bool more = r.next(p, lost);
        gone += lost;
        if (!more) continue;
        CHECK(p.us > before && p.us - before == lost + 1 && p.waited == uint32_t(p.us * 3) && p.apart == uint32_t(p.us * 5));
        before = p.us, ++seen;
    }
    writer.join();
    CHECK(seen + gone == kMany);
    uint32_t n[5];
    const auto is = [&](const char *t) { return command(t, uint32_t(strlen(t)), "tap", n, 3); };
    CHECK(command("drag 1 2 3 4 5000\n", 18, "drag", n, 5) && n[0] == 1 && n[3] == 4 && n[4] == 5000 && !command("drag 1 2 3 4", 12, "drag", n, 5) && !command("tap 1 2 3", 9, "drag", n, 5));
    CHECK(is("tap 12 34 60\n") && n[0] == 12 && n[1] == 34 && n[2] == 60 && is("tap 0 0 1"));
    for (const char *bad : {"", "tap", "tap 1 2", "tap 1 2 ", "tap 1 2 3 4", "tap 1  2 3", "tap -1 2 3", "Tap 1 2 3", "tap 1 2 3\n\n", "tap 1 2 1234567890"}) CHECK(!is(bad));
    printf("ok: %llu read, %llu overwritten\n", (unsigned long long)seen, (unsigned long long)gone);
}
