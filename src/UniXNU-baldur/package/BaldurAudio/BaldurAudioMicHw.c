/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The two built-in microphones of the Y700 Gen 5 up to the audio DSP's codec DMA:
 *
 *   AMIC1 - bias 1 - ADC1 \                                                       / decimator 0 (left)
 *                          WCD9395 (TX slave) - SoundWire master 2 - LPASS TX macro                    - TX_CODEC_DMA_TX_3 - DSP
 *   AMIC4 - bias 4 - ADC3 /                                                       \ decimator 1 (right)
 *
 * They are analogue: without bias, converter and bus clock there is nothing to hear, and with the codec in reset there is none of these.
 *
 * The SoundWire transactions and the order of the steps follow two BSD-2-Clause-Patent sources: IcelandMicHw.cpp of
 * zhangxucheng018/UniXNU-iceland (the same SoC and codec) and SoundWire.cpp, CaptureHardware.cpp of yzddmr6/onepluspad-2pro-macos (the
 * SoC before, WCD9390). From Linux (GPL-2.0) only facts: the codec's registers (wcd939x.c), the decimators' (lpass-tx-macro.c), the
 * master's (qcom.c), and from joonhoekim/tb323fu-linux this tablet's own values: port, interval, lane, converter mode, the decimators'
 * tuning block. Gains and mode are what this tablet's Android uses (mixer_paths_canoe_qrd.xml, "speaker-mic").
 *
 * Rules: an LPASS register is only touched between Bus and down, while the DSP holds the votes and TX_CORE_MCLK. Every wait ends. What
 * was found in shared registers (pins, gates) is put back. */
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
#include "BaldurAudioMicHw.h"

#ifdef BALDUR_AUDIO_HOST
uint32_t sim_mic_read(const volatile uint32_t *base, uint32_t at);
void sim_mic_write(volatile uint32_t *base, uint32_t at, uint32_t value);
#define rd sim_mic_read
#define wr sim_mic_write
#else
static inline uint32_t rd(const volatile uint32_t *base, uint32_t at)
{
    const uint32_t value = base[at / 4];
    __asm__ volatile("dmb oshld" ::: "memory");
    return value;
}
static inline void wr(volatile uint32_t *base, uint32_t at, uint32_t value)
{
    __asm__ volatile("dmb oshst" ::: "memory");
    base[at / 4] = value;
    __asm__ volatile("dsb osh" ::: "memory");
}
#endif
static void bits(volatile uint32_t *base, uint32_t at, uint32_t mask, uint32_t value)
{
    const uint32_t was = rd(base, at), next = (was & ~mask) | (value & mask);
    if (next != was) wr(base, at, next);
}

/* SoundWire master (version 2) */
#define SW_VERSION      0x0000u
#define SW_CONFIG       0x0004u
#define SW_RESET        0x0008u
#define SW_OWNER        0x0018u
#define SW_DEPTH        0x0100u         /* bits 14:10: places in the write FIFO */
#define SW_FLUSH        0x0308u
#define SW_FIFO_CONFIG  0x0314u
#define SW_ENUMERATE    0x0500u
#define SW_ID(n)        (0x0530u + 8u * (n))
#define SW_BUS_CONFIG   0x1048u
#define SW_BANK         0x104cu         /* bit 0: the bank in use */
#define SW_SLAVES       0x1090u         /* two bits a device: 0 not there, 1 attached, 2 alert */
#define SW_FRAME(bank)  (0x101cu + 0x40u * (bank))
#define SW_PORT(p, bank) (0x1124u + 0x100u * ((p) - 1u) + 0x40u * (bank))
#define SW_BLOCK(p)     (0x112cu + 0x100u * ((p) - 1u))
#define SW_IRQ          0x5000u
#define SW_IRQ_ENABLE   0x5004u
#define SW_IRQ_CLEAR    0x5008u
#define SW_WRITE        0x5020u
#define SW_READ         0x5024u
#define SW_ANSWER       0x5040u
#define SW_FIFO         0x5050u         /* bits 12:8 writes waiting, 20:16 answers waiting */
#define SW_CLOCK        0x5060u
#define SW_LINK         0x5064u
#define FRAME           0x0fu           /* 50 rows, 16 columns */
#define IRQ_ERRORS      0x000802f0u     /* bits 4-7, 9, 19 */
#define IRQ_SWITCHED    (1u << 10)

