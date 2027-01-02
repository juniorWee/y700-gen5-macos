// SPDX-License-Identifier: BSD-2-Clause-Patent
// core/0009: the chip's loader refuses an image that comes before it had its pause and its contexts, and a reset takes both away. The driver's own lines (pre_load.inc).
#include <stdio.h>
struct mhi_controller { int contexts, waited; };
static struct mhi_controller *chip;
static void lx_delay_ms(int ms) { chip->waited += ms; }
static void lx_log(int level, const char *text, int r) { (void)level, (void)text, (void)r; }
int mhi_init_mmio(struct mhi_controller *c) { return c->contexts = c->waited >= 200, 0; }
#define NW_BOOT_SETTLE_MS 200
#include "pre_load.inc"
int main(void)
{
    struct mhi_controller c = {0};
    unsigned bad = 0;
    chip = &c;
    for (unsigned start = 1; start <= 3; ++start) {
        c = (struct mhi_controller){0};                         // a reset with its link: a new life
        nw_mhi_pre_load(&c);
        if (!c.contexts) ++bad, printf("start %u: the image is offered to a loader without contexts\n", start);
    }
    printf("image_again: 3 starts, %u bad\n", bad);
    return bad != 0;
}
