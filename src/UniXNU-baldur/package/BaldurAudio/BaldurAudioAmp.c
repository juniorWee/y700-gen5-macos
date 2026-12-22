/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The two speaker amplifiers of the Y700 Gen 5: Awinic AW88461 (Awinic's aw882xx driver, chip id 0x2308) at 0x34 (left, reset GPIO 114) and
 * 0x37 (right, reset GPIO 71).
 *
 * The structure (phases, status waits, the way down) is UniXNU-wuji's WujiAudioAmp.c for the AW88480; the register numbers, the start
 * and stop order and the check values are those of Awinic's public driver for this chip, taken as facts, no code. Registers: 8-bit
 * address, 16-bit big-endian value.
 *
 * What protects the speakers here:
 *   - The configuration is the tablet's own parameter file, the "Music" profile, written in the file's order as Android writes it.
 *     Every register is read back; one difference and the amplifier never powers up. (Android's idle registers on this tablet equal the
 *     profile exactly, so a difference means something is wrong.)
 *   - The amplifier's own protections stay as the profile sets them: battery brown-out (BOP_EN must be set in the profile, or it is
 *     refused), gain limiting (HDCCE), over-current, under-voltage.
 *   - The attenuation register never goes below LOUDEST and normally sits 20 dB under Android's; the extra gain field VOL_ADD is 0.
 *   - I2STXEN stays off: the amplifiers never drive the feedback line (GPIO 123).
 *   - Test, trim and efuse registers are never written (BaldurAcf.c refuses a file that asks for it).
 *   - Muted until the caller has seen the DSP play zeros. Any failure on the way ends muted and powered down, and an amplifier that does
 *     not confirm that is held in reset. A tripped protection keeps both silent until the next boot. */
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
#include "BaldurAcf.h"
#include <string.h>

#define ID              0x00u           /* write 0x55aa: soft reset */
#define SYSST           0x01u
#define SYSINT          0x02u           /* the same bits, latched; reading clears */
#define SYSINTM         0x03u
#define SYSCTRL         0x04u
#define SYSCTRL2        0x05u
#define DBGCTRL         0x1fu
#define VBAT            0x21u           /* 10 bits of 6.025 V */
#define TEMP            0x22u
#define PVDD            0x23u

#define CHIP            0x2308u
#define SOFT_RESET      0x55aau
#define PWDN            (1u << 0)
#define AMPPD           (1u << 1)
#define HMUTE           (1u << 8)
#define BOP_EN          (1u << 12)
#define I2STXEN         (1u << 13)
#define ULS_HMUTE       (1u << 15)
#define IDLE_BITS       (ULS_HMUTE | HMUTE | AMPPD | PWDN)
#define VOL_ADD         (3u << 10)      /* SYSCTRL2: extra gain */
#define VOL_MUTE        0x3ffu          /* SYSCTRL2 bits 9:0: attenuation, 0.0940625 dB a step */
#define VOL_STEP        64u             /* Awinic's fade step, 6 dB */
#define CCO_MUX         (1u << 13)      /* DBGCTRL: clock divider bypassed */

#define ST_CLOCK        0x0011u         /* CLKS 4, PLLS 0 */
#define ST_READY        0x0211u         /* and BSTS 9: booster up (the check without SWS: the profile has the noise gate on) */
#define ST_FAULT        0x480au         /* UVLS 14, BSTOCS 11, OCDS 3, OTHS 1: what Awinic treats as a failure */

#define QUIETER_DEFAULT 20u             /* dB below Android */
#define QUIETER_LEAST   12u
#define QUIETER_MOST    60u
#define LOUDEST         139u            /* 12 dB below Android's 11: the hard floor of the attenuation, whatever the file or a boot argument says */

enum {None = 0, Idle = BaAmpLoad, On = BaAmpOn, Playing = BaAmpUnmute};

typedef struct {
    BaldurAcfList list;
    uint16_t idle;                      /* SYSCTRL powered down and muted */
    uint16_t control2;                  /* SYSCTRL2 without the attenuation */
    uint16_t level;                     /* the attenuation that plays */
    uint8_t state;
    uint8_t usable;                     /* answered with the right id and has a profile */
    uint8_t dead;                       /* held in reset for the rest of the boot */
} Amp;

