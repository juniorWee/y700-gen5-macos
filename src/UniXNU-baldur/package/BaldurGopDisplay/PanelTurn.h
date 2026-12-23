// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel stands upright (1904 x 3040); macOS gets a landscape display (3040 x 1904) and every frame is turned while it is copied.
// Turning it here instead of in WindowServer keeps touches, windows and Apple's on-screen keyboard in one coordinate system: under a
// WindowServer rotation macOS 27.3's Assistive Control reads touches 90 degrees off (legion-y700-gen4-macos docs/PITFALLS.md 15).
// turn = 90:  picture (x, y) -> panel (y, picture width - 1 - x), the panel's lower left corner is the picture's upper left one.
// turn = 270: picture (x, y) -> panel (picture height - 1 - y, x).
// large (baldur-large=1, off by default): macOS gets three quarters of the panel's pixels each way (2280 x 1428), and every 3 x 3 of them become 4 x 4 on the panel, through
// Catmull-Rom's cubic: between two pixels plain blending made text visibly soft.
// macOS's buttons are made for a mouse: at the panel's own size they are 2.7 mm high here, a finger needs all that can be had.
#pragma once
#include <stdint.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace baldur_turn {

constexpr uint32_t kTile = 16;   // pixels: a tile's row is one 64-byte line of write-combined memory

struct Job {
    const uint8_t *picture;
    uint64_t pictureStride;
    uint8_t *panel;
    uint64_t panelStride;
    uint32_t width, height;   // of the picture
    uint32_t turn;            // 90 or 270
    bool large;               // 3 pixels of the picture become 4 of the panel
};

inline uint32_t onPanel(uint32_t pixels, bool large) { return large ? pixels / 3 * 4 : pixels; }
constexpr uint32_t kLargeTile = 12;                         // of the picture: 16 on the panel
inline uint32_t bandRows(const Job &j) { return j.large ? kLargeTile : kTile; }

inline bool valid(const Job &j, uint64_t pictureBytes, uint64_t panelBytes)
{
    if (!j.picture || !j.panel || !j.width || !j.height || j.width > 16384 || j.height > 16384 || (j.turn != 90 && j.turn != 270)) return false;
    if (((uintptr_t)j.picture | (uintptr_t)j.panel | j.pictureStride | j.panelStride) & 3) return false;
    if (j.large && (j.width % kLargeTile || j.height % kLargeTile || j.width < 2 * kLargeTile)) return false;
    if (j.pictureStride < uint64_t(j.width) * 4 || j.panelStride < uint64_t(onPanel(j.height, j.large)) * 4) return false;
    return pictureBytes / j.pictureStride >= j.height && panelBytes / j.panelStride >= onPanel(j.width, j.large);
}

// Bands of 16 panel columns (16 or 12 picture rows); any thread may draw any band.
inline uint32_t bands(const Job &j) { return (j.height + bandRows(j) - 1) / bandRows(j); }

typedef uint32_t Pixels4 __attribute__((vector_size(16)));
typedef uint64_t Pixels2 __attribute__((vector_size(16)));

// 4 x 4 pixels of four rows, turned: out[n] holds column n of the four rows, top row first.
inline void columns4(const uint8_t *r0, const uint8_t *r1, const uint8_t *r2, const uint8_t *r3, Pixels4 out[4])
{
    Pixels4 a, b, c, d;
    __builtin_memcpy(&a, r0, 16);
    __builtin_memcpy(&b, r1, 16);
    __builtin_memcpy(&c, r2, 16);
    __builtin_memcpy(&d, r3, 16);
    const Pixels2 ab0 = (Pixels2)__builtin_shufflevector(a, b, 0, 4, 2, 6), ab1 = (Pixels2)__builtin_shufflevector(a, b, 1, 5, 3, 7);
    const Pixels2 cd0 = (Pixels2)__builtin_shufflevector(c, d, 0, 4, 2, 6), cd1 = (Pixels2)__builtin_shufflevector(c, d, 1, 5, 3, 7);
    out[0] = (Pixels4)__builtin_shufflevector(ab0, cd0, 0, 2);
    out[1] = (Pixels4)__builtin_shufflevector(ab1, cd1, 0, 2);
    out[2] = (Pixels4)__builtin_shufflevector(ab0, cd0, 1, 3);
    out[3] = (Pixels4)__builtin_shufflevector(ab1, cd1, 1, 3);
}