#define CODEC_MAKER     0x0217u
#define CODEC_PART      0x010eu
#define CODEC_TX        3u              /* unique id of the transmitting half */

/* The other end of the data port. "This tablet" is what Linux runs on it (joonhoekim/tb323fu-linux: port mapping <3 4 3 4>, lanes <1 2 1 2>,
 * offset 0, ADC_LP as under Android); the converters' low-power mode, 4.8 MHz and interval 3 belong together. "iceland" is the sister
 * board with the same SoC and codec, normal mode at 9.6 MHz. */
struct wiring {
    const char *name;
    uint8_t port, interval, lane;       /* master port, sample interval, data lane */
    uint8_t mode, rate;                 /* converter mode, codec's SWR_TX_CLK_RATE */
    uint8_t source[2];                  /* the decimators' input: SWR_MICn is n + 1 */
};
static const struct wiring kWirings[2] = {
    {"this tablet", 3, 3, 1, 5, 1, {5, 7}},
    {"iceland", 2, 1, 2, 3, 0, {1, 3}},
};
#define CHANNELS        0x05u           /* the codec's port 1 carries ADC1..4 as channels 0..3 */

static struct {
    volatile uint32_t *reset, *lpi, *va, *tx, *bus;
    const struct wiring *w;
    uint32_t device, depth, readId, writeId, lastRegister, lastIrq;
    uint32_t pinsBefore[4], gatesBefore[11], found;
    int step;
    bool voted, gates, port, codec, decimators;
} m;

/* ---- pins and gates ------------------------------------------------------------------------------------------------------------------ */

static const uint8_t kPins[4] = {0, 1, 2, 14};                      /* LPASS: clock, data 0, 1, 2 */
#define PIN_BITS        (3u << 11 | 0x3ffu)

static bool pinsOn(void)
{
    bool ok = true;
    for (unsigned i = 0; i < 4; ++i) m.pinsBefore[i] = rd(m.lpi, 0x1000u * kPins[i]);
    for (unsigned i = 0; i < 4; ++i) {                              /* function 1, 2 mA, slew 1; the data lines keep their level */
        const uint32_t at = 0x1000u * kPins[i], want = 1u << 11 | 1u << 2 | (i ? 2u : 0u);
        bits(m.lpi, at, PIN_BITS, want);
        ok = ok && (rd(m.lpi, at) & PIN_BITS) == want;
    }
    return ok;
}

/* What is switched on in the VA and TX macros; kept as found in between. */
static const struct {bool tx; uint16_t at; uint8_t mask;} kGates[11] = {
    {false, 0x000, 0x01}, {false, 0x004, 0x03}, {false, 0x080, 0x02}, {false, 0x0d0, 0xee}, {false, 0x0d4, 0xee}, {false, 0x0d8, 0xee},
    {false, 0x008, 0x03}, {true, 0x090, 0x01}, {true, 0x000, 0x01}, {true, 0x004, 0x01}, {true, 0x008, 0x03},
};
static volatile uint32_t *macro(unsigned gate) {return kGates[gate].tx ? m.tx : m.va;}
static void busClock(volatile uint32_t *base)
{
    bits(base, 0x008, 2, 2);
    bits(base, 0x008, 1, 1);
    bits(base, 0x008, 2, 0);
}
static void gatesOn(void)
{
    for (unsigned i = 0; i < 11; ++i) m.gatesBefore[i] = rd(macro(i), kGates[i].at) & kGates[i].mask;
    m.gates = true;
    bits(m.va, 0x000, 1, 1);
    bits(m.va, 0x004, 3, 3);
    bits(m.va, 0x004, 3, 1);
    bits(m.va, 0x080, 2, 2);
    for (uint32_t at = 0x0d0; at <= 0x0d8; at += 4) bits(m.va, at, 0xee, 0xcc);
    busClock(m.va);
    bits(m.tx, 0x090, 1, 1);
    bits(m.tx, 0x000, 1, 1);
    bits(m.tx, 0x004, 1, 1);
    busClock(m.tx);
    bits(m.tx, 0x42c, 0x3f, 0x0a);
    wr(m.tx, 0x0d0, 0);
    wr(m.tx, 0x0d4, 0);
}
static void gatesBack(void)
{
    for (unsigned i = 11; i--;) bits(macro(i), kGates[i].at, kGates[i].mask, m.gatesBefore[i]);
    for (unsigned i = 0; i < 4; ++i) bits(m.lpi, 0x1000u * kPins[i], PIN_BITS, m.pinsBefore[i]);
    m.gates = false;
}