static const uint8_t kAddress[BA_AMPS] = {BA_AMP0_ADDRESS, BA_AMP1_ADDRESS};
static const uint8_t kReset[BA_AMPS] = {BA_AMP0_RESET, BA_AMP1_RESET};
static Amp gAmp[BA_AMPS];
static unsigned gPresent;
static bool gResetMine[BA_AMPS];
bool baldur_audio_brief;

/* One retry each: a single disturbed transfer is not worth silence until the next boot, two in a row are. */
static int rd(unsigned i, uint8_t reg, uint16_t *value)
{
    uint8_t b[2] = {0, 0};
    int error = baldur_audio_i2c(kAddress[i], &reg, 1, b, 2);
    if (error) error = baldur_audio_i2c(kAddress[i], &reg, 1, b, 2);
    *value = error ? 0 : (uint16_t)(b[0] << 8 | b[1]);
    return error;
}

static int wr(unsigned i, uint8_t reg, uint16_t value)
{
    const uint8_t b[3] = {reg, (uint8_t)(value >> 8), (uint8_t)value};
    const int error = baldur_audio_i2c(kAddress[i], b, 3, NULL, 0);
    return error ? baldur_audio_i2c(kAddress[i], b, 3, NULL, 0) : 0;
}

void baldur_audio_amp_reset_low(void)
{
    for (unsigned i = 0; i < BA_AMPS; ++i)
        if (gResetMine[i]) (void)baldur_audio_pin(kReset[i], 0, BaPullNone, 2, 0);
}

/* The last resort for one amplifier: the reset pin works without the bus and without the chip's cooperation. */
static void hold(unsigned i, const char *why)
{
    if (gResetMine[i]) (void)baldur_audio_pin(kReset[i], 0, BaPullNone, 2, 0);
    gAmp[i].state = None;
    gAmp[i].dead = 1;
    BA_LOG("amp %#x: %s: held in reset until the next boot", kAddress[i], why);
}

/* ---- identification ------------------------------------------------------------------------------------------------------------- */

unsigned baldur_audio_amp_probe(void)
{
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        uint32_t control = 0, io = 0;
        const bool read = baldur_audio_pin_read(kReset[i], &control, &io);
        gResetMine[i] = read && !((control >> 2) & 0xfu);       /* a plain GPIO; one with another function is somebody else's */
        BA_LOG("amp %#x: reset gpio %u control=%#x io=%#x%s", kAddress[i], kReset[i], control, io, gResetMine[i] ? "" : " NOT OURS");
        native_audio_amps[i][1] = control << 8 | (io & 0xffu);
        if (gResetMine[i]) (void)baldur_audio_pin(kReset[i], 0, BaPullNone, 2, 0);
    }
    IOSleep(5);
    for (unsigned i = 0; i < BA_AMPS; ++i)
        if (gResetMine[i]) (void)baldur_audio_pin(kReset[i], 0, BaPullNone, 2, 1);
    IOSleep(5);

    const int bus = baldur_audio_i2c_open();
    native_audio_stats[10] = bus;
    if (bus) {
        BA_LOG("amplifier bus not usable: %d", bus);
        baldur_audio_amp_reset_low();
        return 0;
    }
    gPresent = 0;
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        uint16_t id = 0, status = 0, control = 0, control2 = 0;
        const int error = gResetMine[i] ? rd(i, ID, &id) : -1;
        if (!error) {
            (void)rd(i, SYSST, &status);
            (void)rd(i, SYSCTRL, &control);
            (void)rd(i, SYSCTRL2, &control2);
            if (id == CHIP) gPresent |= 1u << i;
        }
        native_audio_amps[i][0] = (uint32_t)kAddress[i] << 16 | id;
        native_audio_amps[i][2] = status;
        BA_LOG("amp %#x: id=0x%04x (AW88461 is 0x2308) status=0x%04x control=0x%04x/0x%04x rc=%d", kAddress[i], id, status, control, control2,
               error);
    }
    native_audio_stats[6] = (int32_t)gPresent;
    if (!gPresent) BA_LOG("no amplifier answers: is their 1.8 V rail (L12B_E0, the panel's) on?");
    return gPresent;
}

