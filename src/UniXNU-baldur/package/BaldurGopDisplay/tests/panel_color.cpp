// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. panel_color.cpp -o /tmp/panel_color && /tmp/panel_color
#include "PanelColor.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
using namespace baldur_panel;

#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

int main()
{
    // Near Display P3, and white loses blue first: numbers of another table, or in another order, do not pass.
    const double p3[3][2] = {{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}};
    for (int i = 0; i < 3; ++i) CHECK(std::fabs(kPoints[i].x / 65536.0 - p3[i][0]) < 0.02 && std::fabs(kPoints[i].y / 65536.0 - p3[i][1]) < 0.02);
    CHECK((kD65 >> 16) == 0xff && (kD65 >> 8 & 0xff) >= 0xf0 && (kD65 & 0xff) >= 0xd8 && (kD65 & 0xff) < (kD65 >> 8 & 0xff));

    CHECK(pccWord(kAsMade, 0, 0) == 0x8000 && pccWord(kAsMade, 1, 1) == 0x8000 && pccWord(kAsMade, 2, 2) == 0x8000 && pccWord(kD65, 0, 1) == 0);
    CHECK(pccWord(0xfffdeb, 2, 2) == (0xeb * 0x8000 + 127) / 255 && pccWord(0xfffdeb, 1, 1) == (0xfd * 0x8000 + 127) / 255);
    CHECK(pccAt(0, 0) == 0x10 && pccAt(1, 0) == 0x14 && pccAt(0, 1) == 0x1c && pccAt(1, 1) == 0x20 && pccAt(2, 2) == 0x30);

    uint8_t e[10];
    edidColours(e);
    const auto at = [&](int i) { return (e[2 + i] << 2 | (e[i / 4] >> (6 - 2 * (i % 4)) & 3)) / 1024.0; };
    for (int i = 0; i < 3; ++i) CHECK(std::fabs(at(2 * i) - kPoints[i].x / 65536.0) < 0.001 && std::fabs(at(2 * i + 1) - kPoints[i].y / 65536.0) < 0.001);
    CHECK(std::fabs(at(6) - 0.3127) < 0.001 && std::fabs(at(7) - 0.3290) < 0.001);
    std::puts("all passed");
}