// One tile of a band: up to 16 x 16 pixels of the picture from (x0, y0) on. in: the picture's row y0.
__attribute__((always_inline)) inline void turnTile(const Job &j, const uint8_t *in, uint32_t x0, uint32_t rows, uint32_t columns, uint32_t panelX)
{
    const bool left = j.turn == 90;                         // rows run left to right on the panel, columns from its lower edge up
    alignas(64) Pixels4 tile[kTile][4];
    if (rows == kTile && columns == kTile) {
        for (uint32_t r = 0; r < kTile; r += 4) {
            const uint8_t *row[4];
            for (uint32_t k = 0; k < 4; ++k) row[k] = in + uint64_t(left ? r + k : kTile - 1 - r - k) * j.pictureStride + uint64_t(x0) * 4;
            for (uint32_t c = 0; c < kTile; c += 4) {
                Pixels4 turned[4];
                columns4(row[0] + c * 4, row[1] + c * 4, row[2] + c * 4, row[3] + c * 4, turned);
                for (uint32_t k = 0; k < 4; ++k) tile[c + k][r / 4] = turned[k];
            }
        }
    } else {
        for (uint32_t c = 0; c < columns; ++c)
            for (uint32_t r = 0; r < rows; ++r)
                __builtin_memcpy((uint32_t *)tile[c] + r, in + uint64_t(left ? r : rows - 1 - r) * j.pictureStride + uint64_t(x0 + c) * 4, 4);
    }
    for (uint32_t c = 0; c < columns; ++c) {
        const uint64_t panelY = left ? j.width - 1 - (x0 + c) : x0 + c;
        uint8_t *out = j.panel + panelY * j.panelStride + uint64_t(panelX) * 4;
        if (rows == kTile) {
            // The panel memory only accepts what fits its alignment: whole vectors when the line allows it, pixels otherwise.
            if (!((uintptr_t)out & 15)) {
                volatile Pixels4 *line = (volatile Pixels4 *)out;
                line[0] = tile[c][0];
                line[1] = tile[c][1];
                line[2] = tile[c][2];
                line[3] = tile[c][3];
                continue;
            }
        }
        volatile uint32_t *pixel = (volatile uint32_t *)out;
        for (uint32_t r = 0; r < rows; ++r) pixel[r] = ((const uint32_t *)tile[c])[r];
    }
}

inline void band(const Job &j, uint32_t index)
{
    const uint32_t y0 = index * kTile, rows = j.height - y0 < kTile ? j.height - y0 : kTile;
    const uint32_t panelX = j.turn == 90 ? y0 : j.height - y0 - rows;
    const uint8_t *in = j.picture + uint64_t(y0) * j.pictureStride;
    for (uint32_t x0 = 0; x0 < j.width; x0 += kTile) turnTile(j, in, x0, rows, j.width - x0 < kTile ? j.width - x0 : kTile, panelX);
}

