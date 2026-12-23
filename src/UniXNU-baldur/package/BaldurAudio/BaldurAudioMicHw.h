/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The way from the two built-in microphones to the audio DSP's codec DMA (BaldurAudioMicHw.c). Only the microphone's thread
 * (BaldurAudioMic.cpp) calls any of this, except baldur_mic_hw_reset_low. */
#ifndef BALDUR_AUDIO_MIC_HW_H
#define BALDUR_AUDIO_MIC_HW_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Reads one TLMM pin and looks the codec's supplies up in the command database. Changes nothing. */
void baldur_mic_hw_look(void);

/* Which of the known bus settings is used: 0 this tablet's own (Linux), 1 the sister board's (iceland). Before the first Bus. */
void baldur_mic_hw_wiring(uint32_t which);

/* The steps, in this order, each needs the one before:
 *   Power       supplies voted (once per boot, never taken back), the codec out of reset
 *   Bus         LPASS pins and gates, SoundWire master 2, the codec found and identified   (needs TX_CORE_MCLK from the DSP)
 *   Codec       analogue bias, microphone bias 1 and 4, ADC1 and ADC3
 *   Port        the codec's data port and the master's, both microphones
 *   Decimate    decimators 0 (left) and 1 (right) run, muted
 *   Open        mutes off (100 ms after Decimate at the earliest)
 * 0 or a negative reason, logged. Nothing is undone here: baldur_mic_hw_down does that from wherever it stands. */
enum {BaMicOff = 0, BaMicPower, BaMicBus, BaMicCodec, BaMicPort, BaMicDecimate, BaMicOpen};
int baldur_mic_hw_up(int step);
/* 300 ms after Decimate: the high-pass back from its quick start to 75 Hz. */
void baldur_mic_hw_settled(void);
/* While running: 0 when the codec is still on the bus and nothing went wrong there. */
int baldur_mic_hw_check(void);
/* Everything back in reverse order; ends with the codec in reset. lpass: the DSP still holds the clocks. Without them no LPASS register
 * may be touched and only the reset pin is pulled. */
void baldur_mic_hw_down(bool lpass);
/* The codec into reset, whatever goes on: no bias, no conversion. One register write (for restart, shutdown, panic). */
void baldur_mic_hw_reset_low(void);
int baldur_mic_hw_step(void);

/* BaldurAudioPas.cpp: a supply's vote at the resource controller. millivolts 0: only switch it on. dry: only look it up.
 * 0, -2 not in the command database, -5 not answered. */
int baldur_audio_rail(const char *name, uint32_t millivolts, bool dry);

#ifdef __cplusplus
}
#endif
#endif
