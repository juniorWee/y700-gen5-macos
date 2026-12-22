// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel stands upright (1904 x 3040); macOS gets a landscape display (3040 x 1904) and every frame is turned while it is copied.
// Turning it here instead of in WindowServer keeps touches, windows and Apple's on-screen keyboard in one coordinate system: under a
// WindowServer rotation macOS 27.3's Assistive Control reads touches 90 degrees off (legion-y700-gen4-macos docs/PITFALLS.md 15).
// turn = 90:  picture (x, y) -> panel (y, picture width - 1 - x), the panel's lower left corner is the picture's upper left one.
// turn = 270: picture (x, y) -> panel (picture height - 1 - y, x).
#pragma once
#include <stdint.h>

namespace baldur_turn {

constexpr uint32_t kTile = 16;   // pixels: a tile's row is one 64-byte line of write-combined memory

struct Job {
    const uint8_t *picture;
    uint64_t pictureStride;
    uint8_t *panel;
    uint64_t panelStride;
    uint32_t width, height;   // of the picture
    uint32_t turn;            // 90 or 270
};

inline bool valid(const Job &j, uint64_t pictureBytes, uint64_t panelBytes)
{
    if (!j.picture || !j.panel || !j.width || !j.height || j.width > 16384 || j.height > 16384 || (j.turn != 90 && j.turn != 270)) return false;
    if (((uintptr_t)j.picture | (uintptr_t)j.panel | j.pictureStride | j.panelStride) & 3) return false;
    if (j.pictureStride < uint64_t(j.width) * 4 || j.panelStride < uint64_t(j.height) * 4) return false;
    return pictureBytes / j.pictureStride >= j.height && panelBytes / j.panelStride >= j.width;
}

// Bands of 16 picture rows (16 panel columns); any thread may draw any band.
inline uint32_t bands(const Job &j) { return (j.height + kTile - 1) / kTile; }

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

inline void band(const Job &j, uint32_t index)
{
    const uint32_t y0 = index * kTile, rows = j.height - y0 < kTile ? j.height - y0 : kTile;
    const bool left = j.turn == 90;                         // rows run left to right on the panel, columns from its lower edge up
    const uint32_t panelX = left ? y0 : j.height - y0 - rows;
    const uint8_t *in = j.picture + uint64_t(y0) * j.pictureStride;
    alignas(64) Pixels4 tile[kTile][4];
    for (uint32_t x0 = 0; x0 < j.width; x0 += kTile) {
        const uint32_t columns = j.width - x0 < kTile ? j.width - x0 : kTile;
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
}

// A touch in panel pixels as a point of the picture.
inline void point(uint32_t turn, int32_t panelWidth, int32_t panelHeight, int32_t &x, int32_t &y)
{
    const int32_t px = x, py = y;
    if (turn == 90) x = panelHeight - 1 - py, y = px;
    else if (turn == 270) x = py, y = panelWidth - 1 - px;
}

}  // namespace baldur_turn
