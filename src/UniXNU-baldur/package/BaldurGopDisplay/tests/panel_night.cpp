// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. panel_night.cpp -o /tmp/panel_night && /tmp/panel_night
#include "PanelNight.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
using namespace baldur_panel;

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

typedef uint64_t Words[3][3];
static void words(const double (&m)[3][3], Words &w)
{
    for (int i = 0; i < 9; ++i) w[i / 3][i % 3] = uint64_t(int64_t(std::llround(m[i / 3][i % 3] * 4294967296.0)));
}
static double number(uint32_t word) { return (word & 0x20000 ? int(word) - 0x40000 : int(word)) / 32768.0; }
// What the panel shows in linear light for a linear input, through the words.
static void shown(const Colours &p, uint32_t gains, const double (&in)[3], double (&out)[3])
{
    for (int o = 0; o < 3; ++o) {
        double coded = 0;
        for (int i = 0; i < 3; ++i) coded += number(nightWord(p, gains, unsigned(o), unsigned(i))) * std::pow(in[i], 1 / 2.2);
        out[o] = std::pow(std::fmin(1, std::fmax(0, coded)), 2.2);
    }
}

int main()
{
    // Nothing to do: exactly the words that are there without Night Shift.
    Words w;
    Colours c, p;
    words({{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, w);
    CHECK(take(w, c) && c == kPlain && forCodedValues(c) == kPlain);
    for (uint32_t gains = 0; gains <= 0xffffff; gains += 0x10101)
        for (unsigned o = 0; o < 3; ++o)
            for (unsigned i = 0; i < 3; ++i) CHECK(nightWord(kPlain, gains, o, i) == pccWord(gains, o, i));
    for (unsigned o = 0; o < 3; ++o) CHECK(nightWord(kPlain, kD65, o, o) == pccWord(kD65, o, o));

    // The root: against floating point over the whole range.
    for (double s = 1 / 256.0; s < 4; s *= 1.01) {
        const int64_t f = coded(int64_t(s * double(kUnit)));
        CHECK(std::fabs(double(f) / double(kUnit) / std::pow(s, -6 / 11.0) - 1) < 2e-5);
    }

    // Matrices macOS 27.3 was seen to send (lenzhang's document, thousandths): every grey is as warm as asked, within half a percent.
    const double seen[2][3][3] = {{{.911, .076, .013}, {-.004, .848, .002}, {-.007, -.026, .716}}, {{1, 0, 0}, {.0, .37, 0}, {0, 0, .059}}};
    for (const auto &m : seen) {
        words(m, w);
        CHECK(take(w, c));
        p = forCodedValues(c);
        for (double grey : {0.02, 0.2, 0.7, 1.0}) {
            const double in[3] = {grey, grey, grey};
            double out[3];
            shown(p, kAsMade, in, out);
            for (int o = 0; o < 3; ++o) CHECK(std::fabs(out[o] - (m[o][0] + m[o][1] + m[o][2]) * grey) < 0.005 * grey);
        }
        // Pure colours are only nearly right: up to a tenth off (red, where a row takes from the other two).
        for (int k = 0; k < 3; ++k) {
            double in[3] = {}, out[3];
            in[k] = 1;
            shown(p, kAsMade, in, out);
            CHECK(std::fabs(out[k] - m[k][k]) < 0.1);
        }
        // With the white point's gains behind it.
        const double white[3] = {1, 1, 1};
        double plain[3], both[3];
        shown(p, kAsMade, white, plain);
        shown(p, kD65, white, both);
        for (int o = 0; o < 3; ++o) CHECK(std::fabs(both[o] - plain[o] * std::pow((kD65 >> (16 - 8 * o) & 0xff) / 255.0, 2.2)) < 0.002);
    }

    // Negative numbers are two's complement in 18 bits, and nothing leaves them.
    words({{1.2, -.2, 0}, {0, 1, 0}, {0, 0, 1}}, w);
    CHECK(take(w, c));
    CHECK(nightWord(forCodedValues(c), kAsMade, 0, 1) == (uint32_t(-6554) & 0x3ffff));
    Colours big = kPlain;
    big.m[0][0] = 9 * kUnit, big.m[0][1] = -9 * kUnit;
    CHECK(nightWord(big, kAsMade, 0, 0) == 0x1ffff && nightWord(big, kAsMade, 0, 1) == 0x20000);

    // What is not followed: a blanked screen, an inverted one, numbers out of all proportion.
    words({{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}, w);
    CHECK(!take(w, c));
    words({{-1, 0, 0}, {0, -1, 0}, {0, 0, -1}}, w);
    CHECK(!take(w, c));
    words({{4, 0, 0}, {0, 1, 0}, {0, 0, 1}}, w);
    CHECK(!take(w, c));
    words({{3, 3, 0}, {0, 1, 0}, {0, 0, 1}}, w);
    CHECK(!take(w, c));
    for (auto &row : w) for (auto &v : row) v = 0x8000000000000000ull;
    CHECK(!take(w, c));

    // Relative to a warm "off": off becomes nothing, warm the rest.
    Colours base, warm, rest;
    words(seen[0], w);
    CHECK(take(w, base) && relative(base, base, rest));
    for (int i = 0; i < 9; ++i) CHECK(std::llabs(rest.m[i / 3][i % 3] - kPlain.m[i / 3][i % 3]) < 16);
    double product[3][3] = {};
    const double half[3] = {1, .7, .4};
    for (int o = 0; o < 3; ++o) for (int i = 0; i < 3; ++i) product[o][i] = half[o] * seen[0][o][i];
    words(product, w);
    CHECK(take(w, warm) && relative(warm, base, rest));
    for (int o = 0; o < 3; ++o) for (int i = 0; i < 3; ++i) CHECK(std::fabs(double(rest.m[o][i]) / double(kUnit) - (o == i ? half[o] : 0)) < 1e-5);
    words({{1, 0, 0}, {1, 0, 0}, {0, 0, 1}}, w);
    CHECK(take(w, base) && !relative(warm, base, rest));
    std::puts("all passed");
}
