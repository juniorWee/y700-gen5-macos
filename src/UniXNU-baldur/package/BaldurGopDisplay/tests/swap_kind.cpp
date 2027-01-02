// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../SwapKind.h"
#include <cstdio>
int main()
{
    const struct { const char *what; uint32_t updated, disabled, background; baldur_swap_kind want; } cases[] = {
        {"every layer off, over black", 0x8000000f, 0x8000000f, 0xff000000, kSwapBlack},
        {"every layer off", 0xf, 0xf, 0, kSwapBlack},
        {"the desktop's layer off", 1, 1, 0, kSwapBlack},
        {"the desktop's layer off, over black", 0x80000001, 0x80000001, 0xff000000, kSwapBlack},
        {"a new brightness and nothing else", 0, 0, 0, kSwapQuiet},
        {"the pointer's layer off", 2, 2, 0, kSwapQuiet},
        {"all but the desktop's layer off", 0xe, 0xe, 0, kSwapQuiet},
        {"the background black, as it is", 0x80000000, 0x80000000, 0xff000000, kSwapQuiet},
        {"the background red", 0x80000001, 0x80000001, 0xffff0000, kSwapRefused},
        {"a background that is not said to be new", 1, 1, 0xff000000, kSwapRefused},
        {"a layer that stays on, without a picture", 3, 2, 0, kSwapRefused},
        {"a layer off that is not updated", 1, 3, 0, kSwapRefused},
        {"a layer nobody knows", 0x10, 0x10, 0, kSwapRefused},
    };
    int bad = 0;
    for (const auto &c : cases)
        if (const int got = baldur_swap_without_picture(c.updated, c.disabled, c.background); got != c.want) printf("BAD %s: %d instead of %d\n", c.what, got, c.want), ++bad;
    puts(bad ? "FAILED" : "swap kinds: all right");
    return bad != 0;
}
