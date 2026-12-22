/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The amplifier code and the chip model as one object for stream_host.cpp. */
#include "../BaldurAudioAmp.c"
#include "../BaldurAcf.c"
#include "stream_sim.h"
#define CHIP_OTHER_PINS sim_pin
#include "chip_model.h"

void sim_chips_init(const uint8_t *file, size_t size)
{
    for (unsigned i = 0; i < 2; ++i) (void)baldur_audio_acf_music(file, size, i, &truth[i]);
    failAmp = -1;
    mayPlay = 1;                        /* when sound is allowed is checked against the stream, in stream_host.cpp */
}
void sim_chips_clock(int runs) {clockRuns = runs;}
void sim_chips_trouble(int amp, unsigned bits) {chip[amp].trouble = (uint16_t)bits;}
void sim_chips_bus(long count, unsigned microseconds) {failAt = (int)transfers + 1; failFor = (int)count; failTime = microseconds;}
void sim_chips_latched(int amp, unsigned bits) {latched[amp] = (uint16_t)bits;}
int sim_chip_powered(int amp) {return chip[amp].powered && !(chip[amp].reg[SYSCTRL] & PWDN);}
int sim_chip_audible(int amp) {return audible(&chip[amp]) && (chip[amp].reg[SYSCTRL2] & VOL_MUTE) < VOL_MUTE;}
int sim_chip_idle(int amp) {return !chip[amp].powered || (chip[amp].reg[SYSCTRL] & IDLE_BITS) == IDLE_BITS;}
int sim_chip_reset(int amp) {return !chip[amp].powered;}
unsigned sim_chip_attenuation(int amp) {return chip[amp].reg[SYSCTRL2] & VOL_MUTE;}
int sim_chips_bus_failed(void) {return lastFailure && transfers - lastFailure < 40;}
long sim_chip_status_reads(void) {return statusReads;}
long sim_chip_transfers(void) {return transfers;}
long sim_chip_broken(void) {return broken;}
