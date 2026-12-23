/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fuller sound from two small speakers, for the audio server's plug-in. Our own code out of textbook parts; it aims at what the vendor's Android
 * sound chain does to these speakers (which is closed, made for Android and not here), and is not Dolby and does not decode Dolby formats.
 *
 *   what both speakers share (mid) and what differs (side)
 *     side: a canceller for the sound that reaches the far ear. The stage gets wider than the tablet; what is in the middle stays as it is
 *     mid:  bass the speakers cannot make (35 to 160 Hz) returns as its harmonics, from which the ear completes the missing note
 *     mid:  voices (1 to 4 kHz) come forward while the middle is louder than the sides; film only
 *   louder by 5 dB
 *   the vendor's measured correction for these speakers (SpeakerTuning.h, private; without it the driver has none either)
 *   three bands, each held back alone when it gets loud: a bass note does not duck the voice
 *   a limiter that looks 2 ms ahead: nothing leaves above -1.2 dBFS
 *
 * No memory is allocated, nothing blocks. One SpeakerEffect per IO thread. Plain C and no hardware: tests/effect_host.c runs this file. */
#ifndef SPEAKER_EFFECT_H
#define SPEAKER_EFFECT_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#if __has_include("SpeakerTuning.h")
#include "SpeakerTuning.h"
#else
#define BALDUR_TUNE_STAGES 1
#define BALDUR_TUNE_FILTERS {{1 << 30, 0, 0, 0, 0}}
#endif

/* ShengAudioControl::effects_mode, set by the driver. 0 and 1 (driver's correction off, on) pass through here untouched. */
enum {SpeakerRaw = 0, SpeakerCorrected = 1, SpeakerMusic = 2, SpeakerFilm = 3};

#define FX_RATE 48000.0
#define FX_AHEAD 96                                     /* 2 ms */
#define FX_ECHO 8
#define FX_CEILING 0.87                                 /* -1.2 dBFS */
#define FX_FADE 960                                     /* 20 ms out, 20 ms in, when the mode changes */

typedef double fx2 __attribute__((ext_vector_type(2))); /* left, right */
typedef struct {double b0, b1, b2, a1, a2;} FxCurve;
typedef struct {double z1, z2;} FxOne;
typedef struct {fx2 z1, z2;} FxTwo;

static inline double fx_one(FxOne *s, const FxCurve *c, double x)
{
    const double y = c->b0 * x + s->z1;
    s->z1 = c->b1 * x - c->a1 * y + s->z2;
    s->z2 = c->b2 * x - c->a2 * y;
    return y;
}
static inline fx2 fx_two(FxTwo *s, const FxCurve *c, fx2 x)
{
    const fx2 y = c->b0 * x + s->z1;
    s->z1 = c->b1 * x - c->a1 * y + s->z2;
    s->z2 = c->b2 * x - c->a2 * y;
    return y;
}

/* R. Bristow-Johnson's Audio EQ Cookbook. */
static inline FxCurve fx_curve(char kind, double hz, double q)
{
    const double w = 2 * M_PI * hz / FX_RATE, c = cos(w), alpha = sin(w) / (2 * q), n = 1 + alpha;
    FxCurve f = {0, 0, 0, -2 * c / n, (1 - alpha) / n};
    if (kind == 'l') f.b0 = f.b2 = (1 - c) / 2 / n, f.b1 = (1 - c) / n;
    else if (kind == 'h') f.b0 = f.b2 = (1 + c) / 2 / n, f.b1 = -(1 + c) / n;
    else if (kind == 'b') f.b0 = alpha / n, f.b2 = -alpha / n;               /* band, 1 at its middle */
    else f.b0 = (1 - alpha) / n, f.b1 = -2 * c / n, f.b2 = 1;                /* 'a': all-pass, the phase of a crossover */
    return f;
}
static inline double fx_pole(double ms) {return exp(-1000 / (ms * FX_RATE));}
static inline double fx_db(double db) {return pow(10, db / 20);}

typedef struct {
    /* What the mode decides. */
    unsigned mode;
    double width, bass, voice, boost;
    /* Fixed curves. */
    FxCurve sideHigh, bassLow, bassHigh, noteHigh, noteLow, voiceBand, floor, cut1Low, cut1High, cut1Turn, cut2Low, cut2High, tune[BALDUR_TUNE_STAGES];
    double shadow, rise, fall, slow, bandRise, bandFall, limitFall;
    /* What was heard so far. */
    FxOne side, bassIn[3], note[3], voiceIn;
    FxTwo tuned[BALDUR_TUNE_STAGES], under, low[2], rest[2], turn, middle[2], high[2];
    double echo[FX_ECHO], shade, envelope, mid2, side2, band[3], held;
    fx2 line[FX_AHEAD];
    double need[FX_AHEAD], smooth[FX_AHEAD], sum;
    unsigned at, echoAt;
    /* Changing the mode. */
    unsigned wanted, fade;
    double least;                                       /* deepest gain of the limiter since it was last read, for the log */
} SpeakerEffect;

