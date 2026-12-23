/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test of hal/SpeakerEffect.h: what it does to tones, noise and the worst inputs, and what it costs. */
#include "../hal/SpeakerEffect.h"
#include "../BaldurAudioFilter.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* The vendor's correction (SpeakerTuning.h, private) also takes from the fifth harmonic. */
#if __has_include("SpeakerTuning.h")
#define FIFTH 0.1
#else
#define FIFTH 0.15
#endif

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)
enum {N = 48000 * 3};
static float in[2 * N], out[2 * N];
static SpeakerEffect fx;
static double decibel(double x) {return 20 * log10(x + 1e-12);}
static void run(unsigned mode)
{
    memset(&fx, 0, sizeof fx);
    for (unsigned at = 0, n = 1; at < N; at += n, n = n % 1021 + 97) speaker_effect(&fx, mode, in + 2 * at, out + 2 * at, n > N - at ? N - at : n);
}
/* How much of one frequency is in one channel of the last second. */
static double part(const float *x, int channel, double hz)
{
    double re = 0, im = 0;
    for (int i = N - 48000; i < N; ++i) re += x[2 * i + channel] * cos(2 * M_PI * hz * i / 48000), im += x[2 * i + channel] * sin(2 * M_PI * hz * i / 48000);
    return 2 * sqrt(re * re + im * im) / 48000;
}
static void tone(double hz, double left, double right)
{
    for (int i = 0; i < N; ++i) {const double s = sin(2 * M_PI * hz * i / 48000); in[2 * i] = (float)(left * s), in[2 * i + 1] = (float)(right * s);}
}
static double noise(uint32_t *seed) {*seed = *seed * 1664525u + 1013904223u; return (int32_t)*seed / 2147483648.0;}
/* Loudness as the ear weighs it, roughly (ITU-R BS.1770: a shelf of 4 dB above 1.7 kHz, nothing below 60 Hz), behind the driver's high-pass. */
static double loud(const float *x)
{
    BaldurSpeaker s[2] = {0};
    static const FxCurve shelf = {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585}, cut = {1, -2, 1, -1.99004745483398, 0.99007225036621};
    FxOne a[2] = {0}, b[2] = {0};
    double sum = 0;
    for (int i = 0; i < N; ++i) for (int c = 0; c < 2; ++c) {
        const float v = x[2 * i + c];
        const double y = fx_one(&b[c], &cut, fx_one(&a[c], &shelf, baldur_speaker(&s[c], (int16_t)lrintf(fmaxf(-1, fminf(1, v)) * 32767), 0) / 32768.0));
        if (i > 48000) sum += y * y;
    }
    return 10 * log10(sum / (N - 48000) + 1e-12);
}
/* Something like music: pink noise with a beat, mostly in the middle, and bass notes. */
static void music(double top)
{
    uint32_t seed = 7;
    double p[3][3] = {{0}}, most = 0;
    for (int i = 0; i < N; ++i) {
        double v[3];
        for (int k = 0; k < 3; ++k) {
            const double w = noise(&seed);
            p[k][0] = 0.99765 * p[k][0] + w * 0.0990460, p[k][1] = 0.96300 * p[k][1] + w * 0.2965164, p[k][2] = 0.57000 * p[k][2] + w * 1.0526913;
            v[k] = p[k][0] + p[k][1] + p[k][2] + w * 0.1848;
        }
        const double beat = 0.25 + exp(-(i % 24000) / 3000.0), note = 2 * sin(2 * M_PI * 55 * i / 48000.0) * exp(-(i % 24000) / 9000.0);
        in[2 * i] = (float)((v[0] + 0.5 * v[1]) * beat + note), in[2 * i + 1] = (float)((v[0] + 0.5 * v[2]) * beat + note);
        most = fmax(most, fmax(fabs(in[2 * i]), fabs(in[2 * i + 1])));
    }
    for (int i = 0; i < 2 * N; ++i) in[i] *= (float)(top / most);
}

