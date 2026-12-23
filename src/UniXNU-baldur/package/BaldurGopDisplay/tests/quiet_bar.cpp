// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Wall -Wextra -fsanitize=address,undefined tests/quiet_bar.cpp && ./a.out
#include <assert.h>
#include <stdio.h>
#include <vector>
#include "../QuietBar.h"
using namespace baldur_quiet;

int main()
{
    constexpr uint32_t W = 1904, H = 3040;
    static_assert(progress(0, 6400) == 0 && progress(6400, 6400) == 920 && progress(60000, 6400) < 990, "never full");
    for (uint32_t ms = 1, last = 0; ms < 200000; ms += 7) {
        const uint32_t now = progress(ms, 6400);
        assert(now >= last && now < 1000);
        last = now;
    }
    std::vector<uint32_t> ways[2];
    for (uint32_t turn : {90u, 270u}) {
        std::vector<uint32_t> &p = ways[turn == 270];
        p.assign(W * H, 0);
        const Bar bar = {p.data(), W * 4, W, H, turn};
        assert(bar.fits());
        bar.draw(0, kLong, kEmpty);
        for (uint32_t at = 0; at < 300; at += 13) bar.draw(at, at + 13 < 300 ? at + 13 : 300, kFull);
        // Back to the landscape picture: the bar is centred, full on the left, empty on the right.
        uint32_t full = 0, empty = 0, first = ~0u, last = 0, high = ~0u, low = 0;
        for (uint32_t y = 0; y < W; ++y)
            for (uint32_t x = 0; x < H; ++x) {
                const uint32_t v = turn == 90 ? p[(H - 1 - x) * W + y] : p[x * W + (W - 1 - y)];
                if (!v) continue;
                assert(v == kFull || v == kEmpty);
                assert((v == kFull) == (x - (H - kLong) / 2 < 300));
                full += v == kFull, empty += v == kEmpty;
                if (x < first) first = x;
                if (x > last) last = x;
                if (y < high) high = y;
                if (y > low) low = y;
            }
        uint32_t cut = 0;
        for (uint32_t e : kEnds) cut += e;
        assert(full == 300 * kThick - cut && empty == 340 * kThick - cut);
        assert(first == H - 1 - last && last - first + 1 == kLong && high == W - 1 - low && low - high + 1 == kThick);
    }
    for (uint32_t i = 0; i < W * H; ++i) assert(ways[0][i] == ways[1][W * H - 1 - i]);     // one is the other turned over
    std::vector<uint32_t> small(100 * 100);
    assert(!(Bar{small.data(), 400, 100, 100, 90}.fits()) && !(Bar{ways[0].data(), W * 4, W, H, 0}.fits()));
    puts("quiet bar: ok");
}
