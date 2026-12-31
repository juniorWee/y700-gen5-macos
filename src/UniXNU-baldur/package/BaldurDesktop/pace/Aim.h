// SPDX-License-Identifier: BSD-2-Clause-Patent
// Where a finger can go over a window without touching one that lies in front of it. Rounds before 30 December put it into the window's middle, where another
// program's window often lay: what they called Safari was System Settings (docs/performance.md, "The candidate day111").
#pragma once
#include <stdbool.h>

typedef struct {double x, y, w, h;} AimBox;

// The place across nearest to the middle whose way from top to bottom no box in front covers. false: there is none, and *across stays as it was.
static inline bool aim_column(AimBox window, double top, double bottom, const AimBox *front, unsigned count, double *across)
{
    enum {Edge = 40, Step = 8, Room = 6};               // points: not on the window's edge, how fine to look, how near another window may be
    const double middle = window.x + window.w / 2;
    for (double off = 0; off <= window.w / 2 - Edge; off += Step)
        for (int side = -1; side <= 1; side += 2) {
            const double x = middle + side * off;
            bool free = true;
            for (unsigned i = 0; free && i < count; ++i)
                free = x < front[i].x - Room || x > front[i].x + front[i].w + Room || bottom < front[i].y - Room || top > front[i].y + front[i].h + Room;
            if (free) return *across = x, true;
        }
    return false;
}
