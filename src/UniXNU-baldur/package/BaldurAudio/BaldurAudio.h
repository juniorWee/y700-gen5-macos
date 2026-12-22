/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the pieces of the audio driver offer each other: BaldurAudio.cpp (thread, link to the audio DSP, graphs, stream, service),
 * BaldurAudioPas.cpp (votes and DSP start), BaldurAudioI2c.cpp (pins and the amplifiers' bus), BaldurAudioAmp.c (the two amplifiers).
 * Only one thread, BaldurAudio.cpp's, calls any of this, except baldur_audio_quiesce. */
#ifndef BALDUR_AUDIO_H
#define BALDUR_AUDIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef BALDUR_AUDIO_HOST                /* tests/: the amplifier logic runs against a model of the chip */
#ifdef __cplusplus
extern "C" {
#endif
void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
void IOSleep(unsigned milliseconds);
void IODelay(unsigned microseconds);
#ifdef __cplusplus
}
#endif
#else
#include <IOKit/IOLib.h>
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define BA_LOG(format, ...) IOLog("BALDUR Audio: " format "\n", ##__VA_ARGS__)

/* The start hook: returns at once, does nothing unless the boot argument baldur-audio is 1, 2 or 3. */
void baldur_audio_start(void);
/* Both amplifiers into reset, two register writes and no lock, bus or mapping: for the way down (restart, shutdown, panic). Calling it
 * when the driver is off does nothing. The speakers stay silent until the next boot. */
void baldur_audio_quiesce(void);

/* ---- BaldurAudioI2c.cpp ---- */
/* Device registers, mapped for good (a few pages per boot). NULL on failure. */
volatile uint32_t *baldur_audio_map(uint64_t physical, uint64_t bytes);
/* One TLMM pin. pull: 0 none, 1 down, 3 up; out: -1 input or driven by the function, 0, 1. */
enum {BaPullNone = 0, BaPullDown = 1, BaPullUp = 3};
bool baldur_audio_pin(unsigned pin, unsigned function, unsigned pull, unsigned milliamps, int out);
bool baldur_audio_pin_read(unsigned pin, uint32_t *control, uint32_t *io);
/* The amplifiers' bus: pins, clock votes, serial engine 4 in FIFO mode. 0 or a negative reason, logged. */
int baldur_audio_i2c_open(void);
/* Writes nw (1..8) bytes; or writes nw (1..4) bytes and reads nr (1..4) bytes. 0 on success. */
int baldur_audio_i2c(uint8_t address, const uint8_t *w, unsigned nw, uint8_t *r, unsigned nr);

/* ---- BaldurAudioAmp.c ---- */
/* Resets both amplifiers, opens the bus and reads the identification and status registers; writes no amplifier register. A bit per
 * amplifier that answered as an AW88461. */
unsigned baldur_audio_amp_probe(void);
/* Takes each channel's Music profile out of the tablet's own parameter file; quieter: dB below Android's level (clamped). A bit per
 * amplifier with a usable profile. */
unsigned baldur_audio_amp_profile(const uint8_t *file, size_t bytes, unsigned quieter);
/* The phases, in order. Each acts on every amplifier the previous one left and returns a bit per amplifier that reached it:
 *   Load    soft reset, the profile written and read back; powered down and muted (no I2S clock needed)
 *   On      powered up, PLL locked, booster running; still muted (the I2S clock must run)
 *   Unmute  mutes off, the attenuation ramped down to the clamped level (the DSP must be playing zeros)
 *   Down    muted, 10 ms, powered down; an amplifier that does not confirm it goes into reset (before the I2S clock stops) */
enum {BaAmpDown = 0, BaAmpLoad = 1, BaAmpOn = 2, BaAmpUnmute = 3};
unsigned baldur_audio_amp_power(int phase);
/* true: what goes well is not logged (the amplifiers go on and off with every sound). */
extern bool baldur_audio_brief;
/* Reads the status of every amplifier that is on. 0 when all is well. The caller powers down on any bit and asks at least every
 * 100 ms while an amplifier is on. */
#define BA_AMP_FAULT(amp)   (1u << (amp))           /* a protection tripped, or the chip did not answer: silent for this boot */
#define BA_AMP_CLOCK(amp)   (1u << (8 + (amp)))     /* the I2S clock is gone: the DSP's side */
#define BA_AMP_FAULTS       0x00ffu
unsigned baldur_audio_amp_check(void);
/* One line about supply, temperature and boost of the amplifiers that are on. */
void baldur_audio_amp_note(void);
/* Both reset pins low (baldur_audio_quiesce and every fault). */
void baldur_audio_amp_reset_low(void);

/* ---- BaldurAudioPas.cpp ---- */
/* Votes and starts the audio DSP from the modem partition's firmware. stop: 0 all the way; 1 after the votes, 2 after the device tree
 * image. slot: 0 the active one, 1 a, 2 b. 0 when the main image was released from reset, 1 stopped as asked, negative on failure
 * (everything undone except the rail votes). */
int baldur_audio_dsp_start(unsigned stop, unsigned slot, volatile uint32_t *ipcc);
/* Level 1: finds the firmware and reads its headers. */
int baldur_audio_dsp_look(unsigned slot);

/* ---- what BootLog.c prints ([adsp], [audio] rows; weak there, so the names are upstream's); meanings in BaldurAudio.cpp ---- */
extern volatile int32_t native_adsp_stats[16];
extern char native_adsp_text[96];
extern volatile int32_t native_audio_stats[16];
extern volatile uint32_t native_audio_amps[6][4];

#ifdef __cplusplus
}
#endif
#endif