/* ---- SoundWire ---------------------------------------------------------------------------------------------------------------------- */

static bool until(uint32_t at, uint32_t mask, uint32_t value, unsigned milliseconds)
{
    for (unsigned i = 0; i < milliseconds * 50; ++i) {
        if ((rd(m.bus, at) & mask) == value) return true;
        IODelay(20);
    }
    return (rd(m.bus, at) & mask) == value;
}

/* A command into its FIFO: 100 ms for a free place, and none after an error, which stays noted until the next start of the bus. */
static bool command(uint32_t device, uint32_t id, uint32_t reg, uint32_t data, bool read)
{
    m.lastRegister = reg;
    for (unsigned i = 0; i < 5000; ++i) {
        m.lastIrq = rd(m.bus, SW_IRQ);
        if (m.lastIrq & IRQ_ERRORS) return false;
        if ((rd(m.bus, SW_FIFO) >> 8 & 31u) < m.depth) {
            wr(m.bus, read ? SW_READ : SW_WRITE, data << 24 | device << 20 | id << 16 | reg);
            return true;
        }
        IODelay(20);
    }
    return false;
}
static uint32_t following(uint32_t *last) {return *last = (*last + 1) % 15;}        /* 0..14; 15 is the broadcast's */

static bool codecWrite(uint32_t reg, uint32_t value) {return command(m.device, following(&m.writeId), reg, value & 0xffu, false);}
static int codecRead(uint32_t reg)
{
    const uint32_t id = following(&m.readId);
    if (!command(m.device, id, reg, 1, true)) return -1;
    for (unsigned i = 0; i < 5000; ++i) {
        m.lastIrq = rd(m.bus, SW_IRQ);
        if (m.lastIrq & IRQ_ERRORS) return -1;
        if (rd(m.bus, SW_FIFO) >> 16 & 31u) {
            const uint32_t answer = rd(m.bus, SW_ANSWER);
            return (answer >> 8 & 15u) == id ? (int)(answer & 0xffu) : -1;
        }
        IODelay(20);
    }
    return -1;
}
/* A field, read back. */
static bool codec(uint32_t reg, uint32_t mask, uint32_t value)
{
    const int was = codecRead(reg);
    if (was < 0) return false;
    const uint32_t next = ((uint32_t)was & ~mask) | (value & mask);
    if (next == (uint32_t)was) return true;
    if (!codecWrite(reg, next)) return false;
    const int now = codecRead(reg);
    return now >= 0 && ((uint32_t)now & mask) == (value & mask);
}

