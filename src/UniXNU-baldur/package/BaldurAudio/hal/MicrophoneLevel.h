/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The microphones' level and the way out of the capture ring. Only arithmetic: tests/pure_host.c includes it alone.
 *
 * The ring holds what the converters gave (with 18 dB in front of them, as under Android), without its direct part. That is quiet: Android
 * adds its own processing behind it. So the input level control reaches from -12 to +36 dB, in the middle +12 dB, and what gets too loud is
 * bent, not cut. */
#ifndef BALDUR_MICROPHONE_LEVEL_H
#define BALDUR_MICROPHONE_LEVEL_H
#include <math.h>
#include <stdint.h>

#define MIC_MIN_DB (-12.0f)
#define MIC_MAX_DB 36.0f
#define MIC_DEFAULT 0.5f                /* the control's position */

static inline float mic_to_db(float scalar)
{
    return MIC_MIN_DB + (MIC_MAX_DB - MIC_MIN_DB) * (scalar < 0 ? 0 : scalar > 1 ? 1 : scalar);
}
static inline float mic_to_scalar(float db)
{
    const float s = (db - MIC_MIN_DB) / (MIC_MAX_DB - MIC_MIN_DB);
    return s < 0 ? 0 : s > 1 ? 1 : s;
}
static inline float mic_gain(float scalar, int muted) {return muted || !(scalar > 0) ? 0 : powf(10.0f, mic_to_db(scalar) / 20.0f);}

/* As it is up to 0.7 (-3 dBFS), then ever flatter towards 1. */
static inline float mic_soft(float x)
{
    const float a = fabsf(x);
    return a <= 0.7f ? x : copysignf(0.7f + 0.3f * tanhf((a - 0.7f) / 0.3f), x);
}

/* frames stereo frames of the time line from sample time t on. written: the time after the last one in the ring. The gain moves from
 * *from to to within 10 ms. What is not there (not yet, or no longer) is silence; returns how many frames that were. */
static inline uint32_t mic_read(const int16_t *ring, uint32_t ringFrames, uint64_t written, uint64_t t, float *out, uint32_t frames, float *from, float to)
{
    const uint64_t oldest = written > ringFrames - 1024 ? written - (ringFrames - 1024) : 0;
    const float start = *from;
    uint32_t missing = 0;
    for (uint32_t i = 0; i < frames; ++i, ++t) {
        if (t >= written || t < oldest) {
            out[2 * i] = out[2 * i + 1] = 0;
            ++missing;
            continue;
        }
        const int16_t *f = ring + 2 * (t % ringFrames);
        const float g = i >= 480 ? to : start + (to - start) * (float)i / 480.0f;
        out[2 * i] = mic_soft((float)f[0] / 32768.0f * g);
        out[2 * i + 1] = mic_soft((float)f[1] / 32768.0f * g);
    }
    *from = frames >= 480 ? to : start + (to - start) * (float)frames / 480.0f;
    return missing;
}
#endif