// Four pixels from four neighbours each: (b * w[1] + c * w[2] - a * w[0] - d * w[3]) / 128 for every byte, kept within 0..255. With vector
// registers where the file is built with them (the kernel saves them at every exception, exception_asm.h), else byte by byte.
__attribute__((always_inline)) inline void blend(const void *a, const void *b, const void *c, const void *d, const uint8_t w[4], void *out)
{
#if defined(__ARM_NEON)
    uint8x16_t p, q, r, s;
    __builtin_memcpy(&p, a, 16);
    __builtin_memcpy(&q, b, 16);
    __builtin_memcpy(&r, c, 16);
    __builtin_memcpy(&s, d, 16);
    const uint8x16_t w0 = vdupq_n_u8(w[0]), w1 = vdupq_n_u8(w[1]), w2 = vdupq_n_u8(w[2]), w3 = vdupq_n_u8(w[3]);
    const uint16x8_t low = vqsubq_u16(vmlal_u8(vmull_u8(vget_low_u8(q), vget_low_u8(w1)), vget_low_u8(r), vget_low_u8(w2)),
                                      vmlal_u8(vmull_u8(vget_low_u8(p), vget_low_u8(w0)), vget_low_u8(s), vget_low_u8(w3)));
    const uint16x8_t high = vqsubq_u16(vmlal_high_u8(vmull_high_u8(q, w1), r, w2), vmlal_high_u8(vmull_high_u8(p, w0), s, w3));
    const uint8x16_t z = vqrshrn_high_n_u16(vqrshrn_n_u16(low, 7), high, 7);
    __builtin_memcpy(out, &z, 16);
#else
    const uint8_t *p = static_cast<const uint8_t *>(a), *q = static_cast<const uint8_t *>(b);
    const uint8_t *r = static_cast<const uint8_t *>(c), *s = static_cast<const uint8_t *>(d);
    for (unsigned i = 0; i < 16; ++i) {
        const int32_t v = (q[i] * w[1] + r[i] * w[2] - p[i] * w[0] - s[i] * w[3] + 64) >> 7;
        static_cast<uint8_t *>(out)[i] = uint8_t(v < 0 ? 0 : v > 255 ? 255 : v);
    }
#endif
}

// Panel pixel n of a group of four lies an eighth, three, five or seven eighths behind picture pixel n - 1 of its three; it is made of that
// one, the one before it and the two after it. So sixteen panel pixels need the picture's twelve and two more on either side: sixteen too.
constexpr uint32_t kBeside = 2;
constexpr uint32_t kLargeSpan = kLargeTile + 2 * kBeside;
constexpr uint8_t kCubic[4][4] = {{1, 12, 123, 6}, {6, 50, 93, 9}, {9, 93, 50, 6}, {6, 123, 12, 1}};
inline uint32_t largeFirst(uint32_t n) { return n / 4 * 3 + n % 4; }    // of the span: the first of the four

