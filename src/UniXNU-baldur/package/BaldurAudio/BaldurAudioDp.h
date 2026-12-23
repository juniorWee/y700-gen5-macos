/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Sound for the monitor over DisplayPort (BaldurAudioDp.cpp): its own thread; the link to the DSP stays with BaldurAudio.cpp's, which calls
 * these. Without the boot argument baldur-dp-audio=2 every one of them does nothing. */
#ifndef BALDUR_AUDIO_DP_H
#define BALDUR_AUDIO_DP_H
#include <stdbool.h>
#include <stdint.h>
#include "BaldurAudioReach.h"
#include "BaldurQcom/QcomGlink.h"
#include "ShengAudioAbi.h"
class IOBufferMemoryDescriptor;

/* baldur_audio_start: the boot argument. wake: makes BaldurAudio.cpp's thread look at the link. */
void baldur_monitor_start(uint32_t audioLevel, void (*wake)(void));
/* The monitor's page and ring, before the control page is published. */
void baldur_monitor_prepare(ShengAudioControl *page, uint64_t anchor, uint64_t hz);
/* The DSP serves; samples: the whole buffer the speakers' path has mapped for it, address and handle as the DSP knows them. */
void baldur_monitor_serving(volatile uint32_t *samples, uint64_t address, uint32_t handle);
/* The DSP has gone, for this boot. */
void baldur_monitor_gone(void);
/* From the link's owner: sends what the thread has left for the DSP, never waits. slave: the DSP's state bits. */
void baldur_monitor_link(QcomGlink *link, QcomGlinkChannel *channel, uint32_t slave);
/* An answer of the DSP; true: it was for the monitor's stream. */
bool baldur_monitor_answer(const WarAnswer *answer);
/* How long the link may rest, at most ms. */
uint32_t baldur_monitor_pace(uint32_t ms);
/* macOS goes down or to sleep: the stream is closed; waits for it, 300 ms at most. false: it may run again. */
void baldur_monitor_quiet(bool on);
/* From the plug-in, any thread. false: there is no such thing in this boot. */
bool baldur_monitor_want(bool on);
IOBufferMemoryDescriptor *baldur_monitor_memory(uint32_t type);

/* From package/BaldurDp, whose controller takes the DSP's samples. on: its audio engine runs; false: this driver is not there. off: the engine
 * is about to stop; true when the DSP sends nothing any more, false after ms. leaves: the monitor goes, not only the mode. */
extern "C" bool baldur_audio_dp_on(const char *name, const char *maker, uint32_t product);
extern "C" bool baldur_audio_dp_off(bool leaves, uint32_t ms);
#endif