static bool busOn(void)
{
    const uint32_t version = rd(m.bus, SW_VERSION);
    if (version >> 24 != 2) {
        BA_LOG("mic: SoundWire master version %#x is not one this code knows", version);
        return false;
    }
    m.device = m.readId = m.writeId = 0;
    wr(m.bus, SW_RESET, 1);
    IOSleep(1);
    wr(m.bus, SW_FRAME(0), FRAME);
    wr(m.bus, SW_ENUMERATE, 1);
    bits(m.bus, SW_BUS_CONFIG, 31u << 17, 31u << 17);
    wr(m.bus, SW_OWNER, 1);
    wr(m.bus, SW_CLOCK, 1);
    wr(m.bus, SW_FIFO_CONFIG, 7u | 1u << 31);
    wr(m.bus, SW_CONFIG, 1);
    wr(m.bus, SW_CONFIG, 2);
    wr(m.bus, SW_IRQ_CLEAR, ~0u);
    wr(m.bus, SW_IRQ_ENABLE, IRQ_SWITCHED | IRQ_ERRORS);            /* only so that they are noted: nobody listens to the interrupt line */
    wr(m.bus, SW_CONFIG, 3);
    if (!until(SW_LINK, 1, 1, 100)) {
        BA_LOG("mic: the SoundWire link does not come up (%#x)", rd(m.bus, SW_LINK));
        return false;
    }
    m.depth = rd(m.bus, SW_DEPTH) >> 10 & 31u;
    if (!m.depth) return false;
    unsigned waited = 0;
    for (; waited < 1000 && !m.device; waited += 2) {
        const uint32_t there = rd(m.bus, SW_SLAVES);
        for (uint32_t n = 1; n <= 11 && !m.device; ++n) {
            const uint32_t state = there >> (2 * n) & 3u;
            if (state != 1 && state != 2) continue;
            /* The six bytes of the identification, the first in the lowest byte: version and unique id, maker (2), part (2), class. */
            const uint32_t a = rd(m.bus, SW_ID(n)), b = rd(m.bus, SW_ID(n) + 4);
            if ((a & 15u) == CODEC_TX && ((a >> 8 & 0xffu) << 8 | (a >> 16 & 0xffu)) == CODEC_MAKER &&
                ((a >> 24) << 8 | (b & 0xffu)) == CODEC_PART) m.device = n;
        }
        if (!m.device) IOSleep(2);
    }
    if (!m.device) {
        BA_LOG("mic: the codec does not appear on the bus: devices %#x, link %#x, first id %#x %#x", rd(m.bus, SW_SLAVES), rd(m.bus, SW_LINK),
               rd(m.bus, SW_ID(1)), rd(m.bus, SW_ID(1) + 4));
        return false;
    }
    wr(m.bus, SW_IRQ_CLEAR, ~0u);                                   /* what came while it announced itself */
    const int id0 = codecRead(0x3401), id1 = codecRead(0x3402), fuse = codecRead(0x34b0);
    if (++m.found <= 6 || !(m.found % 32) || id0 < 0 || id1 < 0)
        BA_LOG("mic: codec on SoundWire as device %u after %u ms, id %#x %#x, variant %d", m.device, waited, id0, id1, fuse < 0 ? -1 : fuse >> 1 & 15);
    return id0 >= 0 && id1 >= 0;
}

/* The frame shape for the other bank, told to everybody; the new bank holds from the next frame on. */
static bool switchTo(uint32_t bank)
{
    wr(m.bus, SW_FRAME(bank), FRAME);
    wr(m.bus, SW_IRQ_CLEAR, IRQ_SWITCHED);
    if (!command(15, 15, 0x60u + 0x10u * bank, FRAME, false) || !until(SW_IRQ, IRQ_SWITCHED, IRQ_SWITCHED, 100)) return false;
    wr(m.bus, SW_IRQ_CLEAR, IRQ_SWITCHED);
    return until(SW_BANK, 1, bank, 100);
}
static bool portBank(uint32_t bank, uint32_t channels)
{
    const uint32_t s = 0x10u * bank, at = SW_PORT(m.w->port, bank), config = channels << 24 | m.w->interval;
    if (!codecWrite(0x0e0u + s, 1) || !codecWrite(0x122u + s, m.w->interval) || !codecWrite(0x124u + s, 0) ||
        !codecWrite(0x128u + s, m.w->lane) || !codecWrite(0x120u + s, channels)) return false;
    wr(m.bus, at, config);
    wr(m.bus, at + 4, m.w->lane);
    wr(m.bus, at + 16, 0xf0);
    return rd(m.bus, at) == config && codecRead(0x120u + s) == (int)channels;
}
static bool port(bool on)
{
    uint32_t bank = 1u ^ (rd(m.bus, SW_BANK) & 1u);
    if (on) {
        m.port = true;
        wr(m.bus, SW_BLOCK(m.w->port), 0);                          /* one bit a sample */
        if (!codec(0x102, 0x0f, 0) || !codecWrite(0x103, 0) || !portBank(bank, 0) || !switchTo(bank)) return false;
        bank ^= 1u;
    }
    return portBank(bank, on ? CHANNELS : 0) && switchTo(bank);
}

/* ---- the codec ---------------------------------------------------------------------------------------------------------------------- */

struct field {uint16_t reg; uint8_t mask, value, wait;};            /* wait: milliseconds afterwards */
#define FIELDS(list) list, sizeof list / sizeof *list
static bool codecFields(const struct field *f, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (!codec(f[i].reg, f[i].mask, f[i].value)) {
            BA_LOG("mic: codec register %#x does not take %#x/%#x (bus %#x)", f[i].reg, f[i].value, f[i].mask, m.lastIrq);
            return false;
        }
        if (f[i].wait) IOSleep(f[i].wait);
    }
    return true;
}