inline void largeBand(const Job &j, uint32_t index)
{
    const int32_t y0 = int32_t(index * kLargeTile), width = int32_t(j.width), height = int32_t(j.height);
    const uint32_t panelWidth = onPanel(j.height, true), panelHeight = onPanel(j.width, true);
    const bool left = j.turn == 90;
    const uint32_t panelX = left ? index * kTile : panelWidth - (index + 1) * kTile;
    const uint8_t *rows[kLargeSpan];                        // rows y0 - 2 to y0 + 13, the edge ones repeated
    for (int32_t k = 0; k < int32_t(kLargeSpan); ++k) {
        int32_t y = y0 - int32_t(kBeside) + k;
        y = y < 0 ? 0 : y >= height ? height - 1 : y;
        rows[k] = j.picture + uint64_t(y) * j.pictureStride;
    }
    for (int32_t x0 = 0; x0 < width; x0 += kLargeTile) {
        const bool edge = x0 == 0 || x0 + int32_t(kLargeTile + kBeside) > width;
        alignas(16) uint32_t edges[kLargeSpan][kLargeSpan];
        const uint8_t *in[kLargeSpan];
        for (uint32_t k = 0; k < kLargeSpan; ++k) {
            if (!edge) {
                in[k] = rows[k] + uint64_t(x0 - int32_t(kBeside)) * 4;
                continue;
            }
            for (int32_t c = 0; c < int32_t(kLargeSpan); ++c) {
                int32_t x = x0 - int32_t(kBeside) + c;
                x = x < 0 ? 0 : x >= width ? width - 1 : x;
                __builtin_memcpy(&edges[k][c], rows[k] + uint64_t(x) * 4, 4);
            }
            in[k] = reinterpret_cast<const uint8_t *>(edges[k]);
        }
        alignas(64) Pixels4 across[kTile][4];               // sixteen blended rows, in the order of the panel's columns
        for (uint32_t r = 0; r < kTile; ++r) {
            const uint32_t s = left ? r : kTile - 1 - r, a = largeFirst(s);
            for (uint32_t c = 0; c < 4; ++c)
                blend(in[a] + c * 16, in[a + 1] + c * 16, in[a + 2] + c * 16, in[a + 3] + c * 16, kCubic[s % 4], &across[r][c]);
        }
        alignas(64) Pixels4 column[kTile][4];               // [picture column x0 - 2 + n][of the sixteen rows]
        for (uint32_t r = 0; r < kTile; r += 4)
            for (uint32_t c = 0; c < 4; ++c) {
                Pixels4 turned[4];
                columns4(reinterpret_cast<const uint8_t *>(&across[r][c]), reinterpret_cast<const uint8_t *>(&across[r + 1][c]),
                         reinterpret_cast<const uint8_t *>(&across[r + 2][c]), reinterpret_cast<const uint8_t *>(&across[r + 3][c]), turned);
                for (uint32_t k = 0; k < 4; ++k) column[c * 4 + k][r / 4] = turned[k];
            }
        for (uint32_t n = 0; n < kTile; ++n) {
            const uint32_t a = largeFirst(n), at = uint32_t(x0) / kLargeTile * kTile + n;
            uint8_t *out = j.panel + uint64_t(left ? panelHeight - 1 - at : at) * j.panelStride + uint64_t(panelX) * 4;
            alignas(16) Pixels4 line[4];
            for (uint32_t c = 0; c < 4; ++c) blend(&column[a][c], &column[a + 1][c], &column[a + 2][c], &column[a + 3][c], kCubic[n % 4], &line[c]);
            if (!((uintptr_t)out & 15)) {
                volatile Pixels4 *to = (volatile Pixels4 *)out;
                for (uint32_t c = 0; c < 4; ++c) to[c] = line[c];
            } else {
                volatile uint32_t *to = (volatile uint32_t *)out;
                for (uint32_t c = 0; c < kTile; ++c) to[c] = ((const uint32_t *)line)[c];
            }
        }
    }
}

// The whole panel turned over (180 degrees): the last pixel first. bytes: a multiple of 64, both on 64-byte lines.
inline void over(const uint8_t *from, uint8_t *to, uint64_t bytes)
{
    const volatile Pixels4 *in = reinterpret_cast<const volatile Pixels4 *>(from + bytes);
    volatile Pixels4 *out = reinterpret_cast<volatile Pixels4 *>(to);
    for (uint64_t n = bytes / 64; n; --n) {
        in -= 4;
        const Pixels4 a = in[0], b = in[1], c = in[2], d = in[3];
        out[0] = __builtin_shufflevector(d, d, 3, 2, 1, 0);
        out[1] = __builtin_shufflevector(c, c, 3, 2, 1, 0);
        out[2] = __builtin_shufflevector(b, b, 3, 2, 1, 0);
        out[3] = __builtin_shufflevector(a, a, 3, 2, 1, 0);
        out += 4;
    }
}

// One picture of the way from upright to upside down: the panel's old picture turned about its middle, black around it.
struct Spin {
    const uint8_t *from;        // in ordinary memory: this reads it in every direction
    uint8_t *to;
    uint64_t stride;            // of both
    int32_t width, height;
    int32_t acrossX, acrossY;   // 65536ths: how the place in the old picture moves with one pixel to the right; down is (-acrossY, acrossX)
};
constexpr int32_t kSpinRows = 32;
inline uint32_t spinBands(const Spin &s) { return uint32_t(s.height + kSpinRows - 1) / kSpinRows; }

