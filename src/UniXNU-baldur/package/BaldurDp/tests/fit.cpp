// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurDpFit.h against slow arithmetic with fractions, at the edges of its memory, and how long a picture takes. Built by run.sh.
#include "../BaldurDpFit.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("fit, line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static double mixed(const std::vector<uint8_t> &p, uint32_t w, uint32_t h, double x, double y, unsigned c)
{
    x = fmin(fmax(x, 0), w - 1), y = fmin(fmax(y, 0), h - 1);
    const uint32_t x0 = uint32_t(x), y0 = uint32_t(y), x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
    const double fx = x - x0, fy = y - y0;
    auto at = [&](uint32_t i, uint32_t j) {return double(p[(uint64_t(j) * w + i) * 4 + c]);};
    return (at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy;
}

int main(int argc, char **argv)
{
    static FitTables t;
    const uint32_t sizes[][4] = {{5120, 2880, 3840, 2160}, {4608, 2592, 3840, 2160}, {4096, 2304, 3840, 2160}, {3200, 1800, 3840, 2160}, {640, 480, 1277, 719}, {1277, 719, 640, 480}, {2, 1, 7, 3}, {7, 5, 1, 1}, {33, 17, 33, 17}, {8192, 2, 8191, 2}};
    for (auto &s : sizes) {
        std::vector<uint8_t> from(uint64_t(s[0]) * s[1] * 4), to(uint64_t(s[2]) * s[3] * 4);
        uint32_t seed = 7;
        for (uint8_t &b : from) seed = seed * 1103515245 + 12345, b = uint8_t(seed >> 16);
        CHECK(fitPicture(t, to.data(), s[2] * 4, s[2], s[3], from.data(), s[0] * 4, s[0], s[1], nullptr));
        double worst = 0;
        const uint32_t stepX = s[2] > 500 ? 13 : 1, stepY = s[3] > 500 ? 11 : 1;
        for (uint32_t y = 0; y < s[3]; y += stepY)
            for (uint32_t x = 0; x < s[2]; x += (x + stepX >= s[2] && x + 1 < s[2]) ? s[2] - 1 - x : stepX)
                for (unsigned c = 0; c < 4; ++c)
                    worst = fmax(worst, fabs(mixed(from, s[0], s[1], (x + 0.5) * s[0] / s[2] - 0.5, (y + 0.5) * s[1] / s[3] - 0.5, c) - to[(uint64_t(y) * s[2] + x) * 4 + c]));
        CHECK(worst < 5);                                           // 128ths of a pixel on noise, and three roundings
        if (s[0] == s[2] && s[1] == s[3]) CHECK(from == to);
        std::vector<uint8_t> flat(from.size(), 0xff);
        CHECK(fitPicture(t, to.data(), s[2] * 4, s[2], s[3], flat.data(), s[0] * 4, s[0], s[1], nullptr));
        for (uint8_t b : to) CHECK(b == 0xff);
    }
    CHECK(!fitPicture(t, nullptr, 0, 9000, 1, nullptr, 0, 100, 1, nullptr) && !fitPicture(t, nullptr, 0, 10, 1, nullptr, 0, 1, 1, nullptr));
    if (argc > 1 && !strcmp(argv[1], "-t")) {
        std::vector<uint8_t> from(5120ull * 2880 * 4, 0x55), to(3840ull * 2160 * 4);
        const uint64_t began = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        for (unsigned i = 0; i < 40; ++i) fitPicture(t, to.data(), 3840 * 4, 3840, 2160, from.data(), 5120 * 4, 5120, 2880, nullptr);
        printf("5120x2880 to 3840x2160: %.2f ms\n", (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - began) / 40e6);
    }
    printf("fit: all sizes right\n");
}