/* ---- the profile ---------------------------------------------------------------------------------------------------------------- */

unsigned baldur_audio_amp_profile(const uint8_t *file, size_t bytes, unsigned quieter)
{
    unsigned usable = 0;
    if (!quieter) quieter = QUIETER_DEFAULT;
    if (quieter < QUIETER_LEAST) quieter = QUIETER_LEAST;
    if (quieter > QUIETER_MOST) quieter = QUIETER_MOST;
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        Amp *a = &gAmp[i];
        uint16_t control = 0, control2 = 0;
        const int rc = baldur_audio_acf_music(file, bytes, i, &a->list);
        a->usable = 0;
        if (rc || !baldur_audio_acf_find(&a->list, SYSCTRL, &control) || !baldur_audio_acf_find(&a->list, SYSCTRL2, &control2) || !(control & BOP_EN)) {
            BA_LOG("amp %#x: parameter file refused (%d, control %#x)", kAddress[i], rc, control);
            a->list.count = 0;
            continue;
        }
        const uint32_t android = control2 & VOL_MUTE;
        uint32_t level = android + (quieter * 3200u + 300u) / 301u;             /* 301/3200 dB a step, rounded towards quiet */
        if (level < LOUDEST) level = LOUDEST;
        if (level > VOL_MUTE) level = VOL_MUTE;
        a->level = (uint16_t)level;
        a->control2 = (uint16_t)(control2 & ~(VOL_MUTE | VOL_ADD));
        a->idle = (uint16_t)((control | IDLE_BITS) & ~I2STXEN);
        a->usable = (gPresent >> i) & 1u;
        native_audio_amps[i][3] = a->list.count << 16 | level;
        BA_LOG("amp %#x: %u registers, attenuation %u (Android %u, %u dB louder), idle control %#x", kAddress[i], a->list.count, level,
               android, quieter, a->idle);
        if (a->usable) usable |= 1u << i;
    }
    return usable;
}

static uint16_t loadValue(const Amp *a, uint8_t reg, uint16_t value)
{
    if (reg == SYSINTM) return 0xffff;                          /* the interrupt line is not wired: all sources masked */
    if (reg == SYSCTRL) return a->idle;
    if (reg == SYSCTRL2) return (uint16_t)(a->control2 | VOL_MUTE);
    return value;
}

static bool load(unsigned i, Amp *a)
{
    uint16_t id = 0, control = 0, got = 0;
    unsigned differ = 0;
    (void)wr(i, ID, SOFT_RESET);                                /* no acknowledge is normal here: judged by what follows */
    IOSleep(3);
    int error = rd(i, ID, &id);
    if (!error) error = rd(i, SYSCTRL, &control);
    if (!error && (id != CHIP || (control & (HMUTE | AMPPD | PWDN)) != (HMUTE | AMPPD | PWDN))) error = -19;
    for (uint32_t k = 0; k < a->list.count && !error; ++k)
        error = wr(i, a->list.reg[k], loadValue(a, a->list.reg[k], a->list.value[k]));
    for (uint32_t k = 0; k < a->list.count && !error; ++k) {
        const uint16_t want = loadValue(a, a->list.reg[k], a->list.value[k]);
        error = rd(i, a->list.reg[k], &got);
        if (error || got == want) continue;
        if (differ++ < 4) BA_LOG("amp %#x: register %#04x reads 0x%04x, wrote 0x%04x", kAddress[i], a->list.reg[k], got, want);
    }
    if (!error && differ) error = -5;
    BA_LOG("amp %#x: profile %s: id=0x%04x control after reset=0x%04x registers=%u different=%u rc=%d", kAddress[i], error ? "NOT LOADED" :
           "loaded and verified", id, control, a->list.count, differ, error);
    if (error) {
        hold(i, "profile not accepted");
        return false;
    }
    a->state = Idle;
    return true;
}

