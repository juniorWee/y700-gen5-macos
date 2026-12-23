// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of rotate/Portrait.h: xcrun clang -Wall -Wextra -fsanitize=address,undefined -I../rotate rotate_follow.c -framework CoreFoundation -o /tmp/t && /tmp/t
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "Portrait.h"
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int kernelTurn(int held, int desktop, int turn) {        // PanelHold.h, turnFor
    const int t = (held - desktop + 360) % 360;
    return t % 180 == 90 ? t : turn;
}

int main(void) {
    double again = 0;
    RotateMemory m = {.held = -1};
    // From every state to every other: at most one turn by macOS, and none for half a turn.
    for (int turn = 90; turn < 360; turn += 180) for (int desktop = 0; desktop < 360; desktop += 90) for (int held = 0; held < 360; held += 90) {
        int t = kernelTurn(held, desktop, turn), d = desktop, turns = 0;
        for (int angle; (angle = rotateWanted(&m, (RotateSees){held, t, d, true}, 0, &again)) >= 0; ++turns) {
            CHECK(turns == 0 && angle % 90 == 0 && angle < 360);
            d = angle;
            t = kernelTurn(held, d, t);
            rotateDone(&m, true, 0);
        }
        CHECK((t + d) % 360 == held && again == 0);
        CHECK(turns == ((desktop - held) % 180 == 0) && (!turns || t == turn));
    }
    // Nothing known, locked, a display that stands upright by itself.
    CHECK(rotateWanted(&m, (RotateSees){-1, 90, 0, true}, 0, &again) == -1);
    CHECK(rotateWanted(&m, (RotateSees){0, 90, 0, false}, 0, &again) == -1);
    CHECK(rotateWanted(&m, (RotateSees){90, 0, 90, true}, 0, &again) == -1);
    CHECK(rotateWanted(&m, (RotateSees){0, 90, -1, true}, 0, &again) == -1);
    // By hand: stays until another edge is up, also when that one needs nothing.
    rotateByHand(&m, (RotateSees){0, 90, 0, true});
    CHECK(rotateWanted(&m, (RotateSees){0, 90, 0, true}, 5, &again) == -1);
    CHECK(rotateWanted(&m, (RotateSees){90, 90, 0, true}, 5, &again) == -1);
    CHECK(rotateWanted(&m, (RotateSees){0, 90, 0, true}, 5, &again) == 270);
    // WindowServer does not do it: 2, 4, 8 ... 60 s; another edge asks at once.
    double now = 100, waits[7] = {2, 4, 8, 16, 32, 60, 60};
    for (int i = 0; i < 7; ++i) {
        CHECK(rotateWanted(&m, (RotateSees){0, 90, 0, true}, now, &again) == 270 && again == 0);
        rotateDone(&m, false, now);
        CHECK(rotateWanted(&m, (RotateSees){0, 90, 0, true}, now + 1, &again) == -1 && fabs(again - (waits[i] - 1)) < 1e-9);
        now += waits[i];
    }
    CHECK(rotateWanted(&m, (RotateSees){180, 90, 180, true}, now - 50, &again) == 90);
    puts("all passed");
    return 0;
}
