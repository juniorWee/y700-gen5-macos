// SPDX-License-Identifier: BSD-2-Clause-Patent
// xcrun clang++ -std=c++20 -O1 -fsanitize=address,undefined -Wall -Wextra package/adreno840/tests/gpu_free.cpp -o /tmp/gpu_free && /tmp/gpu_free
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include "../GpuFree.h"
#define CHECK(x) do { if (!(x)) std::printf("FAILED line %d: %s\n", __LINE__, #x), std::exit(1); } while (0)
using namespace baldur_free;

int main()
{
    static Queue<int> q;
    int n = 0;
    CHECK(!q.take(n) && !q.put(1, kLeast - 1) && !q.put(1, kMost + 1) && !q.put(1, 0));
    CHECK(q.put(7, kMost) && !q.put(8, kLeast) && q.take(n) && n == 7 && !q.put(8, kLeast));     // it counts until its pages are really back
    q.done(kMost);
    CHECK(q.bytes == 0 && q.put(8, kLeast) && q.take(n) && n == 8);
    q.done(kLeast);
    for (uint32_t i = 0; i < kPlaces; ++i) CHECK(q.put(int(i), kLeast));
    CHECK(!q.put(0, kLeast));
    for (uint32_t i = 0; i < kPlaces; ++i) { CHECK(q.take(n) && n == int(i)); q.done(kLeast); }
    // Against a plain list, with the counters about to wrap.
    q.in = q.out = 0u - 1000u;
    std::mt19937 random(1);
    std::deque<std::pair<int, size_t>> list;
    size_t bytes = 0;
    for (int i = 0; i < 300000; ++i) {
        const size_t size = (random() % (48u << 20)) & ~4095u;
        if (random() & 1) {
            const bool fits = size >= kLeast && list.size() < kPlaces && bytes + size <= kMost;
            CHECK(q.put(i, size) == fits);
            if (fits) list.push_back({i, size}), bytes += size;
        } else {
            CHECK(q.take(n) == !list.empty());
            if (list.empty()) continue;
            CHECK(n == list.front().first);
            q.done(list.front().second), bytes -= list.front().second, list.pop_front();
        }
        CHECK(q.bytes == bytes && q.in - q.out == list.size());
    }
    std::puts("ok");
}
