/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The accelerometer behind the audio DSP. Only one driver owns that DSP and its link (BaldurAudio starts it and is alone on GLINK); the
 * sensors ride on the same link through the three calls below, made from the owner's thread. With baldur-sensors=0 they do nothing. */
#ifndef BALDUR_SENSORS_H
#define BALDUR_SENSORS_H
#include <stdbool.h>
#include <stdint.h>
#include "QcomGlink.h"
#ifdef __cplusplus
extern "C" {
#endif
void baldur_sensors_start(void);
/* The link is set up and has not been polled yet: the DSP opens its channels at once, and one that is not registered by then is lost. wake
 * ends the owner's nap; it is called from other threads. */
void baldur_sensors_link(QcomGlink *link, void (*wake)(void));
/* After every poll: sends what is due. state: the DSP's "slave-kernel" word (1 crashed, 2 ready). */
void baldur_sensors_service(uint32_t state);
/* How long the owner may sleep now: ms, or less while a request or a file is under way. */
uint32_t baldur_sensors_pace(uint32_t ms);
/* A sleep is coming (true): every stream is switched off, the magnet's too, and nothing new is asked. True as soon as the DSP has nothing left
 * that it waits for, false if that is not so after ms. Or the sleep is over (false). From a thread; not from the DSP's owner. */
bool baldur_sensors_rest(bool rest, uint32_t ms);
/* The DSP crashed since the start: no sound and no sensors any more. */
bool baldur_sensors_dead(void);
#ifdef __cplusplus
}
#endif
#endif
