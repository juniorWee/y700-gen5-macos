// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a request of the window server without any picture in it asks for. The masks are those of the family's request: bits 0 to 3 are the layers, bit 31
// is the background. A layer that is updated and disabled at once is switched off; one that is not mentioned stays as it is.
// The desktop is layer 0 and nothing else (NativeLegacyRequest.h native_legacy_single_layer_state). So the screen goes dark only when layer 0 is switched
// off. Everything else leaves what is on the screen: a new brightness alone (no layer at all; macOS sends one whenever it switches the display off), the
// pointer's empty layer switched off, or the background set to the black that it already is. UniXNU refuses the first and paints the screen black for the
// others, over a desktop that macOS still believes to be there.
// Only to be asked in validateSwap: afterwards the family changes the masks (26C5035r, 0xfffffe000ac2b640).
#pragma once
#include <stdint.h>

enum baldur_swap_kind { kSwapRefused = 0, kSwapBlack, kSwapQuiet };
static inline enum baldur_swap_kind baldur_swap_without_picture(uint32_t updated, uint32_t disabled, uint32_t background)
{
    const uint32_t known = 0x8000000fu;
    if (((updated | disabled) & ~known) || updated != disabled) return kSwapRefused;            // a layer that is on, but no picture for it
    if (background != (updated & 0x80000000u ? 0xff000000u : 0)) return kSwapRefused;           // a background of another colour
    return updated & 1u ? kSwapBlack : kSwapQuiet;
}
