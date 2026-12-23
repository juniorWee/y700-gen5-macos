/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A model of the two AW88461 as far as BaldurAudioAmp.c uses them, for the tests: registers with their reset values, the reset pin, the
 * status bits that follow the I2S clock and the power bits. Every register write checks the rules that protect the speakers. Included
 * after BaldurAudioAmp.c (it uses its register names). */
#ifndef CHIP_MODEL_H
#define CHIP_MODEL_H
#include <stdio.h>
#include <string.h>

typedef struct {
    uint16_t reg[256];
    int powered;                        /* reset pin high */
    uint16_t trouble;                   /* extra status bits */
    int lockNeedsDivider;
} Chip;
static Chip chip[2];
static int clockRuns, verbose, mayPlay, failAt, failFor, failAmp, stuck[2] = {-1, -1};
static unsigned failTime = 300;                 /* microseconds until a failed transfer is given up: 300 no acknowledge, 60000 a hung bus */
static long transfers, broken, statusReads, lastFailure;
static uint16_t latched[2];               /* events that are over: only the latched register shows them, once */
static BaldurAcfList truth[2];

static void complain(const char *what, int i)
{
    printf("RULE BROKEN: %s (amp %d, transfer %ld, fail at %d for %d)\n", what, i, transfers, failAt, failFor);
    ++broken;
}

static int audible(const Chip *c) {return c->powered && !(c->reg[SYSCTRL] & IDLE_BITS);}

static void powerOnReset(Chip *c)
{
    memset(c->reg, 0, sizeof c->reg);
    c->reg[ID] = CHIP; c->reg[SYSCTRL] = 0xc303; c->reg[SYSCTRL2] = 0xc000; c->reg[0x06] = 0x04e8; c->reg[0x07] = 0x0010; c->reg[0x08] = 0x4560;
}

static uint16_t status(const Chip *c)
{
    uint16_t s = c->trouble;
    const int locked = clockRuns && (!c->lockNeedsDivider || !(c->reg[DBGCTRL] & CCO_MUX));
    if (!(c->reg[SYSCTRL] & PWDN) && locked) s |= ST_CLOCK;
    if (!(c->reg[SYSCTRL] & (PWDN | AMPPD)) && locked) s |= 0x0200;
    return s;
}

static void rules(int i)
{
    const Chip *c = &chip[i];
    if (c->reg[SYSCTRL] & I2STXEN) complain("feedback line driven", i);
    if (!audible(c)) return;
    if (!mayPlay) complain("audible outside the unmute", i);
    if ((c->reg[SYSCTRL2] & VOL_MUTE) < LOUDEST) complain("louder than the clamp", i);
    if (c->reg[SYSCTRL2] & VOL_ADD) complain("extra gain", i);
    if (!(c->reg[SYSCTRL] & BOP_EN)) complain("brown-out protection off", i);
    if (c->trouble & ST_FAULT) complain("unmuted into a fault", i);
    for (uint32_t k = 0; k < truth[i].count; ++k) {
        const uint8_t r = truth[i].reg[k];
        if (r != SYSCTRL && r != SYSCTRL2 && r != SYSINTM && c->reg[r] != truth[i].value[k]) {complain("not the tablet's configuration", i); break;}
    }
}

int baldur_audio_i2c_open(void) {return 0;}
int baldur_audio_i2c(uint8_t address, const uint8_t *w, unsigned nw, uint8_t *r, unsigned nr)
{
    const int i = address == 0x34 ? 0 : address == 0x37 ? 1 : -1;
    ++transfers;
    if (i < 0) {complain("unknown address", -1); return -5;}
    Chip *c = &chip[i];
    if (!c->powered) {IODelay(300); return -5;}
    if (failAt && transfers >= failAt && transfers < (long)failAt + failFor && (failAmp < 0 || failAmp == i)) {
        lastFailure = transfers;
        for (unsigned us = 0; us < failTime; us += 100) IODelay(100);
        return failTime > 1000 ? -110 : -5;
    }
    IODelay(nr ? 125 : 100);                    /* 400 kHz */
    if (nr) {
        uint16_t v = w[0] == SYSST ? status(c) : c->reg[w[0]];
        if (w[0] == SYSINT) {v = c->trouble | latched[i]; latched[i] = 0;}
        if (w[0] == SYSST) ++statusReads;
        r[0] = (uint8_t)(v >> 8); r[1] = (uint8_t)v;
        return 0;
    }
    if (nw != 3) {complain("odd write", i); return -5;}
    const uint16_t v = (uint16_t)(w[1] << 8 | w[2]);
    if (w[0] == ID) {
        if (v == SOFT_RESET) powerOnReset(c); else complain("wrote the id register", i);
        return 0;
    }
    if (!baldur_audio_acf_writable(w[0])) complain("wrote a register nobody may write", i);
    if (w[0] != stuck[i]) c->reg[w[0]] = v;
    rules(i);
    return 0;
}
bool baldur_audio_pin(unsigned pin, unsigned function, unsigned pull, unsigned ma, int out)
{
    (void)pull; (void)ma;
    const int i = pin == 114 ? 0 : pin == 71 ? 1 : -1;
#ifdef CHIP_OTHER_PINS
    if (i < 0) return CHIP_OTHER_PINS(pin, function, pull, ma, out);
#endif
    if (i < 0 || function || out < 0) {complain("unexpected pin", i); return false;}
    if (out && !chip[i].powered) powerOnReset(&chip[i]);
    chip[i].powered = out;
    return true;
}
bool baldur_audio_pin_read(unsigned pin, uint32_t *control, uint32_t *io)
{
    (void)pin;
    *control = 1;
    *io = 0;
#ifdef CHIP_OTHER_PINS
    if (pin == 161) sim_codec_pin_read(control, io);
#endif
    return true;
}
#endif