static bool codecOn(void)
{
    /* What Linux sets once when the codec starts, then the biases (1.8 V, field 0x10, as this tablet's device tree says), then the converters. */
    static const struct field kStart[] = {
        {0x3001, 0x80, 0x80, 0}, {0x3001, 0x40, 0x40, 10}, {0x3001, 0x40, 0x00, 0},     /* bias, with 10 ms precharge */
        {0x3140, 0x3f, 0x15, 0}, {0x3141, 0x3f, 0x15, 0}, {0x345b, 0x02, 0x02, 0}, {0x31e1, 0xff, 0x14, 0}, {0x31df, 0x1f, 0x08, 0},
        {0x306b, 0xe0, 0xe0, 0}, {0x306e, 0xe0, 0xe0, 0}, {0x3071, 0xe0, 0xe0, 0}, {0x3074, 0xe0, 0xe0, 0}, {0x308f, 0x01, 0x00, 0},
        {0x30e2, 0xc0, 0x00, 0}, {0x30ce, 0x12, 0x12, 0}, {0x3581, 0xff, 0x05, 0},
        {0x3022, 0x3f, 0x10, 0}, {0x3026, 0x3f, 0x10, 0},                               /* bias 1 and 4: 1.8 V */
        {0x3409, 0xf0, 0xf0, 0}, {0x3408, 0x10, 0x10, 0}, {0x3417, 0x01, 0x01, 0},
        {0x306c, 0x07, 0x01, 0}, {0x306f, 0x07, 0x01, 0}, {0x3072, 0x07, 0x01, 0}, {0x3075, 0x07, 0x01, 0},
        {0x3022, 0xc0, 0x40, 0}, {0x3026, 0xc0, 0x40, 1},                               /* on */
        {0x3127, 0x07, 0x01, 0}, {0x3128, 0x07, 0x03, 0},                               /* ADC1 takes AMIC1, ADC3 AMIC4 */
        {0x3408, 0x18, 0x18, 0}, {0x3457, 0x03, 0x02, 0},
        {0x300e, 0x1f, BA_MIC_GAIN, 0}, {0x3010, 0x1f, BA_MIC_GAIN, 0},
        {0x300f, 0x40, 0x40, 0}, {0x3011, 0x40, 0x40, 0},                               /* their high-passes start at once */
    };
    static const struct field kGo[] = {{0x3409, 0x50, 0x50, 0}, {0x300f, 0x40, 0x00, 0}, {0x3011, 0x40, 0x00, 0}};
    m.codec = true;
    if (codecRead(0x3402) > 0) (void)codec(0x3029, 0xff, 0xa5);     /* reference trim from version 1.1 on; not fatal */
    if (!codecFields(FIELDS(kStart))) return false;
    const struct field mode[] = {{0x3410, 0x0f, m.w->mode, 0}, {0x3411, 0x0f, m.w->mode, 0}, {0x3405, 0xff, (uint8_t)(m.w->rate * 0x11u), 0}};
    return codecFields(FIELDS(mode)) && codecFields(FIELDS(kGo));
}
/* As far as the bus still carries it; the reset afterwards does the same in any case. */
static void codecOff(void)
{
    static const struct field kStop[] = {
        {0x3410, 0x0f, 0, 0}, {0x3411, 0x0f, 0, 0}, {0x3409, 0xf0, 0, 0}, {0x3127, 0x07, 0, 0}, {0x3128, 0x07, 0, 0}, {0x3408, 0x18, 0, 0},
        {0x3022, 0xc0, 0, 0}, {0x3026, 0xc0, 0, 0}, {0x3405, 0xff, 0, 0}, {0x3001, 0xc0, 0, 0},
    };
    (void)codecFields(FIELDS(kStop));
    m.codec = false;
}

/* ---- the decimators ------------------------------------------------------------------------------------------------------------------ */