static inline void fx_mode(SpeakerEffect *e, unsigned mode)
{
    static const double kButter = M_SQRT1_2;
    memset(e, 0, sizeof *e);
    e->mode = e->wanted = mode;
    const int film = mode == SpeakerFilm;
    e->width = film ? 0.34 : 0.18;                      /* 6 dB and 3 dB more of what differs, below 1 kHz */
    e->bass = film ? 1.1 : 0.9;
    e->voice = film ? 0.41 : 0;                         /* 3 dB */
    e->boost = fx_db(5);
    e->sideHigh = fx_curve('h', 250, kButter);
    e->bassLow = fx_curve('l', 160, kButter);
    e->bassHigh = fx_curve('h', 35, kButter);
    e->noteHigh = fx_curve('h', 110, kButter);
    e->noteLow = fx_curve('l', 480, kButter);
    e->voiceBand = fx_curve('b', 2100, 0.75);
    e->floor = fx_curve('h', 100, kButter);
    e->cut1Low = fx_curve('l', 190, kButter), e->cut1High = fx_curve('h', 190, kButter);
    e->cut2Low = fx_curve('l', 1950, kButter), e->cut2High = fx_curve('h', 1950, kButter);
    e->cut1Turn = fx_curve('a', 1950, kButter);         /* what the second crossover does to the phase of the two upper bands */
    static const int64_t tune[BALDUR_TUNE_STAGES][5] = BALDUR_TUNE_FILTERS;
    for (unsigned i = 0; i < BALDUR_TUNE_STAGES; ++i) {
        const double one = 1 << 30;
        e->tune[i] = (FxCurve){tune[i][0] / one, tune[i][1] / one, tune[i][2] / one, tune[i][3] / one, tune[i][4] / one};
    }
    e->shadow = 1 - exp(-2 * M_PI * 5000 / FX_RATE);
    e->rise = fx_pole(1.5), e->fall = fx_pole(60), e->slow = fx_pole(150);
    e->bandRise = fx_pole(6), e->bandFall = fx_pole(140), e->limitFall = fx_pole(90);
    e->held = 1, e->sum = FX_AHEAD, e->least = 1;
    for (unsigned i = 0; i < FX_AHEAD; ++i) e->need[i] = e->smooth[i] = 1;
}

/* The gain of a band whose level (a smoothed peak) is given: untouched up to the threshold, then a quarter of what comes on top. */
static inline double fx_band(double *level, fx2 x, double threshold, double rise, double fall)
{
    const double now = fmax(fabs(x.x), fabs(x.y));
    *level = now + (*level - now) * (now > *level ? rise : fall);
    return *level <= threshold ? 1 : sqrt(sqrt(threshold / *level) * threshold / *level);
}

