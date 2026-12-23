// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compares every pixel of the enlarged, turned picture with a plain floating point version, and times one frame on one thread.
//   xcrun clang++ -std=c++20 -O2 -Wall -Wextra package/BaldurGopDisplay/tests/panel_turn.cpp -o /tmp/panel_turn && /tmp/panel_turn
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../PanelTurn.h"
using namespace baldur_turn;

static double sample(const std::vector<uint32_t> &p, int w, int h, double x, double y, int channel)
{
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    auto at = [&](int cx, int cy) {
        cx = cx < 0 ? 0 : cx >= w ? w - 1 : cx, cy = cy < 0 ? 0 : cy >= h ? h - 1 : cy;
        return double(p[size_t(cy) * size_t(w) + size_t(cx)] >> (8 * channel) & 255);
    };
    auto cubic = [](double d) {     // Catmull-Rom
        d = std::fabs(d);
        return d < 1 ? (1.5 * d - 2.5) * d * d + 1 : d < 2 ? ((-0.5 * d + 2.5) * d - 4) * d + 2 : 0;
    };
    auto kept = [](double v) { return v < 0 ? 0 : v > 255 ? 255 : v; };
    double sum = 0;
    for (int i = -1; i <= 2; ++i) {
        double column = 0;
        for (int j = -1; j <= 2; ++j) column += at(x0 + i, y0 + j) * cubic(y - y0 - j);
        sum += kept(column) * cubic(x - x0 - i);
    }
    return kept(sum);
}

int main()
{
    const uint32_t w = 2280, h = 1428, pw = 1904, ph = 3040, stride = 7616;
    std::vector<uint32_t> picture(w * h), panel(size_t(stride) / 4 * ph);
    for (uint32_t i = 0; i < w * h; ++i) picture[i] = uint32_t(random()) ^ uint32_t(random()) << 16;
    for (uint32_t turn : {90u, 270u}) {
        for (uint32_t &p : panel) p = 0xdeadbeef;
        const Job job = {reinterpret_cast<uint8_t *>(picture.data()), w * 4, reinterpret_cast<uint8_t *>(panel.data()), stride, w, h, turn, true};
        if (!valid(job, w * h * 4, uint64_t(stride) * ph) || valid(job, w * h * 4 - 4, uint64_t(stride) * ph) || valid(job, w * h * 4, uint64_t(stride) * ph - 4)) return puts("bounds"), 1;
        for (uint32_t b = 0; b < bands(job); ++b) largeBand(job, b);
        double worst = 0;
        for (uint32_t y = 0; y < ph; ++y)
            for (uint32_t x = 0; x < pw; ++x) {
                const double u = turn == 90 ? ph - 1 - y : y, v = turn == 90 ? x : pw - 1 - x;
                for (int c = 0; c < 4; ++c) {
                    const double want = sample(picture, int(w), int(h), (u + 0.5) * 0.75 - 0.5, (v + 0.5) * 0.75 - 0.5, c);
                    worst = std::fmax(worst, std::fabs(want - (panel[size_t(y) * pw + x] >> (8 * c) & 255)));
                }
            }
        printf("turn %u: largest difference %.2f of 255\n", turn, worst);
        if (worst > 4) return 1;      // weights in 128ths, rounded twice
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) for (uint32_t b = 0; b < bands(job); ++b) largeBand(job, b);
        const auto large = std::chrono::steady_clock::now();
        std::vector<uint32_t> full(ph * pw);
        const Job plain = {reinterpret_cast<uint8_t *>(full.data()), ph * 4, reinterpret_cast<uint8_t *>(panel.data()), stride, ph, pw, turn, false};
        for (int i = 0; i < 20; ++i) for (uint32_t b = 0; b < bands(plain); ++b) band(plain, b);
        printf("  one frame, one thread, this Mac: enlarged %.2f ms, as before %.2f ms\n", std::chrono::duration<double, std::milli>(large - start).count() / 20,
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - large).count() / 20);
    }
    {   // turned over: the same picture turned the other way
        const uint32_t pw = 1904, ph = 3040;
        std::vector<uint32_t> picture(size_t(pw) * ph), store(size_t(pw) * ph * 3 + 16);
        for (size_t i = 0; i < picture.size(); ++i) picture[i] = uint32_t(i * 2654435761u);
        uint32_t *one = reinterpret_cast<uint32_t *>((uintptr_t(store.data()) + 63) & ~uintptr_t(63)), *two = one + size_t(pw) * ph, *three = two + size_t(pw) * ph;
        for (uint32_t turn : {90u, 270u}) {
            const Job job = {reinterpret_cast<uint8_t *>(picture.data()), ph * 4, reinterpret_cast<uint8_t *>(turn == 90 ? one : two), pw * 4, ph, pw, turn, false};
            for (uint32_t b = 0; b < bands(job); ++b) band(job, b);
        }
        over(reinterpret_cast<uint8_t *>(one), reinterpret_cast<uint8_t *>(three), uint64_t(pw) * ph * 4);
        if (memcmp(two, three, size_t(pw) * ph * 4)) return puts("over"), 1;
        auto spun = [&](float done) {
            const Spin s = spinAt(reinterpret_cast<uint8_t *>(one), reinterpret_cast<uint8_t *>(three), pw * 4, int32_t(pw), int32_t(ph), done);
            for (uint32_t b = 0; b < spinBands(s); ++b) spinBand(s, b);
        };
        spun(0);
        if (memcmp(one, three, size_t(pw) * ph * 4)) return puts("spin 0"), 1;
        spun(1);
        if (memcmp(two, three, size_t(pw) * ph * 4)) return puts("spin 1"), 1;
        double worst = 0;
        for (int i = 0; i <= 50; ++i) {
            const auto start = std::chrono::steady_clock::now();
            spun(float(i) / 50);
            worst = std::fmax(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        printf("  turning over: slowest picture %.1f ms with one thread on this Mac\n", worst);
    }
    puts("all passed");
}
