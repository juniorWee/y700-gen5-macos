/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A model of what BaldurAudioMicHw.c programs: the codec's reset pin and supplies, the LPASS pins and macros, SoundWire master 2 with the
 * codec on it. The microphones deliver only when every link of the chain is set as it has to be; an LPASS register touched without its
 * clock, a shared setting that is not put back and a converter that runs when nobody records break a rule. */
#include "../BaldurAudioMicHw.c"
#include "stream_sim.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

struct sim_codec sim_codec;                     /* faults and what the scenarios ask about */

static uint32_t pin161[1024], lpi[BA_LPI_PINS_BYTES / 4], va[BA_MACRO_BYTES / 4], tx[BA_MACRO_BYTES / 4], sw[BA_SOUNDWIRE_BYTES / 4];
static uint32_t lpiBefore[BA_LPI_PINS_BYTES / 4], vaBefore[8], txBefore[8];
static uint8_t reg[0x4000];
static uint32_t answers[32], answerHead, answerCount, waiting, pendingBank;
static uint64_t linkAt, switchAt, runsSince[2], highAt;
static int powered, bootDone;
static const uint16_t kVa[7] = {0x000, 0x004, 0x080, 0x0d0, 0x0d4, 0x0d8, 0x008}, kTx[4] = {0x090, 0x000, 0x004, 0x008};
#define W(base, at) (base)[(at) / 4]
#define MS 24000u

static void boot(void)
{
    if (bootDone) return;
    bootDone = 1;
    for (unsigned i = 0; i < 16; ++i) W(lpi, 0x1000 * i) = 0x201 + i * 0x40;            /* whatever the boot loader and the DSP left */
    W(va, 0x0d0) = 0x22; W(va, 0x0d4) = 0x11; W(va, 0x004) = 0; W(tx, 0x004) = 0; W(tx, 0x090) = 0x10;
    memcpy(lpiBefore, lpi, sizeof lpi);
    for (unsigned i = 0; i < 7; ++i) vaBefore[i] = W(va, kVa[i]);
    for (unsigned i = 0; i < 4; ++i) txBefore[i] = W(tx, kTx[i]);
    W(sw, SW_VERSION) = 0x02000000;
    W(sw, SW_DEPTH) = 8u << 10;
}
void *sim_codec_map(uint64_t pa, uint64_t bytes)
{
    boot();
    const struct {uint64_t pa, bytes; void *at;} known[] = {{BA_TLMM_PA + 161 * 0x1000ull, 0x1000, pin161}, {BA_LPI_PINS_PA, BA_LPI_PINS_BYTES, lpi},
        {BA_VA_MACRO_PA, BA_MACRO_BYTES, va}, {BA_TX_MACRO_PA, BA_MACRO_BYTES, tx}, {BA_SOUNDWIRE_PA, BA_SOUNDWIRE_BYTES, sw}};
    for (unsigned i = 0; i < 5; ++i) if (known[i].pa == pa && known[i].bytes == bytes) return known[i].at;
    return NULL;
}

/* ---- pin and supplies ---- */

static void reset(int high)
{
    if (high && !powered) {
        memset(reg, 0, sizeof reg);
        reg[0x3401] = 0x0e; reg[0x3402] = 0x01; reg[0x34b0] = 0x0a; reg[0x3022] = reg[0x3026] = 0x10; reg[0x300f] = reg[0x3011] = 0x20;
        reg[0x3127] = reg[0x3128] = 0x38;
        highAt = sim_ticks();
    }
    powered = high;
}
int sim_codec_pin(unsigned function, unsigned pull, unsigned milliamps, int out)
{
    if (function || pull || milliamps != 16 || out < 0) sim_wrong("the codec's reset pin set otherwise than under Android", out);
    if (out && !(sim_codec.rails & 3)) sim_wrong("out of reset without supplies", (int)sim_codec.rails);
    W(pin161, 4) = out ? 3 : 0;
    if (out && sim_codec.held) {W(pin161, 4) = 2; return 1;}
    reset(out);
    return 1;
}
void sim_codec_pin_read(uint32_t *control, uint32_t *io) {*control = 0x3c0; *io = W(pin161, 4);}
int baldur_audio_rail(const char *name, uint32_t mv, bool dry)
{
    static const char *const names[3] = {"L15B_E0", "L1G_E0", "B1B_E0"};
    for (unsigned i = 0; i < 3; ++i) {
        if (strcmp(name, names[i])) continue;
        if (mv != (i == 0 ? 1800u : i == 1 ? 1200u : 0u) && !dry) sim_wrong("another voltage", (int)mv);
        if (sim_codec.missingRail == (int)i + 1) return -2;
        if (!dry) sim_codec.rails |= 1u << i;
        return 0;
    }
    sim_wrong("a supply that is not the codec's", 0);
    return -2;
}

