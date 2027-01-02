/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The microphones' side of the audio driver (BaldurAudioMic.cpp): its own thread; the link to the DSP stays with BaldurAudio.cpp's,
 * which calls these. Without the boot argument baldur-mic every one of them does nothing. */
#ifndef BALDUR_AUDIO_MIC_H
#define BALDUR_AUDIO_MIC_H
#include <stdbool.h>
#include <stdint.h>
#include "BaldurAudioReach.h"
#include "BaldurQcom/QcomGlink.h"
#include "ShengAudioAbi.h"
class IOBufferMemoryDescriptor;

/* baldur_audio_start: the boot arguments. wake: makes BaldurAudio.cpp's thread look at the link. */
void baldur_mic_start(uint32_t audioLevel, void (*wake)(void));
/* First thing on the audio thread. Level 1 looks and logs. */
void baldur_mic_look(void);
/* The control page's in_* fields and the capture ring, before the page is published. */
void baldur_mic_prepare(ShengAudioControl *page, uint64_t anchor, uint64_t hz);
/* The DSP serves (clocks: it holds the LPASS votes) or has gone. */
void baldur_mic_serving(bool on, bool clocks);
/* From the link's owner, never waits. true: the clocks are about to go; answers true once the microphones are off and touch nothing any more
 * (their thread rings). false: the clocks are there again. */
bool baldur_mic_rest(bool on);
/* From the link's owner: sends what the microphones' thread has left for the DSP, never waits. slave: the DSP's state bits. */
void baldur_mic_link(QcomGlink *link, QcomGlinkChannel *channel, uint32_t slave);
/* An answer of the DSP; true: it was the microphones'. */
bool baldur_mic_answer(const WarAnswer *answer);
/* How long the link may rest, at most ms. */
uint32_t baldur_mic_pace(uint32_t ms);
/* macOS goes down: off. Waits for it, 300 ms at most. */
void baldur_mic_quiet(void);
/* The codec into reset at once (restart, shutdown, panic). */
void baldur_mic_quiesce(void);
/* From the plug-in, any thread. */
void baldur_mic_want(bool on);
IOBufferMemoryDescriptor *baldur_mic_ring(void);
#endif