/* ---- power ---------------------------------------------------------------------------------------------------------------------- */

/* Polls the status until want is there and no protection reports, 10 times 2 ms apart as Awinic does; only used while muted. 0, -110 not
 * reached, -14 a protection still reports at the end, else the bus error. */
static int await(unsigned i, uint16_t want, uint16_t *status)
{
    for (unsigned t = 0; t < 10; ++t) {
        const int error = rd(i, SYSST, status);
        if (error) return error;
        if ((*status & (want | ST_FAULT)) == want) return 0;
        IOSleep(2);
    }
    return *status & ST_FAULT ? -14 : -110;
}

/* Muted and powered down, whatever state it was in; confirmed by reading back, else reset. */
static bool off(unsigned i, Amp *a)
{
    uint16_t control = 0;
    int error = wr(i, SYSCTRL, a->idle);
    if (!error) error = rd(i, SYSCTRL, &control);
    if (error || control != a->idle) {
        hold(i, "does not power down");
        return false;
    }
    a->state = Idle;
    return true;
}

static bool powerOn(unsigned i, Amp *a)
{
    uint16_t status = 0, latched = 0, again = 0;
    int divided = 0;
    int error = wr(i, SYSCTRL, (uint16_t)(a->idle & ~PWDN));
    a->state = On;
    IOSleep(2);
    if (!error) error = await(i, ST_CLOCK, &status);
    if (error == -110) {                                        /* Awinic's second try: lock through the divider, then back */
        uint16_t debug = 0;
        error = rd(i, DBGCTRL, &debug);
        if (!error && !(debug & CCO_MUX)) error = -110;
        if (!error) {
            divided = 1;
            error = wr(i, DBGCTRL, (uint16_t)(debug & ~CCO_MUX));
            if (!error) error = await(i, ST_CLOCK, &status);
            const int back = wr(i, DBGCTRL, debug);
            if (!error) error = back;
            IOSleep(2);
            if (!error) error = await(i, ST_CLOCK, &status);
        }
    }
    if (!error) error = wr(i, SYSCTRL, (uint16_t)(a->idle & ~(PWDN | AMPPD)));
    IOSleep(1);
    if (!error) error = await(i, ST_READY, &status);
    (void)rd(i, SYSINT, &latched);                              /* what powering up latched; from here on only new events count */
    if (!error) error = rd(i, SYSINT, &again);
    if (!error && (again & ST_FAULT)) error = -14;
    native_audio_amps[i][2] = status;
    if (error || !baldur_audio_brief)
        BA_LOG("amp %#x: %s: status=0x%04x events=0x%04x/0x%04x divider try=%d rc=%d", kAddress[i], error ? "NOT ON" : "on, muted", status,
               latched, again, divided, error);
    if (error) {
        (void)off(i, a);                                        /* never unmuted, so nothing to fade */
        return false;
    }
    native_audio_stats[7] = native_audio_stats[7] | 1 << i;
    return true;
}