/* ---- the chain ---- */

static int linkUp(void) {return linkAt && sim_ticks() >= linkAt && (W(lpi, 0) >> 2 & 15u) == 1;}
static int here(void) {return powered && !sim_codec.absent && linkUp() && sim_ticks() >= highAt + 3 * MS;}
static unsigned number(void) {return sim_codec.second ? 2 : 1;}
static int portOpen(unsigned channel)
{
    static const struct {unsigned port, interval, lane;} want[2] = {{3, 3, 1}, {2, 1, 2}};
    const unsigned b = W(sw, SW_BANK) & 1, k = sim_codec.wiring & 1, s = 0x10 * b, at = SW_PORT(want[k].port, b), bit = channel ? 4 : 1;
    return (W(sw, at) >> 24 & bit) && (W(sw, at) & 0xffffff) == want[k].interval && W(sw, at + 4) == want[k].lane && W(sw, at + 16) == 0xf0 &&
           W(sw, SW_FRAME(b)) == FRAME && (reg[0x120 + s] & bit) && reg[0x122 + s] == want[k].interval && !reg[0x124 + s] && reg[0x128 + s] == want[k].lane &&
           reg[0x0e0 + s] == 1;
}
/* 1 when this channel's sound reaches the DMA; else 0, and why (for a failed test). */
int sim_codec_hears(int c)
{
    static const uint8_t source[2][2] = {{5, 7}, {1, 3}}, mode[2] = {5, 3};
    const unsigned k = sim_codec.wiring & 1, n = (unsigned)c;
    const char *why = !sim_lpass_clocked() ? "clock" : !here() ? "bus" : (sim_codec.rails & 3) != 3 ? "supplies" :
        !(reg[0x3001] & 0x80) || (reg[0x3001] & 0x40) ? "bias" : (reg[c ? 0x3026 : 0x3022]) != 0x50 ? "microphone bias" :
        (reg[c ? 0x3128 : 0x3127] & 7) != (c ? 3 : 1) ? "input" : (reg[c ? 0x3411 : 0x3410] & 15) != mode[k] ? "converter mode" :
        !(reg[0x3409] & (c ? 0x40 : 0x10)) ? "converter clock" : (reg[c ? 0x3011 : 0x300f] & 0x40) ? "converter high-pass" :
        (reg[0x3408] & 0x18) != 0x18 ? "codec clocks" : reg[0x3405] != (k ? 0 : 0x11) ? "bus rate" : (reg[c ? 0x3010 : 0x300e] & 31) != 12 ? "gain" : !portOpen(n) ? "port" :
        W(tx, 0x100 + 8 * n) != source[k][c] || W(tx, 0x104 + 8 * n) != 1 ? "decimator input" :
        (W(tx, PATH(n)) & 0x3f) != 0x24 ? "decimator" : W(tx, PATH(n) + 0x0c) ? "volume" : W(tx, 0x800 + 0x80 * n + 0x18) != 0x7c ? "tuning" : NULL;
    sim_codec.why = why;
    return !why;
}
int sim_codec_live(void) {return powered && ((reg[0x3022] & 0xc0) || (reg[0x3026] & 0xc0) || (reg[0x3410] & 15) || (reg[0x3411] & 15));}
int sim_codec_reset(void) {return !powered;}
/* As it was found: reset low, pins and gates as before, decimators off. */
int sim_codec_clean(void)
{
    if (!bootDone) return 1;
    int bad = powered;
    for (unsigned i = 0; i < 16; ++i) bad |= W(lpi, 0x1000 * i) != W(lpiBefore, 0x1000 * i);
    for (unsigned i = 0; i < 7; ++i) bad |= W(va, kVa[i]) != vaBefore[i];
    for (unsigned i = 0; i < 4; ++i) bad |= W(tx, kTx[i]) != txBefore[i];
    bad |= W(tx, PATH(0)) & RUN || W(tx, PATH(1)) & RUN || W(sw, SW_IRQ_ENABLE);
    return !bad;
}

/* ---- registers ---- */

