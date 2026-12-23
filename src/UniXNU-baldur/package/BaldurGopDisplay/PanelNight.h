// SPDX-License-Identifier: BSD-2-Clause-Patent
// Night Shift: macOS's colour matrix in the words of the display controller's.
//
// macOS (CoreBrightness, sent by WindowServer) hands over nine numbers in rows, output by input, signed with 32 bits behind the point, for LINEAR
// light: what leaves the display = M x what goes in. The controller multiplies the CODED values, which the panel raises to 2.2. For a grey the
// right factor of a row with the sum s is s ^ (1 / 2.2) instead of s; so every row is multiplied by s ^ (1 / 2.2 - 1) = s ^ (-6 / 11). Greys and
// white come out exactly right, colours nearly. M as it is would make a warm white much too warm (0.68 of the blue instead of 0.84).
// The white point's gains (PanelColor.h) come after that. Whole numbers only: the kernel's code here has no floating point.
//
// What macOS sends, where and in which format: lenzhang/UniXNU-xiaomipad8pro docs/drivers/dpu-m4-pcc-colour.md (facts, no code).
#pragma once
#include <stdint.h>
#include "PanelColor.h"

namespace baldur_panel {

constexpr int64_t kUnit = 1 << 24;                                  // one, in Colours
struct Colours {int64_t m[3][3];};                                  // [out][in]
constexpr Colours kPlain = {{{kUnit, 0, 0}, {0, kUnit, 0}, {0, 0, kUnit}}};

inline bool operator==(const Colours &a, const Colours &b)
{
    for (unsigned i = 0; i < 9; ++i)
        if (a.m[i / 3][i % 3] != b.m[i / 3][i % 3]) return false;
    return true;
}

inline bool inRange(int64_t sum) { return sum >= kUnit / 256 && sum < 4 * kUnit; }   // of a row, for coded()

// false: not a matrix to follow. All zeros come when the screen is blanked; a sum of nothing or less in a row would be black or inverted.
inline bool take(const uint64_t (&words)[3][3], Colours &c)
{
    for (unsigned o = 0; o < 3; ++o) {
        int64_t sum = 0;
        for (unsigned i = 0; i < 3; ++i) {
            const int64_t v = int64_t(words[o][i]);
            if (v >= int64_t(4) << 32 || v <= -(int64_t(4) << 32)) return false;
            c.m[o][i] = (v + 128) >> 8;
            sum += c.m[o][i];
        }
        if (!inRange(sum)) return false;
    }
    return true;
}

// a = c x base: what c changes when base is what macOS sends with Night Shift off. false: base cannot be undone.
inline bool relative(const Colours &c, const Colours &base, Colours &a)
{
    const auto &b = base.m;
    int64_t cofactor[3][3], whole = 0;                              // [in][out] of the inverse
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned k = 0; k < 3; ++k) {
            const unsigned r1 = (r + 1) % 3, r2 = (r + 2) % 3, k1 = (k + 1) % 3, k2 = (k + 2) % 3;
            cofactor[k][r] = (b[r1][k1] * b[r2][k2] - b[r1][k2] * b[r2][k1]) >> 24;
        }
    for (unsigned k = 0; k < 3; ++k) whole += b[0][k] * cofactor[k][0] >> 24;
    if (whole < kUnit / 64 && whole > -kUnit / 64) return false;
    int64_t inverse[3][3];
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned k = 0; k < 3; ++k) {
            inverse[r][k] = cofactor[r][k] * kUnit / whole;
            if (inverse[r][k] >= 4 * kUnit || inverse[r][k] <= -4 * kUnit) return false;
        }
    for (unsigned o = 0; o < 3; ++o) {
        int64_t sum = 0;
        for (unsigned i = 0; i < 3; ++i) {
            int64_t v = 0;
            for (unsigned k = 0; k < 3; ++k) v += c.m[o][k] * inverse[k][i];
            a.m[o][i] = (v + kUnit / 2) >> 24;
            sum += a.m[o][i];
        }
        if (!inRange(sum)) return false;
    }
    return true;
}

// s ^ (-6 / 11), in and out with 24 bits behind the point; s inRange. The eleventh root by halving, then one over its sixth power.
inline int64_t coded(int64_t s)
{
    const auto times = [](uint64_t a, uint64_t b) { return a * b >> 30; };
    if (s == kUnit) return kUnit;
    const uint64_t want = uint64_t(s) << 6;
    uint64_t root = 0;
    for (uint64_t bit = 1ull << 30; bit; bit >>= 1) {
        const uint64_t t = root | bit;
        if (t > 5ull << 28) continue;                               // 1.25 ^ 11 is 11.6: never, and more would not fit into 64 bits
        const uint64_t t2 = times(t, t), t4 = times(t2, t2), t8 = times(t4, t4);
        if (times(times(t8, t2), t) <= want) root = t;
    }
    const uint64_t t2 = times(root, root), t6 = times(times(t2, t2), t2);
    return int64_t((1ull << 54) / t6);
}

inline Colours forCodedValues(const Colours &c)
{
    Colours p = c;
    for (auto &row : p.m) {
        const int64_t factor = coded(row[0] + row[1] + row[2]);
        for (int64_t &v : row) v = v * factor >> 24;
    }
    return p;
}

// The controller's word: 18 bits, two's complement, 0x8000 is one. p: from forCodedValues; gains: the white point's.
inline uint32_t nightWord(const Colours &p, uint32_t gains, unsigned out, unsigned in)
{
    const int64_t scaled = p.m[out][in] * int64_t(gains >> (16 - 8 * out) & 0xff), half = int64_t(255) << 8;
    int64_t v = (scaled + (scaled < 0 ? -half : half)) / (int64_t(255) << 9);
    v = v > 0x1ffff ? 0x1ffff : v < -0x20000 ? -0x20000 : v;
    return uint32_t(v) & 0x3ffff;
}

}  // namespace baldur_panel
