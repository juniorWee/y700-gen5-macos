// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the on-screen keyboard (package/BaldurDesktop/osk) tells the display driver while the picture is lifted above it: docs/baldur-keyboard.md.
// C as well as C++, the kernel as well as user space.
//
//   /dev/baldurlift       one write is one change: this header, then the rows `first` to `first + rows` of the keyboard, `width` pixels each, B G R X,
//                         without anything between them. keys = 0 and nothing behind it: the keyboard goes. Closing the node: the same, at once.
//                         One read is one report of the fingers that are on the keyboard, and waits for it: kBaldurLiftReport bytes as the touch
//                         screen's own (package/BaldurTouch/TouchScreenHid.h), 0 to 32767 over the glass, not over macOS's picture. Nobody else gets
//                         them: macOS does not know of these fingers, and the node has one reader.
//   debug.baldur_lift     struct BaldurLiftReady, for everybody: there when the kernel can do it.
#pragma once
#include <stdint.h>

enum {
    kBaldurLiftMagic = 0x4c465431,          // "1TFL"
    kBaldurLiftStep = 16,                   // rows: every number of rows here is a multiple of it
    kBaldurLiftJump = 1,                    // flags: without the animation (the keyboard's edge is being dragged)
    kBaldurLiftReport = 61,
};
struct BaldurLiftMessage {
    uint32_t magic;
    uint32_t width, height;                 // of macOS's picture, in pixels, as the sender believes it to be
    uint32_t keys;                          // how high the keyboard is, in rows
    uint32_t first, rows;                   // which of them follow; all of them when `keys` has changed
    uint32_t shift;                         // how far the picture goes up: 0 to keys
    uint32_t flags;
};
struct BaldurLiftReady {
    uint32_t width, height;                 // of macOS's picture; 0: none has been turned yet
    uint32_t most;                          // how high a keyboard may be, in rows
    uint32_t standard;                      // the boot argument baldur-osk-lift: 1 lift, 0 not, until the user has chosen
};
