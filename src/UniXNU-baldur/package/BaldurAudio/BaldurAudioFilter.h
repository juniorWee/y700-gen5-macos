/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What every sample passes before the audio DSP gets it: a 4th-order 130 Hz high-pass (two biquads, coefficients and arithmetic from
 * iceland's IcelandAudioProbe.cpp) that keeps low bass and any DC away from the small speakers, then a soft limiter. No stage amplifies:
 * iceland's bass and presence boosts are left out on purpose. Integers only, no hardware: the host test runs this file. */
#ifndef BALDUR_AUDIO_FILTER_H
#define BALDUR_AUDIO_FILTER_H
#include <stdint.h>

typedef struct {
    int64_t x1, x2, y1, y2;
} BaldurBiquad;

typedef struct {
    BaldurBiquad stage[2];              /* one channel */
} BaldurHighPass;

/* b0, b1, b2, a1, a2 in Q30 at 48 kHz. */
static const int64_t kBaldurHighPass[2][5] = {
    {1057046412, -2114092824, 1057046412, -2113939768, 1040504055},
    {1066717846, -2133435692, 1066717846, -2133281236, 1059848324},
};
#define BALDUR_LIMIT_FROM   23000       /* linear up to here (-3 dBFS), never above BALDUR_LIMIT_TOP */
#define BALDUR_LIMIT_ROOM   6204
#define BALDUR_LIMIT_TOP    (BALDUR_LIMIT_FROM + BALDUR_LIMIT_ROOM)

static inline int32_t baldur_soft_limit(int64_t v)
{
    const int64_t size = v < 0 ? -v : v;
    if (size <= BALDUR_LIMIT_FROM) return (int32_t)v;
    const int64_t over = size - BALDUR_LIMIT_FROM;
    const int64_t out = BALDUR_LIMIT_FROM + BALDUR_LIMIT_ROOM * over / (over + BALDUR_LIMIT_ROOM);
    return (int32_t)(v < 0 ? -out : out);
}

/* One sample of one channel. Q12 inside; |values| stay below 2^29, so the sum of five Q30 products fits 63 bits. */
static inline int16_t baldur_high_pass(BaldurHighPass *h, int16_t sample)
{
    int64_t v = (int64_t)sample * 4096;
    for (unsigned s = 0; s < 2; ++s) {
        BaldurBiquad *q = &h->stage[s];
        const int64_t *c = kBaldurHighPass[s];
        const int64_t sum = c[0] * v + c[1] * q->x1 + c[2] * q->x2 - c[3] * q->y1 - c[4] * q->y2;
        int64_t y = sum < 0 ? -((-sum + (1ll << 29)) >> 30) : (sum + (1ll << 29)) >> 30;
        if (y > (1ll << 29)) y = 1ll << 29;
        if (y < -(1ll << 29)) y = -(1ll << 29);
        q->x2 = q->x1; q->x1 = v; q->y2 = q->y1; q->y1 = y;
        v = y;
    }
    return (int16_t)baldur_soft_limit(v < 0 ? -((-v + 2048) >> 12) : (v + 2048) >> 12);
}
#endif
