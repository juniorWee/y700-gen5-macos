/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What every sample passes before the audio DSP gets it: a 4th-order 130 Hz high-pass (two biquads, coefficients and arithmetic from
 * iceland's IcelandAudioProbe.cpp) that keeps low bass and any DC away from the small speakers, then the vendor's correction for these speakers
 * in this case (scripts/fit-speaker-tuning.py makes SpeakerTuning.h from the tablet's own Android settings; without it there is none), then a soft
 * limiter. The correction lowers up to 9 dB and raises less than 1; iceland's bass and presence boosts are left out on purpose. Integers only, no
 * hardware: the host test runs this file. */
#ifndef BALDUR_AUDIO_FILTER_H
#define BALDUR_AUDIO_FILTER_H
#include <stdint.h>
#if __has_include("SpeakerTuning.h")
#include "SpeakerTuning.h"
#define BALDUR_TUNED 1
#else
#define BALDUR_TUNED 0
#define BALDUR_TUNE_STAGES 1
#define BALDUR_TUNE_FILTERS {{1 << 30, 0, 0, 0, 0}}
#endif

typedef struct {
    int64_t x1, x2, y1, y2;
} BaldurBiquad;

typedef struct {
    BaldurBiquad stage[2];              /* one channel */
} BaldurHighPass;

typedef struct {
    BaldurHighPass pass;
    BaldurBiquad tune[BALDUR_TUNE_STAGES];
} BaldurSpeaker;                        /* one channel */

/* b0, b1, b2, a1, a2 in Q30 at 48 kHz. */
static const int64_t kBaldurHighPass[2][5] = {
    {1057046412, -2114092824, 1057046412, -2113939768, 1040504055},
    {1066717846, -2133435692, 1066717846, -2133281236, 1059848324},
};
static const int64_t kBaldurTune[BALDUR_TUNE_STAGES][5] = BALDUR_TUNE_FILTERS;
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

/* Q12 values; |values| stay below 2^29, so the sum of five Q30 products (factors below 2^31) fits 63 bits. half: 1 << 29 rounds to the
 * nearest; 0 rounds towards zero, so that a filter comes to rest instead of holding a last bit for ever. */
static inline int64_t baldur_biquad(BaldurBiquad *q, const int64_t *c, int64_t v, int64_t half)
{
    const int64_t sum = c[0] * v + c[1] * q->x1 + c[2] * q->x2 - c[3] * q->y1 - c[4] * q->y2;
    int64_t y = sum < 0 ? -((-sum + half) >> 30) : (sum + half) >> 30;
    if (y > (1ll << 29)) y = 1ll << 29;
    if (y < -(1ll << 29)) y = -(1ll << 29);
    q->x2 = q->x1; q->x1 = v; q->y2 = q->y1; q->y1 = y;
    return y;
}

static inline int16_t baldur_sample(int64_t v) { return (int16_t)baldur_soft_limit(v < 0 ? -((-v + 2048) >> 12) : (v + 2048) >> 12); }

/* One sample of one channel. The correction is worked out even when it is not wanted, so that it can be switched at any moment. */
static inline int16_t baldur_speaker(BaldurSpeaker *s, int16_t sample, int tuned)
{
    int64_t v = (int64_t)sample * 4096;
    for (unsigned i = 0; i < 2; ++i) v = baldur_biquad(&s->pass.stage[i], kBaldurHighPass[i], v, 1ll << 29);
    int64_t t = v;
    for (unsigned i = 0; i < BALDUR_TUNE_STAGES; ++i) t = baldur_biquad(&s->tune[i], kBaldurTune[i], t, 0);
    return baldur_sample(tuned ? t : v);
}
#endif
