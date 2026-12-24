// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// A monitor that is not there: baldur-dp-pretend=<s> plugs one in that many seconds after the driver's start, with no hardware touched. macOS then has
// a second display with this monitor's modes, its pictures go to the memory for them and no further. For tests nobody watches: what the window server
// and the settings make of the modes needs no cable. The real connector is not listened to meanwhile.
#include "BaldurDpModes.h"

namespace {

// 27 inches, 3840x2160 at 60 Hz, and what such monitors usually offer besides.
inline void pretendEdid(uint8_t *e)
{
    static const uint8_t range[18] = {0, 0, 0, 0xfd, 0, 23, 76, 15, 140, 60, 0, 10, 32, 32, 32, 32, 32, 32};
    static const uint8_t name[18] = {0, 0, 0, 0xfc, 0, 'P', 'R', 'E', 'T', 'E', 'N', 'D', ' ', '4', 'K', 10, 32, 32};
    static const uint8_t vics[] = {97, 95, 94, 93, 90, 16, 31, 34, 33, 32, 4, 19, 2, 17};
    // 533.25 MHz, 3840 160 1 32 80, 2160 62 3 5 54: reduced blanking, as most of them prefer it. The second one is 2560x1440.
    static const uint8_t first[18] = {0x4d, 0xd0, 0x00, 0xa0, 0xf0, 0x70, 0x3e, 0x80, 0x30, 0x20, 0x35, 0x00, 0x55, 0x50, 0x21, 0, 0, 0x1a};
    static const uint8_t second[18] = {0x56, 0x5e, 0x00, 0xa0, 0xa0, 0xa0, 0x29, 0x50, 0x30, 0x20, 0x35, 0x00, 0x55, 0x50, 0x21, 0, 0, 0x1a};
    memset(e, 0, 256);
    memcpy(e, kEdidHeader, 8);
    e[8] = 0x08, e[9] = 0x2c, e[10] = 1;            // "BAL"
    e[17] = 36, e[18] = 1, e[19] = 4, e[20] = 0xa5, e[21] = 60, e[22] = 34, e[23] = 0x78, e[24] = 0x06;
    e[35] = 0x21, e[36] = 8;
    memset(e + 38, 1, 16);
    e[38] = 0x81, e[39] = 0x80;                     // 1280x1024
    memcpy(e + 54, first, 18), memcpy(e + 72, second, 18), memcpy(e + 90, range, 18), memcpy(e + 108, name, 18);
    e[126] = 1;
    uint8_t *x = e + 128;
    x[0] = 2, x[1] = 3, x[2] = uint8_t(5 + sizeof vics), x[4] = uint8_t(0x40 | sizeof vics);
    memcpy(x + 5, vics, sizeof vics);
    for (unsigned b = 0; b < 2; ++b) {
        uint8_t sum = 0;
        for (unsigned i = 0; i < 127; ++i) sum = uint8_t(sum + e[b * 128 + i]);
        e[b * 128 + 127] = uint8_t(-sum);
    }
}

}  // namespace
