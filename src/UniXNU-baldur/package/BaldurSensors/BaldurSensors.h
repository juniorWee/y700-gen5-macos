/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The accelerometer behind the audio DSP. Only one driver owns that DSP and its link (BaldurAudio starts it and is alone on GLINK); the
 * sensors ride on the same link through the three calls below, made from the owner's thread. With baldur-sensors=0 they do nothing. */
#ifndef BALDUR_SENSORS_H
#define BALDUR_SENSORS_H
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
#ifdef __cplusplus
}
#endif
#endif
