// SPDX-License-Identifier: BSD-2-Clause-Patent
// A quiet start's progress bar, in the upright panel's pixels but lying the way macOS's desktop will (PanelTurn.h):
// turn = 90: picture (x, y) -> panel (y, picture width - 1 - x); turn = 270: picture (x, y) -> panel (picture height - 1 - y, x).
#pragma once
#include <stdint.h>

namespace baldur_quiet {

constexpr uint32_t kLong = 640, kThick = 10;                        // 40 mm x 0.6 mm
constexpr uint32_t kEmpty = 0xff2c2c2e, kFull = 0xffd8d8dc;
constexpr uint32_t kEnds[kThick] = {3, 1, 1, 0, 0, 0, 0, 1, 1, 3};  // a rounded end: pixels left out of each row

// Per mille of the bar after ms milliseconds. usual: how long it normally takes until the desktop's first picture. A start that takes
// longer never fills the bar: it creeps on, so that a slow start and one that hangs look different from a finished one.
constexpr uint32_t progress(uint32_t ms, uint32_t usual)
{
    return ms <= usual ? ms * 920 / usual : 920 + 70 * (ms - usual) / ms;
}

struct Bar {
    uint32_t *pixels;
    uint32_t pitch, width, height;                                  // of the panel, pitch in bytes
    uint32_t turn;                                                  // 90 or 270

    bool fits() const
    {
        return pixels && (turn == 90 || turn == 270) && !(pitch & 3) && pitch / 4 >= width && width >= 4 * kThick && height >= 2 * kLong;
    }
    // Columns from..to of the bar in one colour.
    void draw(uint32_t from, uint32_t to, uint32_t colour) const
    {
        if (!fits()) return;
        const uint32_t left = (height - kLong) / 2, top = (width - kThick) / 2;   // the picture is as wide as the panel is high
        for (uint32_t x = from; x < to && x < kLong; ++x) {
            const uint32_t end = x < kLong - 1 - x ? x : kLong - 1 - x, across = left + x;
            volatile uint32_t *row = pixels + uint64_t(turn == 90 ? height - 1 - across : across) * (pitch / 4);
            for (uint32_t y = 0; y < kThick; ++y)
                if (end >= kEnds[y]) row[turn == 90 ? top + y : width - 1 - top - y] = colour;
        }
    }
};

}  // namespace baldur_quiet