// done: 0..1 of the time. Slow, fast, slow, and a quarter smaller half way, so that more of the picture stays on the panel.
inline Spin spinAt(const uint8_t *from, uint8_t *to, uint64_t stride, int32_t width, int32_t height, float done)
{
    constexpr float pi = 3.14159265f;
    done = done < 0 ? 0 : done > 1 ? 1 : done;
    const float angle = pi * done * done * (3 - 2 * done), near = angle > pi / 2 ? pi - angle : angle;
    const float sine = 16 * angle * (pi - angle) / (5 * pi * pi - 4 * angle * (pi - angle));               // Bhaskara: within 0.2 %
    const float cosine = (pi * pi - 4 * near * near) / (pi * pi + near * near) * (angle > pi / 2 ? -1 : 1);
    const float grown = 65536 / (1 - 0.25f * sine);
    return {from, to, stride, width, height, int32_t(cosine * grown), int32_t(sine * grown)};
}

inline void spinBand(const Spin &s, uint32_t index)
{
    const int32_t y0 = int32_t(index) * kSpinRows, y1 = y0 + kSpinRows < s.height ? y0 + kSpinRows : s.height;
    const int64_t ax = s.acrossX, ay = s.acrossY, middleX = (int64_t(s.width) << 15), middleY = (int64_t(s.height) << 15);
    auto place = [&](int32_t x, int32_t y, int64_t &u, int64_t &v) {      // of pixel centres
        const int64_t dx = 2 * int64_t(x) + 1 - s.width, dy = 2 * int64_t(y) + 1 - s.height;
        u = middleX + (dx * ax - dy * ay) / 2;
        v = middleY + (dx * ay + dy * ax) / 2;
    };
    const uint64_t w = uint64_t(s.width), h = uint64_t(s.height);
    auto inside = [&](int64_t u, int64_t v) { return uint64_t(u >> 16) < w && uint64_t(v >> 16) < h; };
    for (int32_t x0 = 0; x0 < s.width; x0 += int32_t(kTile)) {
        const int32_t n = s.width - x0 < int32_t(kTile) ? s.width - x0 : int32_t(kTile);
        int64_t a, b, c, d, e, f, g, i;
        place(x0, y0, a, b), place(x0 + n - 1, y0, c, d), place(x0, y1 - 1, e, f), place(x0 + n - 1, y1 - 1, g, i);
        const bool whole = inside(a, b) && inside(c, d) && inside(e, f) && inside(g, i);
        for (int32_t y = y0; y < y1; ++y) {
            alignas(64) uint32_t line[kTile] = {};
            int64_t u, v;
            place(x0, y, u, v);
            for (int32_t k = 0; k < n; ++k, u += ax, v += ay)
                if (whole || inside(u, v)) __builtin_memcpy(&line[k], s.from + uint64_t(v >> 16) * s.stride + uint64_t(u >> 16) * 4, 4);
            uint8_t *out = s.to + uint64_t(y) * s.stride + uint64_t(x0) * 4;
            if (n == int32_t(kTile) && !((uintptr_t)out & 15)) {
                volatile Pixels4 *at = (volatile Pixels4 *)out;
                for (uint32_t k = 0; k < 4; ++k) {
                    Pixels4 four;
                    __builtin_memcpy(&four, line + k * 4, 16);
                    at[k] = four;
                }
            } else {
                volatile uint32_t *at = (volatile uint32_t *)out;
                for (int32_t k = 0; k < n; ++k) at[k] = line[k];
            }
        }
    }
}

// A touch in panel pixels as a point of the picture.
inline void point(uint32_t turn, int32_t panelWidth, int32_t panelHeight, int32_t &x, int32_t &y)
{
    const int32_t px = x, py = y;
    if (turn == 90) x = panelHeight - 1 - py, y = px;
    else if (turn == 270) x = py, y = panelWidth - 1 - px;
}

}  // namespace baldur_turn