static void later(void)                         /* what happens by itself */
{
    if (switchAt && sim_ticks() >= switchAt) {
        switchAt = 0;
        W(sw, SW_BANK) = pendingBank;
        W(sw, SW_IRQ) |= IRQ_SWITCHED;
    }
    if (sim_codec.busError) {W(sw, SW_IRQ) |= 1u << 7; sim_codec.busError = 0;}
}
static void codecWritten(uint32_t at, uint8_t value)
{
    if (at == sim_codec.stubborn) return;
    if (at >= sizeof reg) {sim_wrong("a codec register that does not exist", (int)at); return;}
    if (at == 0x3022 || at == 0x3026) if ((value & 0xc0) && !(reg[0x3001] & 0x80)) sim_wrong("microphone bias before the codec's own", 0);
    if ((at == 0x3022 || at == 0x3026) && (value & 0x3f) != 0x10) sim_wrong("another bias voltage than 1.8 V", value);
    reg[at] = value;
}
static void sent(uint32_t v, int read)
{
    const uint32_t at = v & 0xffff, id = v >> 16 & 15, device = v >> 20 & 15, data = v >> 24;
    if (!linkUp()) {sim_wrong("a command without a link", (int)at); return;}
    if (device == 15) {
        if (read || (at != 0x60 && at != 0x70) || data != FRAME) sim_wrong("an odd broadcast", (int)at);
        pendingBank = at == 0x70;
        switchAt = sim_ticks() + MS / 20;
        return;
    }
    if (device != number() || !here()) {W(sw, SW_IRQ) |= 1u << 7; return;}
    if (!read) {codecWritten(at, (uint8_t)data); ++waiting; return;}
    if (answerCount == 8) {sim_wrong("answers nobody fetched", (int)at); return;}
    answers[(answerHead + answerCount++) % 32] = id << 8 | reg[at % sizeof reg];
}
uint32_t sim_mic_read(const volatile uint32_t *base, uint32_t at)
{
    const uint32_t *b = (const uint32_t *)(uintptr_t)base;
    if (b != pin161 && !sim_lpass_clocked()) sim_wrong("an LPASS register read without its clock", (int)at);
    if (b != sw) return W(b, at);
    if (!(W(va, 0) & 1) || !(W(va, 4) & 1) || !(W(tx, 0) & 1)) sim_wrong("SoundWire read with its gates off", (int)at);
    later();
    switch (at) {
    case SW_LINK: return linkUp();
    case SW_SLAVES: return (sim_codec.second && linkUp() ? 1u << 2 : 0) | (here() ? 1u << (2 * number()) : 0);
    case SW_FIFO: {const uint32_t v = waiting << 8 | answerCount << 16; waiting = waiting > 2 ? waiting - 2 : 0; return v;}
    case SW_ANSWER: {const uint32_t v = answerCount ? answers[answerHead % 32] : 0; if (answerCount) {++answerHead; --answerCount;} return v;}
    default: break;
    }
    if (at >= SW_ID(1) && at <= SW_ID(11) + 4) {
        const unsigned n = (at - SW_ID(0)) / 8, high = at & 4;
        if (n == number()) return high ? 0x010e >> 0 & 0xff : 0x20u | CODEC_TX | 0x02u << 8 | 0x17u << 16 | 0x01u << 24;
        return sim_codec.second && n == 1 ? (high ? 0x02 : 0x20u | 1u | 0x02u << 8 | 0x17u << 16 | 0x02u << 24) : 0;
    }
    return W(b, at);
}
void sim_mic_write(volatile uint32_t *base, uint32_t at, uint32_t v)
{
    uint32_t *b = (uint32_t *)(uintptr_t)base;
    if (b == pin161) {
        if (at != 4 || v) sim_wrong("the reset pin written past its function", (int)at);
        W(b, 4) = 0;
        reset(0);
        return;
    }
    if (!sim_lpass_clocked()) sim_wrong("an LPASS register written without its clock", (int)at);
    if (b == lpi && at != 0 && at != 0x1000 && at != 0x2000 && at != 0xe000) sim_wrong("somebody else's LPASS pin", (int)at);
    if (b == tx)
        for (unsigned n = 0; n < 2; ++n)
            if (at == PATH(n)) {
                if (!(W(tx, at) & RUN) && (v & RUN)) {runsSince[n] = sim_ticks(); if (!(v & MUTE)) sim_wrong("a decimator starts unmuted", (int)n);}
                if ((v & RUN) && !(v & MUTE) && sim_ticks() - runsSince[n] < 95 * MS) sim_wrong("unmuted before it has settled", (int)n);
            }
    if (b != sw) {W(b, at) = v; return;}
    if (!(W(va, 0) & 1) || !(W(va, 4) & 1) || !(W(tx, 0) & 1)) sim_wrong("SoundWire written with its gates off", (int)at);
    later();
    switch (at) {
    case SW_RESET: linkAt = 0; waiting = answerCount = 0; W(sw, SW_IRQ) = 0; W(sw, SW_BANK) = 0; return;
    case SW_CONFIG: if (v == 3 && !sim_codec.noLink) linkAt = sim_ticks() + MS / 3; break;
    case SW_IRQ_CLEAR: W(sw, SW_IRQ) &= ~v; return;
    case SW_WRITE: sent(v, 0); return;
    case SW_READ: sent(v, 1); return;
    default: break;
    }
    W(b, at) = v;
}
