// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's colours: red, green and blue in the gamut of Display P3, white 7400 K. macOS is told the three and that white is D65 (0.3127 0.3290);
// the controller's colour matrix makes the second true. The numbers come from the vendor's typical factory table (/vendor/etc/display/panel_*_cali_p3.txt)
// through scripts/fit-panel-colour.py; with this tablet's own table at hand the build makes PanelUnit.h with better ones. Told this way, a colour lands
// within 1 to 2 (CIE 1976 difference) of what Android's table gives; the device tree's rounder primaries miss it by 4, unconverted sRGB by 14.
#pragma once
#include <stdint.h>
#if __has_include("PanelUnit.h")
#include "PanelUnit.h"
#else
#define BALDUR_PANEL_POINTS {44368, 20854}, {17419, 45056}, {9477, 3624}
#define BALDUR_PANEL_D65 0xfffdeb
#endif

namespace baldur_panel {

struct Point16 {uint32_t x, y;};                                    // 16.16
constexpr Point16 kPoints[3] = {BALDUR_PANEL_POINTS};
constexpr Point16 kRed = kPoints[0], kGreen = kPoints[1], kBlue = kPoints[2], kWhite = {20493, 21561};

// What is left of red, green and blue for a D65 white, in 1/255 of the coded values (the panel's gamma is 2.2). It costs 2 % of the light.
constexpr uint32_t kD65 = BALDUR_PANEL_D65, kAsMade = 0xffffff;

// The controller's matrix: signed, 0x8000 is one; diagonal only. Linux dpu_hw_dspp.c (PCC), the register order of SM8750 and later.
constexpr uint32_t pccWord(uint32_t gains, unsigned out, unsigned in)
{
    return out != in ? 0 : ((gains >> (16 - 8 * out) & 0xff) * 0x8000 + 127) / 255;
}
constexpr uint32_t pccAt(unsigned out, unsigned in) { return 0x10 + 12 * in + 4 * out; }

// The ten bytes of an EDID for the same four points, 1/1024 each.
constexpr void edidColours(uint8_t (&e)[10])
{
    const Point16 p[4] = {kRed, kGreen, kBlue, kWhite};
    uint32_t v[8] = {};
    for (unsigned i = 0; i < 4; ++i) v[2 * i] = (p[i].x + 32) >> 6, v[2 * i + 1] = (p[i].y + 32) >> 6;
    e[0] = uint8_t((v[0] & 3) << 6 | (v[1] & 3) << 4 | (v[2] & 3) << 2 | (v[3] & 3));
    e[1] = uint8_t((v[4] & 3) << 6 | (v[5] & 3) << 4 | (v[6] & 3) << 2 | (v[7] & 3));
    for (unsigned i = 0; i < 8; ++i) e[2 + i] = uint8_t(v[i] >> 2);
}

}  // namespace baldur_panel