static inline fx2 fx_frame(SpeakerEffect *e, fx2 in)
{
    double mid = (in.x + in.y) / 2, side = (in.x - in.y) / 2;

    /* Side: with a head between the ears each speaker is heard by the far ear 5 samples later and duller. Playing the opposite of that, and the
     * opposite of what the opposite does in turn, is one loop on the side alone. */
    const double before = e->echo[(e->echoAt - 5) & (FX_ECHO - 1)];
    e->shade += (before - e->shade) * e->shadow;
    const double part = fx_one(&e->side, &e->sideHigh, side), loop = part + e->width * e->shade;
    e->echo[e->echoAt++ & (FX_ECHO - 1)] = loop;
    side += loop + e->width * e->shade - part;

    /* Bass: the note's shape without its size gives clean second, third and fourth harmonics (Chebyshev), which get the size back. */
    double low = fx_one(&e->bassIn[0], &e->bassHigh, mid);
    low = fx_one(&e->bassIn[2], &e->bassLow, fx_one(&e->bassIn[1], &e->bassLow, low));
    const double size = fabs(low);
    e->envelope = size + (e->envelope - size) * (size > e->envelope ? e->rise : e->fall);
    const double c = e->envelope > 1e-7 ? fmax(-1, fmin(1, low / e->envelope)) : 0, cc = c * c;
    double notes = e->envelope * (0.80 * (2 * cc - 1) + 0.35 * c * (4 * cc - 3) + 0.25 * (8 * cc * (cc - 1) + 1));
    if (e->envelope <= 1e-7) notes = 0;
    notes = fx_one(&e->note[2], &e->noteLow, fx_one(&e->note[1], &e->noteHigh, fx_one(&e->note[0], &e->noteHigh, notes)));

    /* Voice: only as far as the middle is louder than the sides. */
    if (e->voice > 0) {
        const double speech = fx_one(&e->voiceIn, &e->voiceBand, mid);
        e->mid2 = mid * mid + (e->mid2 - mid * mid) * e->slow;
        e->side2 = side * side + (e->side2 - side * side) * e->slow;
        const double more = e->mid2 > 1e-12 ? fmax(0, 1 - 2 * e->side2 / e->mid2) : 0;
        mid += e->voice * more * speech;
    }
    mid += e->bass * notes;

    /* What lies under the speakers' range (the driver cuts it at 130 Hz in any case) must not make the limiter work. */
    fx2 x = fx_two(&e->under, &e->floor, (fx2){mid + side, mid - side} * e->boost);
    for (unsigned i = 0; i < BALDUR_TUNE_STAGES; ++i) x = fx_two(&e->tuned[i], &e->tune[i], x);

    /* Three bands (Linkwitz-Riley, 24 dB an octave), together flat again. */
    const fx2 bottom = fx_two(&e->turn, &e->cut1Turn, fx_two(&e->low[1], &e->cut1Low, fx_two(&e->low[0], &e->cut1Low, x)));
    const fx2 rest = fx_two(&e->rest[1], &e->cut1High, fx_two(&e->rest[0], &e->cut1High, x));
    const fx2 middle = fx_two(&e->middle[1], &e->cut2Low, fx_two(&e->middle[0], &e->cut2Low, rest));
    const fx2 top = fx_two(&e->high[1], &e->cut2High, fx_two(&e->high[0], &e->cut2High, rest));
    x = bottom * fx_band(&e->band[0], bottom, 0.50, e->bandRise, e->bandFall) + middle * fx_band(&e->band[1], middle, 0.50, e->bandRise, e->bandFall) +
        top * fx_band(&e->band[2], top, 0.40, e->bandRise, e->bandFall);

    /* Limiter: the gain each frame needs, the least of the next 2 ms, averaged over 2 ms. So the full gain is there when the peak comes out. */
    const double peak = fmax(fabs(x.x), fabs(x.y)), needs = peak > FX_CEILING ? FX_CEILING / peak : 1;
    const unsigned at = e->at;
    e->need[at] = needs;
    double least = 1;
    for (unsigned i = 0; i < FX_AHEAD; ++i) least = fmin(least, e->need[i]);
    e->held = least < e->held ? least : least + (e->held - least) * e->limitFall;
    e->sum += e->held - e->smooth[at];
    e->smooth[at] = e->held;
    e->line[at] = x;
    e->at = at + 1 == FX_AHEAD ? 0 : at + 1;
    const fx2 out = e->line[e->at];                     /* 95 frames old: every gain in the average has seen it */
    if (!e->at) {                                       /* the running sum starts anew, so that rounding does not add up */
        e->sum = 0;
        for (unsigned i = 0; i < FX_AHEAD; ++i) e->sum += e->smooth[i];
    }
    const double gain = fmin(1, e->sum / FX_AHEAD);
    if (gain < e->least) e->least = gain;
    return out * gain;
}

/* frames of left, right, left ... from in to out (may be the same). Returns whether the speakers' correction is in it. */
static inline int speaker_effect(SpeakerEffect *e, unsigned mode, const float *in, float *out, unsigned frames)
{
    if (mode > SpeakerFilm) mode = SpeakerCorrected;
    if (!e->least) fx_mode(e, mode);                    /* first use: no fade */
    e->wanted = mode;
    for (unsigned i = 0; i < frames; ++i) {
        const fx2 dry = {isfinite(in[2 * i]) ? in[2 * i] : 0, isfinite(in[2 * i + 1]) ? in[2 * i + 1] : 0};
        fx2 x = e->mode >= SpeakerMusic ? fx_frame(e, dry) : dry;
        double level = 1;
        if (e->mode != e->wanted) {                     /* going down */
            level = 1 - (double)++e->fade / FX_FADE;
            if (e->fade >= FX_FADE) {
                fx_mode(e, e->wanted);
                e->fade = FX_FADE;
                level = 0;
            }
        } else if (e->fade) {                           /* coming up; the counter runs down */
            level = 1 - (double)--e->fade / FX_FADE;
        }
        out[2 * i] = (float)(x.x * level), out[2 * i + 1] = (float)(x.y * level);
    }
    return e->mode >= SpeakerMusic;
}
#endif