/* Both together, so that the ramp stays short: mutes off while the attenuation is still at mute, then 6 dB a millisecond. */
static unsigned unmute(unsigned amps)
{
    int error = 0;
    uint16_t status = 0;
    for (unsigned i = 0; i < BA_AMPS && !error; ++i)
        if (amps & 1u << i) error = await(i, ST_READY, &status);
    for (unsigned i = 0; i < BA_AMPS && !error; ++i) {
        if (!(amps & 1u << i)) continue;
        Amp *a = &gAmp[i];
        a->state = Playing;
        error = wr(i, SYSCTRL2, (uint16_t)(a->control2 | VOL_MUTE));
        if (!error) error = wr(i, SYSCTRL, (uint16_t)(a->idle & ~IDLE_BITS));
    }
    for (uint32_t level = VOL_MUTE, moved = 1; moved && !error;) {
        moved = 0;
        level = level > VOL_STEP ? level - VOL_STEP : 0;
        for (unsigned i = 0; i < BA_AMPS && !error; ++i) {
            const Amp *a = &gAmp[i];
            if (!(amps & 1u << i) || level + VOL_STEP <= a->level) continue;
            error = wr(i, SYSCTRL2, (uint16_t)(a->control2 | (level > a->level ? level : a->level)));
            moved = 1;
        }
        IOSleep(1);
    }
    for (unsigned i = 0; i < BA_AMPS && !error; ++i) {
        if (!(amps & 1u << i)) continue;
        const Amp *a = &gAmp[i];
        uint16_t control = 0, control2 = 0;
        error = rd(i, SYSCTRL, &control);
        if (!error) error = rd(i, SYSCTRL2, &control2);
        if (!error && (control != (uint16_t)(a->idle & ~IDLE_BITS) || control2 != (uint16_t)(a->control2 | a->level))) error = -5;
        if (error || !baldur_audio_brief)
            BA_LOG("amp %#x: %s: control=0x%04x/0x%04x rc=%d", kAddress[i], error ? "NOT UNMUTED" : "playing", control, control2, error);
    }
    return error ? 0 : amps;
}

static unsigned powerDown(void)
{
    unsigned were = 0;
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        Amp *a = &gAmp[i];
        if (a->state < On) continue;
        were |= 1u << i;
        /* Muted with the output stage still running, as Awinic does, so that it goes quiet without a click. */
        const uint16_t muted = (uint16_t)(a->idle & ~(AMPPD | PWDN));
        if (wr(i, SYSCTRL, muted)) hold(i, "does not mute");
    }
    if (!were) return 0;
    IOSleep(10);
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        Amp *a = &gAmp[i];
        if (!(were & 1u << i) || a->state < On) continue;
        (void)wr(i, SYSCTRL2, (uint16_t)(a->control2 | VOL_MUTE));
        (void)off(i, a);
    }
    return were;
}

unsigned baldur_audio_amp_power(int phase)
{
    unsigned done = 0, ready = 0;
    if (phase == BaAmpDown) return powerDown();
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        const Amp *a = &gAmp[i];
        if (a->usable && !a->dead && a->list.count && a->state == phase - 1) ready |= 1u << i;
    }
    if (phase == BaAmpUnmute) return ready ? unmute(ready) : 0;
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        if (!(ready & 1u << i)) continue;
        if (phase == BaAmpLoad ? load(i, &gAmp[i]) : powerOn(i, &gAmp[i])) done |= 1u << i;
    }
    return done;
}

unsigned baldur_audio_amp_check(void)
{
    unsigned bad = 0;
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        if (gAmp[i].state < On) continue;
        uint16_t status = 0, latched = 0;
        int error = rd(i, SYSST, &status);
        if (!error) error = rd(i, SYSINT, &latched);
        native_audio_amps[i][2] = status;
        if (error || ((status | latched) & ST_FAULT)) bad |= BA_AMP_FAULT(i);
        else if ((status & ST_CLOCK) != ST_CLOCK) bad |= BA_AMP_CLOCK(i);
        else continue;
        BA_LOG("amp %#x: STOP: status=0x%04x events=0x%04x rc=%d (faults: 14 low supply, 11 booster, 3 over-current, 1 other)", kAddress[i],
               status, latched, error);
        if (!error) continue;                                   /* the caller mutes and powers down */
        for (unsigned k = 0; k < BA_AMPS; ++k)                  /* at once and both: over a hung bus muting would take half a second */
            if (gAmp[k].state >= On) hold(k, "a status cannot be read");
    }
    return bad;
}

void baldur_audio_amp_note(void)
{
    for (unsigned i = 0; i < BA_AMPS; ++i) {
        if (gAmp[i].state < On) continue;
        uint16_t supply = 0, temperature = 0, boost = 0;
        if (rd(i, VBAT, &supply) || rd(i, TEMP, &temperature) || rd(i, PVDD, &boost)) continue;
        BA_LOG("amp %#x: supply %u mV, temperature raw %#x, boost raw %#x", kAddress[i], (supply & 0x3ffu) * 6025u / 1023u, temperature, boost);
    }
}
