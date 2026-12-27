// SPDX-License-Identifier: BSD-2-Clause-Patent
//   xcrun clang -Wall -Wextra -I package/BaldurDesktop/osk -I package/BaldurGopDisplay package/BaldurDesktop/tests/osk_lift.c -o /tmp/osk_lift && /tmp/osk_lift
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "BaldurLift.h"

int main(void) {
    const double high = 952, scale = 2;                 // points; two rows each
    assert(osk_lift_rows(399, scale, 944) == 800 && osk_lift_rows(400, scale, 944) == 800 && osk_lift_rows(400.1, scale, 944) == 816);
    assert(osk_lift_rows(500, scale, 944) == 944 && osk_lift_rows(1, scale, 944) == 16);

    // The keyboard is 400 points high: 552 of the picture stay.
    assert(osk_lift_points(700, 720, high, 400, -1) == 400);            // in the lower half: all the way
    assert(osk_lift_points(930, 950, high, 400, -1) == 400);            // the last line of the desktop
    assert(osk_lift_points(424, 440, high, 400, -1) == 400);
    assert(osk_lift_points(60, 90, high, 400, -1) == 36);               // an address bar: it stays below the edge
    assert(osk_lift_points(10, 30, high, 400, -1) == 0);                // at the very top: nothing to lift
    assert(osk_lift_points(60, 90, high, 400, 400) == 36);              // and comes back into sight
    assert(osk_lift_points(60, 90, high, 400, 40) == 40);               // it is in sight: nothing moves
    assert(osk_lift_points(500, 530, high, 400, 40) == 40);             // another field that is
    assert(osk_lift_points(600, 630, high, 400, 40) == 400);            // one that is not
    assert(osk_lift_points(100, 900, high, 400, -1) == 358);            // higher than the room: its end, where the text goes on

    assert(osk_lift_shift(400, scale, 800) == 800 && osk_lift_shift(36, scale, 800) == 64 && osk_lift_shift(7, scale, 800) == 0 && osk_lift_shift(-3, scale, 800) == 0);
    assert(osk_lift_shift(900, scale, 800) == 800);

    srand(1);
    for (int i = 0; i < 300000; ++i) {
        const uint32_t most = 944, rows = osk_lift_rows(150 + rand() % 320, scale, most);
        const double keys = rows / scale, top = rand() % 930, bottom = top + 4 + rand() % 60, now = i % 3 ? floor(rand() % (int)(keys + 1) / 8.0) * 8 : -1;
        const double up = osk_lift_points(top, bottom, high, keys, now);
        const uint32_t shift = osk_lift_shift(up, scale, rows);
        assert(rows % 16 == 0 && rows <= most && shift % 16 == 0 && shift <= rows);
        const double at = shift / scale;                // what the kernel makes of it: is the field on the glass, above the keyboard?
        if (bottom <= high) assert(top >= at && bottom <= at + (high - keys) + 0.001);
        assert(osk_lift_points(top, bottom, high, keys, at) == at || bottom + OskLiftSeen > high || top < OskLiftSeen || up < 8);        // and it stays there
    }

    uint64_t bands = osk_lift_bands(0, 400, scale, 800);
    uint32_t first, count;
    assert(osk_lift_run(&bands, &first, &count) && first == 0 && count == 800 && !osk_lift_run(&bands, &first, &count));
    bands = osk_lift_bands(70, 136, scale, 800) | osk_lift_bands(300, 303, scale, 800) | osk_lift_bands(135, 140, scale, 800);
    assert(osk_lift_run(&bands, &first, &count) && first == 128 && count == 160);
    assert(osk_lift_run(&bands, &first, &count) && first == 592 && count == 16 && !osk_lift_run(&bands, &first, &count));
    assert(!osk_lift_bands(-20, -1, scale, 800) && !osk_lift_bands(400, 420, scale, 800) && osk_lift_bands(-20, 1, scale, 800) == 1);
    bands = osk_lift_bands(0, 512, scale, 1024);
    assert(bands == ~0ull && osk_lift_run(&bands, &first, &count) && first == 0 && count == 1024 && !bands);
    for (int i = 0; i < 100000; ++i) {                  // every row that changed is sent
        const uint32_t rows = 16 * (1 + (uint32_t)rand() % 64);
        const double a = rand() % 5000 / 10.0, b = a + rand() % 800 / 10.0;
        bands = osk_lift_bands(a, b, scale, rows);
        bool sent[1024] = {false};
        while (osk_lift_run(&bands, &first, &count)) for (uint32_t r = first; r < first + count; ++r) assert(r < rows && !sent[r]), sent[r] = true;
        for (uint32_t r = 0; r < rows; ++r) if (r + 1 > a * scale && r < b * scale) assert(sent[r]);
    }
    puts("lift: all passed");
}
