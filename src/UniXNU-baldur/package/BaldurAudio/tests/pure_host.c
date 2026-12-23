/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The parts without hardware: pure_host acf FILE (prints the profiles, then tries every single-byte damage), pure_host filter,
 * pure_host mic (the way of a recording out of the ring). */
#include "../BaldurAcf.c"
#include "../BaldurAudioFilter.h"
#include "../hal/MicrophoneLevel.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int acf(const char *name)
{
    static uint8_t file[65536], copy[65536];
    FILE *f = fopen(name, "rb");
    if (!f) return 2;
    const size_t size = fread(file, 1, sizeof file, f);
    fclose(f);
    static BaldurAcfList good[2], list;
    for (unsigned c = 0; c < 2; ++c) {
        const int rc = baldur_audio_acf_music(file, size, c, &good[c]);
        if (rc) {printf("channel %u: %d\n", c, rc); return 1;}
        for (uint32_t i = 0; i < good[c].count; ++i) printf("%u %02x %04x\n", c, good[c].reg[i], good[c].value[i]);
    }
    fprintf(stderr, "channel 2: %d, channel 65535: %d\n", baldur_audio_acf_music(file, size, 2, &list), baldur_audio_acf_music(file, size, 65535, &list));
    /* Truncated anywhere, or any byte changed: refused, or still exactly the same values (the byte did not matter). */
    long refused = 0, same = 0, wrong = 0;
    for (size_t n = 0; n < size; ++n)
        for (unsigned c = 0; c < 2; ++c) {
            uint8_t *exact = malloc(n ? n : 1);             /* so that a read past the end is caught */
            memcpy(exact, file, n);
            const int rc = baldur_audio_acf_music(exact, n, c, &list);
            free(exact);
            if (rc) {++refused; if (list.count) ++wrong;} else if (!memcmp(&list, &good[c], sizeof list)) ++same; else ++wrong;
        }
    fprintf(stderr, "truncated: %ld refused, %ld unaffected, %ld WRONG\n", refused, same, wrong);
    long bad = wrong;
    refused = same = wrong = 0;
    for (size_t at = 0; at < size; ++at)
        for (unsigned x = 1; x < 256; ++x) {
            memcpy(copy, file, size); copy[at] ^= (uint8_t)x;
            for (unsigned c = 0; c < 2; ++c) {
                memset(&list, 0, sizeof list);
                const int rc = baldur_audio_acf_music(copy, size, c, &list);
                if (rc) {++refused; if (list.count) ++wrong;}
                else if (list.count == good[c].count && !memcmp(list.reg, good[c].reg, list.count) && !memcmp(list.value, good[c].value, 2 * list.count)) ++same;
                else ++wrong;
            }
        }
    fprintf(stderr, "one byte changed: %ld refused, %ld unaffected, %ld WRONG\n", refused, same, wrong);
    return bad || wrong;
}

static double gain(double hz, int amplitude, int tuned)
{
    BaldurSpeaker h; memset(&h, 0, sizeof h);
    double in = 0, out = 0;
    for (int i = 0; i < 96000; ++i) {
        const int16_t x = (int16_t)lrint(amplitude * sin(2 * M_PI * hz * i / 48000));
        const int16_t y = baldur_speaker(&h, x, tuned);
        if (i >= 48000) {in += (double)x * x; out += (double)y * y;}
    }
    return 10 * log10(out / in);
}

static int filter(void)
{
    int bad = 0;
    const double hz[] = {20, 40, 65, 100, 130, 200, 328, 469, 656, 1031, 1688, 3000, 4688, 5813, 7125, 12000, 20000};
    for (unsigned i = 0; i < sizeof hz / sizeof *hz; ++i) printf("%7.0f Hz %7.2f dB, corrected %7.2f dB\n", hz[i], gain(hz[i], 8000, 0), gain(hz[i], 8000, 1));
    if (fabs(gain(130, 8000, 0) + 3.0) > 0.3 || fabs(gain(1000, 8000, 0)) > 0.05 || gain(40, 8000, 0) > -35) {printf("FAILED: not the filter it should be\n"); bad = 1;}
    for (double f = 20; f < 23000; f *= 1.03) {
        const double more = gain(f, 4000, 1) - gain(f, 4000, 0);
        if (more > 1.3 || more < -12) {printf("FAILED: the correction does %.1f dB at %.0f Hz\n", more, f); bad = 1;}
    }
    for (int tuned = 0; tuned < 2; ++tuned) {
    BaldurSpeaker h; memset(&h, 0, sizeof h);
    /* DC goes away; the worst inputs never pass the limiter's ceiling and never grow. */
    int last = 0; for (int i = 0; i < 48000; ++i) last = baldur_speaker(&h, 32767, tuned);
    if (last) {printf("FAILED: DC %d left\n", last); bad = 1;}
    for (int i = 0; i < 48000; ++i) last = baldur_speaker(&h, 0, tuned);
    if (last) {printf("FAILED: does not settle: %d\n", last); bad = 1;}
    int peak = 0; uint32_t seed = 1; int64_t state = 0;
    for (int kind = 0; kind < 5; ++kind)
        for (int i = 0; i < 480000; ++i) {
            seed = seed * 1664525u + 1013904223u;
            int16_t x = kind == 0 ? (int16_t)(seed >> 16) : kind == 1 ? ((seed >> 16) & 1 ? 32767 : -32768) : kind == 2 ? ((i / 185) & 1 ? 32767 : -32768) :
                        kind == 3 ? ((i / 40) & 1 ? 32767 : -32768) : (int16_t)((i & 1) ? 32767 : -32768);
            const int y = abs(baldur_speaker(&h, x, tuned));
            if (y > peak) peak = y;
            for (int s = 0; s < 2; ++s) {if (llabs(h.pass.stage[s].y1) > state) state = llabs(h.pass.stage[s].y1);}
            for (int s = 0; s < BALDUR_TUNE_STAGES; ++s) {if (llabs(h.tune[s].y1) > state) state = llabs(h.tune[s].y1);}
        }
    printf("worst peak %d (ceiling %d), largest state %lld of %lld\n", peak, BALDUR_LIMIT_TOP, (long long)state, 1ll << 29);
    if (peak > BALDUR_LIMIT_TOP) {printf("FAILED: over the ceiling\n"); bad = 1;}
    if (state >= 1ll << 29) {printf("FAILED: a filter ran into its bound\n"); bad = 1;}
    }
    for (int64_t v = -(1ll << 20); v < (1ll << 20); ++v) {
        const int32_t a = baldur_soft_limit(v), b = baldur_soft_limit(v + 1);
        if (b < a || llabs(a) > llabs(v)) {printf("FAILED: limiter at %lld\n", (long long)v); bad = 1; break;}
    }
    return bad;
}