#define PATH(n)         (0x400u + 0x80u * (n))
#define MUTE            0x10u
#define RUN             0x20u
static void highPass(unsigned n, uint32_t corner)                   /* 0: 4 Hz, 1: 75 Hz, 2: 150 Hz */
{
    bits(m.tx, PATH(n) + 0x04, 0x60, corner << 5);
    bits(m.tx, PATH(n) + 0x18, 3, 2);
    bits(m.tx, PATH(n) + 0x18, 3, 1);
}
static bool decimatorsOn(void)
{
    /* Android's values for the filter block nobody documents. Without them the floor is at -47 dBFS instead of -65 (tb323fu-linux). They are
     * gone whenever the LPASS had no power, so they are written every time. */
    static const uint8_t kTuning[10][2] = {{0x00, 0x41}, {0x10, 0x4c}, {0x14, 0x1d}, {0x18, 0x7c}, {0x1c, 0x3c},
                                           {0x20, 0x67}, {0x24, 0x16}, {0x28, 0x03}, {0x34, 0x59}, {0x38, 0x06}};
    m.decimators = true;
    for (unsigned n = 0; n < 2; ++n) {
        for (unsigned i = 0; i < 10; ++i) wr(m.tx, 0x800u + 0x80u * n + kTuning[i][0], kTuning[i][1]);
        bits(m.tx, 0x100u + 8 * n, 0x0f, m.w->source[n]);
        bits(m.tx, 0x104u + 8 * n, 0x03, 1);                        /* from SoundWire */
        bits(m.tx, PATH(n) + 0x04, 0x86, 0);
        bits(m.tx, PATH(n), 0x1f, MUTE | 4u);                       /* 48 kHz */
        bits(m.tx, PATH(n), RUN, RUN);
        highPass(n, 2);
    }
    IOSleep(6);
    bool ok = true;
    for (unsigned n = 0; n < 2; ++n) {
        wr(m.tx, PATH(n) + 0x0c, 0);                                /* 0 dB */
        ok = ok && (rd(m.tx, PATH(n)) & 0x3fu) == (RUN | MUTE | 4u) && (rd(m.tx, 0x100u + 8 * n) & 15u) == m.w->source[n];
    }
    if (!ok) BA_LOG("mic: a decimator does not take its setting: %#x %#x", rd(m.tx, PATH(0)), rd(m.tx, PATH(1)));
    return ok;
}
static void decimatorsOff(void)
{
    for (unsigned n = 0; n < 2; ++n) bits(m.tx, PATH(n), MUTE, MUTE);
    for (unsigned n = 0; n < 2; ++n) {
        bits(m.tx, PATH(n), RUN, 0);
        bits(m.tx, 0x100u + 8 * n, 0x0f, 0);
        bits(m.tx, 0x104u + 8 * n, 0x03, 0);
        bits(m.tx, PATH(n), MUTE, 0);
    }
    m.decimators = false;
}

/* ---- the steps ---------------------------------------------------------------------------------------------------------------------- */

static const struct {const char *name; uint16_t millivolts; bool needed;} kSupplies[3] = {
    {"L15B_E0", 1800, true}, {"L1G_E0", 1200, true}, {"B1B_E0", 0, false},              /* analogue, interface, microphone bias */
};

/* Votes that keep a supply on; its mode is left to whoever set it. They are never taken back: USB, Wi-Fi and UFS use the same ones. */
static int power(void)
{
    for (unsigned i = 0; i < 3 && !m.voted; ++i) {
        const int rc = baldur_audio_rail(kSupplies[i].name, kSupplies[i].millivolts, false);
        if (rc && kSupplies[i].needed) return rc;
    }
    m.voted = true;
    if (!baldur_audio_pin(BA_PIN_CODEC_RESET, 0, BaPullNone, 16, 0)) return -5;
    IODelay(100);
    if (!baldur_audio_pin(BA_PIN_CODEC_RESET, 0, BaPullNone, 16, 1)) return -5;
    IODelay(100);
    uint32_t control = 0, io = 0;
    if (!baldur_audio_pin_read(BA_PIN_CODEC_RESET, &control, &io) || !(io & 1u)) {
        BA_LOG("mic: the codec's reset line stays low (%#x/%#x)", control, io);
        return -5;
    }
    return 0;
}
static int bus(void)
{
    if (!m.lpi) m.lpi = baldur_audio_map(BA_LPI_PINS_PA, BA_LPI_PINS_BYTES);
    if (!m.va) m.va = baldur_audio_map(BA_VA_MACRO_PA, BA_MACRO_BYTES);
    if (!m.tx) m.tx = baldur_audio_map(BA_TX_MACRO_PA, BA_MACRO_BYTES);
    if (!m.bus) m.bus = baldur_audio_map(BA_SOUNDWIRE_PA, BA_SOUNDWIRE_BYTES);
    if (!m.lpi || !m.va || !m.tx || !m.bus) return -12;
    const bool pins = pinsOn();
    gatesOn();
    if (!pins) {
        BA_LOG("mic: a SoundWire pin does not take its setting");
        return -5;
    }
    return busOn() ? 0 : -19;
}