int main(void)
{
    /* Off: not a bit changes. Silence stays silence. */
    music(1);
    for (unsigned mode = 0; mode < 2; ++mode) {run(mode); CHECK(!memcmp(in, out, sizeof in));}
    memset(in, 0, sizeof in);
    for (unsigned mode = 2; mode < 4; ++mode) {run(mode); for (int i = 0; i < 2 * N; ++i) if (out[i]) {CHECK(!"silence"); break;}}

    puts("quiet tones, what comes out against what goes in (dB)\n       Hz   music: middle  side     film: middle  side");
    const double hz[] = {60, 90, 130, 200, 330, 470, 700, 1000, 1500, 2200, 3000, 4700, 5900, 8000, 12000, 16000};
    for (unsigned k = 0; k < sizeof hz / sizeof *hz; ++k) {
        double g[4]; int n = 0;
        for (unsigned mode = 2; mode < 4; ++mode) for (int side = 0; side < 2; ++side) {
            tone(hz[k], 0.02, side ? -0.02 : 0.02), run(mode);
            g[n++] = decibel(part(out, 0, hz[k]) / 0.02);
            if (!side) for (int i = 0; i < N; ++i) if (out[2 * i] != out[2 * i + 1]) {CHECK(!"the middle stays in the middle"); break;}
        }
        printf("%9.0f %14.1f %6.1f %16.1f %6.1f\n", hz[k], g[0], g[1], g[2], g[3]);
        CHECK((hz[k] < 100 || g[0] > -8) && g[0] < 9 && g[2] < 11 && g[1] < 13 && g[3] < 15);
    }
    /* A note the speakers cannot play comes back as harmonics, at a size that follows it. */
    double before = 0;
    for (double size = 0.01; size < 0.5; size *= 4) {
        tone(55, size, size), run(SpeakerMusic);
        printf("55 Hz at %5.1f dB: 110 Hz %6.1f, 165 Hz %6.1f, 220 Hz %6.1f, 275 Hz %6.1f dB\n", decibel(size), decibel(part(out, 0, 110)), decibel(part(out, 0, 165)), decibel(part(out, 0, 220)), decibel(part(out, 0, 275)));
        CHECK(part(out, 0, 110) > 0.3 * size && part(out, 0, 110) > before && part(out, 0, 275) < FIFTH * part(out, 0, 110));
        before = part(out, 0, 110);
    }

    /* Loudness against the plain way with the driver's correction, for a loud and a quiet piece. */
    for (double top = 1; top > 0.05; top /= 8) {
        music(top);
        const double plain = loud(in);
        run(SpeakerMusic); const double m = loud(out); const double least = fx.least;
        run(SpeakerFilm); const double f = loud(out);
        printf("music with peaks at %5.1f dB: as it is %.1f, music %+.1f, film %+.1f dB; limiter took %.1f dB at most\n", decibel(top), plain, m - plain, f - plain, -decibel(least));
        CHECK(m - plain > -4 && m - plain < 8);
    }

    /* The worst inputs: never above the ceiling, never endless, and quiet again afterwards. */
    for (unsigned mode = 2; mode < 4; ++mode) for (int kind = 0; kind < 6; ++kind) {
        uint32_t seed = 3;
        for (int i = 0; i < N; ++i) {
            const double v = kind == 0 ? noise(&seed) * 4 : kind == 1 ? ((i / 200) & 1 ? 1 : -1) : kind == 2 ? (i % 48000 ? 0 : 8) : kind == 3 ? 1 :
                             kind == 4 ? (i & 1 ? 1 : -1) : (i % 1000 ? 0.5 * sin(i * 0.3) : NAN);
            in[2 * i] = (float)(i > N - 24000 ? 0 : v), in[2 * i + 1] = (float)(i > N - 24000 ? 0 : kind & 1 ? -v : v);
        }
        run(mode);
        double most = 0;
        for (int i = 0; i < 2 * N; ++i) {if (!isfinite(out[i])) {CHECK(!"finite"); break;} most = fmax(most, fabs(out[i]));}
        CHECK(most <= FX_CEILING + 1e-6);
        CHECK(fabs(out[2 * N - 2]) < 1e-4);
    }
    /* Changing the mode in the middle of a tone: no jump bigger than the tone's own steps. */
    tone(500, 0.2, 0.2);
    memset(&fx, 0, sizeof fx);
    double step = 0;
    int shaped = 0;
    for (unsigned at = 0, k = 0; at < N; at += 480, ++k) shaped += speaker_effect(&fx, (k / 7) % 4, in + 2 * at, out + 2 * at, 480);
    for (int i = 1; i < N; ++i) step = fmax(step, fabs(out[2 * i] - out[2 * i - 2]));
    printf("changing modes: largest step %.4f, corrected here in %d of %d writes\n", step, shaped, N / 480);
    CHECK(step < 0.2 * 2 * M_PI * 500 / 48000 * 2.2 && shaped);

    music(1);
    const clock_t from = clock();
    run(SpeakerFilm);
    printf("cost: %.1f ms for each second of sound\n", 1000.0 * (clock() - from) / CLOCKS_PER_SEC / (N / 48000));
    puts(bad ? "FAILED" : "effect: all passed");
    return bad;
}