#define RING 48000u
#define MUST(x) do {if (!(x)) {printf("FAILED: %s (line %d)\n", #x, __LINE__); return 1;}} while (0)
static int mic(void)
{
    /* The level control: evenly in dB, both ways, silent at its lower end and when muted. */
    MUST(fabsf(mic_to_db(0) + 12) < 1e-4f && fabsf(mic_to_db(1) - 36) < 1e-4f && fabsf(mic_to_db(MIC_DEFAULT) - 12) < 1e-4f);
    MUST(mic_to_db(-5) == mic_to_db(0) && mic_to_db(7) == mic_to_db(1) && mic_to_scalar(-90) == 0 && mic_to_scalar(90) == 1);
    for (int i = 0; i <= 1000; ++i) MUST(fabsf(mic_to_scalar(mic_to_db((float)i / 1000)) - (float)i / 1000) < 1e-5f);
    MUST(mic_gain(0, 0) == 0 && mic_gain(1, 1) == 0 && mic_gain(NAN, 0) == 0 && fabsf(mic_gain(MIC_DEFAULT, 0) - 3.981f) < 0.001f);
    /* What is too loud is bent: never over full scale, never falling, odd, unchanged below -3 dBFS. */
    float last = -2;
    for (int i = -80000; i <= 80000; ++i) {
        const float x = (float)i / 1000, y = mic_soft(x);
        MUST(y >= last && fabsf(y) <= 1 && y == -mic_soft(-x) && (fabsf(x) > 0.7f || y == x));
        last = y;
    }
    /* The ring: every frame of it carries its own time. Its size is exact, so that a read past the end is caught. */
    int16_t *ring = malloc(RING * 4);
    float *out = malloc(4096 * 8);
    uint32_t seed = 3;
    long given = 0, silent = 0;
    for (int round = 0; round < 20000; ++round) {
        seed = seed * 1664525u + 1013904223u;
        const uint64_t written = (seed >> 8) % (round & 1 ? 2000u : 400000u), base = round & 2 ? 0x700000000000ull / RING * RING : 0;
        for (uint32_t i = 0; round % 100 == 0 && i < RING; ++i) {ring[2 * i] = (int16_t)(i % 16001 + 1); ring[2 * i + 1] = (int16_t)-(int)(i % 16001 + 1);}
        seed = seed * 1664525u + 1013904223u;
        const uint32_t frames = 1 + (seed >> 8) % 4096;
        seed = seed * 1664525u + 1013904223u;
        const uint64_t w = base + written, back = (seed >> 8) % 60000, t = w > back ? w - back : 0;
        const uint64_t oldest = w > RING - 1024 ? w - (RING - 1024) : 0;
        float now = 1;
        const uint32_t missing = mic_read(ring, RING, w, t, out, frames, &now, 1);
        uint32_t zeros = 0;
        for (uint32_t i = 0; i < frames; ++i) {
            const uint64_t at = t + i;
            const float want = at >= w || at < oldest ? 0 : (float)(at % RING % 16001 + 1) / 32768;
            MUST(out[2 * i] == want && out[2 * i + 1] == -want);
            if (want == 0) ++zeros;
        }
        MUST(zeros == missing && now == 1);
        given += frames - missing; silent += missing;
    }
    /* A change of the level takes 10 ms, over several short reads, too, and makes no step. */
    for (uint32_t i = 0; i < RING; ++i) ring[2 * i] = ring[2 * i + 1] = 8000;
    float now = 0, before = 0;
    for (int k = 0; k < 20; ++k) {
        MUST(!mic_read(ring, RING, 40000, 1000 + 64 * (uint64_t)k, out, 64, &now, 1));
        for (int i = 0; i < 64; ++i) {MUST(out[2 * i] >= before && out[2 * i] - before < 0.002f); before = out[2 * i];}
    }
    MUST(now > 0.9f);
    MUST(mic_read(ring, RING, 40000, 1000, out, 480, &now, 0) == 0 && now == 0);
    free(ring); free(out);
    printf("microphone level and ring: %ld frames compared, %ld silent ones: ok\n", given, silent);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "mic")) return mic();
    if (argc > 2 && !strcmp(argv[1], "acf")) return acf(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "filter")) return filter();
    return 2;
}
