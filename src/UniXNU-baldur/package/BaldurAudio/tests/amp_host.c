/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Runs BaldurAudioAmp.c against a model of the two AW88461: amp_host FILE (the tablet's aw882xx_acf.bin). After every register write the
 * model checks the rules that protect the speakers; then the whole sequence is repeated with a bus failure injected at every transfer. */
#include "../BaldurAudioAmp.c"
#include "../BaldurAcf.c"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

volatile int32_t native_audio_stats[16];
volatile uint32_t native_audio_amps[6][4];

#include "chip_model.h"

void IOSleep(unsigned ms) {(void)ms;}
void IODelay(unsigned us) {(void)us;}
void IOLog(const char *format, ...)
{
    if (!verbose) return;
    va_list a; va_start(a, format); vprintf(format, a); va_end(a);
}

static uint8_t *file; static size_t size;
static void fresh(void)
{
    memset(gAmp, 0, sizeof gAmp); gPresent = 0; memset(gResetMine, 0, sizeof gResetMine);
    memset(chip, 0, sizeof chip);
    clockRuns = 0; mayPlay = 0; transfers = 0; failAt = 0; failFor = 0; failAmp = -1; stuck[0] = stuck[1] = -1;
}
static void silent(const char *when)
{
    for (int i = 0; i < 2; ++i)
        if (chip[i].powered && (chip[i].reg[SYSCTRL] & IDLE_BITS) != IDLE_BITS && gPresent) complain(when, i);
}
/* What BaldurAudio.cpp does with the amplifiers. Returns 1 when sound would have played. */
static int run(unsigned quieter)
{
    int played = 0;
    baldur_audio_amp_probe();
    const unsigned usable = baldur_audio_amp_profile(file, size, quieter);
    const unsigned loaded = usable == 3 ? baldur_audio_amp_power(BaAmpLoad) : 0;
    silent("not idle after the load");
    for (int round = 0; loaded == 3 && round < 2; ++round) {
        clockRuns = 1;
        const unsigned on = baldur_audio_amp_power(BaAmpOn);
        unsigned loud = 0;
        if (on == 3 && !baldur_audio_amp_check()) {
            mayPlay = 1;
            loud = baldur_audio_amp_power(BaAmpUnmute);
            if (loud == 3 && !baldur_audio_amp_check()) {
                played = 1;
                for (int i = 0; i < 2; ++i) if (!audible(&chip[i])) complain("should play", i);
                baldur_audio_amp_note();
                for (int k = 0; k < 3 && !(baldur_audio_amp_check()); ++k) {}
            }
        }
        baldur_audio_amp_power(BaAmpDown);
        mayPlay = 0;
        silent("not down");
        clockRuns = 0;
        if (on != 3 || loud != 3) break;
    }
    return played;
}

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!f) {printf("usage: amp_host aw882xx_acf.bin\n"); return 2;}
    file = malloc(65536); size = fread(file, 1, 65536, f); fclose(f);
    for (unsigned i = 0; i < 2; ++i) if (baldur_audio_acf_music(file, size, i, &truth[i])) {printf("parameter file refused\n"); return 1;}

    fresh(); verbose = 1;
    if (!run(0)) {printf("FAILED: the normal run is silent\n"); return 1;}
    verbose = 0;
    const long total = transfers;
    const unsigned level = gAmp[0].level;
    printf("normal run: %ld transfers, level %u\n", total, level);

    /* The clamp, whatever is asked for. */
    const unsigned ask[] = {0, 1, 6, 12, 20, 40, 60, 61, 1000, 0xffffffffu};
    for (unsigned k = 0; k < sizeof ask / sizeof *ask; ++k) {
        fresh();
        if (!run(ask[k])) {printf("FAILED: silent at %u dB\n", ask[k]); return 1;}
        printf("asked %u dB under Android -> attenuation %u and %u (%.1f dB under)\n", ask[k], gAmp[0].level, gAmp[1].level, (gAmp[0].level - 11) * 0.0940625);
        if (gAmp[0].level < LOUDEST || gAmp[1].level < LOUDEST) {printf("FAILED: clamp\n"); return 1;}
    }

    long played = 0, runs = 0;
    for (int amp = -1; amp < 2; ++amp)
        for (int length = 1; length <= 3; ++length)
            for (long at = 1; at <= total; ++at) {
                fresh(); failAt = (int)at; failFor = length == 3 ? 1000000 : length; failAmp = amp;
                played += run(0); ++runs;
            }
    printf("bus failures: %ld runs, sound in %ld of them, rules broken %ld\n", runs, played, broken);

    /* A register that does not take its value; a protection that trips at any point; a lock that needs the divider; no clock. */
    for (int amp = 0; amp < 2; ++amp)
        for (uint32_t k = 0; k < truth[amp].count; ++k) {
            fresh(); stuck[amp] = truth[amp].reg[k];
            const int sound = run(0);
            Chip reset; powerOnReset(&reset);
            uint16_t want = truth[amp].reg[k] == SYSINTM ? 0xffff : truth[amp].value[k];
            if (sound && reset.reg[truth[amp].reg[k]] != want) {printf("FAILED: played with register %#x wrong\n", truth[amp].reg[k]); ++broken;}
        }
    for (int bit = 0; bit < 16; ++bit) {
        fresh(); baldur_audio_amp_probe(); fresh();
        chip[0].trouble = chip[1].trouble = 0;
        gPresent = 0;
        baldur_audio_amp_probe(); baldur_audio_amp_profile(file, size, 0); baldur_audio_amp_power(BaAmpLoad); clockRuns = 1;
        if (baldur_audio_amp_power(BaAmpOn) != 3) {printf("FAILED: not on\n"); return 1;}
        mayPlay = 1; baldur_audio_amp_power(BaAmpUnmute);
        chip[1].trouble = (uint16_t)(1u << bit);
        const unsigned bad = baldur_audio_amp_check();
        if (!!(bad & BA_AMP_FAULTS) != !!((1u << bit) & ST_FAULT)) {printf("FAILED: status bit %d -> %#x\n", bit, bad); ++broken;}
        baldur_audio_amp_power(BaAmpDown); mayPlay = 0; silent("not down after a fault");
    }
    fresh(); baldur_audio_amp_probe(); baldur_audio_amp_profile(file, size, 0); baldur_audio_amp_power(BaAmpLoad);
    if (baldur_audio_amp_power(BaAmpOn) != 0) {printf("FAILED: on without a clock\n"); ++broken;}
    silent("not off without a clock");
    clockRuns = 1; chip[0].lockNeedsDivider = 0;
    if (baldur_audio_amp_power(BaAmpOn) != 3) {printf("FAILED: not on after the clock came\n"); ++broken;}
    clockRuns = 0;
    if (baldur_audio_amp_check() != (BA_AMP_CLOCK(0) | BA_AMP_CLOCK(1))) {printf("FAILED: lost clock not seen\n"); ++broken;}
    baldur_audio_amp_power(BaAmpDown); silent("not down after the clock went");
    printf(broken ? "FAILED: %ld\n" : "ok: every rule held\n", broken);
    return broken != 0;
}