int baldur_mic_hw_up(int step)
{
    if (step != m.step + 1) return -22;
    if (!m.w) m.w = &kWirings[0];
    int rc = 0;
    m.step = step;                                                  /* also when it fails half way: down looks at what was touched */
    switch (step) {
    case BaMicPower: rc = power(); break;
    case BaMicBus: rc = bus(); break;
    case BaMicCodec: rc = codecOn() ? 0 : -5; break;
    case BaMicPort: rc = port(true) ? 0 : -5; break;
    case BaMicDecimate: rc = decimatorsOn() ? 0 : -5; break;
    case BaMicOpen: for (unsigned n = 0; n < 2; ++n) bits(m.tx, PATH(n), MUTE, 0); break;
    default: rc = -22;
    }
    if (rc) BA_LOG("mic: step %d failed: %d (bus: register %#x, status %#x)", step, rc, m.lastRegister, m.lastIrq);
    return rc;
}
void baldur_mic_hw_settled(void)
{
    if (m.step == BaMicOpen) for (unsigned n = 0; n < 2; ++n) highPass(n, 1);
}
int baldur_mic_hw_check(void)
{
    if (m.step < BaMicBus) return 0;
    const uint32_t there = rd(m.bus, SW_SLAVES), irq = rd(m.bus, SW_IRQ);
    const bool here = there >> (2 * m.device) & 3u, link = rd(m.bus, SW_LINK) & 1u;
    if (here && link && !(irq & IRQ_ERRORS)) return 0;
    BA_LOG("mic: trouble on SoundWire: devices %#x, link %d, status %#x", there, link, irq);
    return -5;
}
void baldur_mic_hw_down(bool lpass)
{
    if (lpass && m.gates) {
        if (m.decimators) decimatorsOff();
        const bool speaks = m.device && !(rd(m.bus, SW_IRQ) & IRQ_ERRORS);
        if (m.port && speaks && !port(false)) BA_LOG("mic: the data port does not close (register %#x, status %#x)", m.lastRegister, m.lastIrq);
        if (m.codec && speaks) codecOff();
        baldur_mic_hw_reset_low();                                  /* before the bus stops: from here on nothing converts */
        wr(m.bus, SW_IRQ_ENABLE, 0);
        gatesBack();
    }
    baldur_mic_hw_reset_low();
    m.gates = m.port = m.codec = m.decimators = false;
    m.device = 0;
    m.step = BaMicOff;
}

/* Not through baldur_audio_pin: another thread may be in there. */
void baldur_mic_hw_reset_low(void)
{
    if (m.reset) wr(m.reset, 4, 0);
}
int baldur_mic_hw_step(void) {return m.step;}
void baldur_mic_hw_wiring(uint32_t which)
{
    m.w = &kWirings[which == 1];
    if (!m.reset) m.reset = baldur_audio_map(BA_TLMM_PA + BA_PIN_CODEC_RESET * 0x1000ull, 0x1000);
    BA_LOG("mic: bus setting \"%s\": master port %u, interval %u, lane %u, converter mode %u", m.w->name, m.w->port, m.w->interval, m.w->lane, m.w->mode);
}
void baldur_mic_hw_look(void)
{
    uint32_t control = 0, io = 0;
    (void)baldur_audio_pin_read(BA_PIN_CODEC_RESET, &control, &io);
    int found[3];
    for (unsigned i = 0; i < 3; ++i) found[i] = baldur_audio_rail(kSupplies[i].name, 0, true);
    BA_LOG("mic: looked: codec reset pin %u=%#x/%#x (bit 0 of the second: 0 in reset), supplies %s %d, %s %d, %s %d (0: known); nothing changed",
           BA_PIN_CODEC_RESET, control, io, kSupplies[0].name, found[0], kSupplies[1].name, found[1], kSupplies[2].name, found[2]);
}
