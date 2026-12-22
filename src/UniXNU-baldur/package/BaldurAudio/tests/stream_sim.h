/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the parts of the stream simulation offer each other. */
#ifndef STREAM_SIM_H
#define STREAM_SIM_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* stream_chips.c */
void sim_chips_init(const uint8_t *file, size_t size);
void sim_chips_clock(int runs);
void sim_chips_trouble(int amp, unsigned bits);     /* status bits that stay */
void sim_chips_latched(int amp, unsigned bits);     /* an event that is over by the time the status is read */
void sim_chips_bus(long count, unsigned microseconds);  /* the next transfers fail, each after that time */
int sim_chip_powered(int amp), sim_chip_audible(int amp), sim_chip_idle(int amp), sim_chip_reset(int amp);
int sim_chips_bus_failed(void);                     /* one of the last transfers did */
unsigned sim_chip_attenuation(int amp);
long sim_chip_status_reads(void), sim_chip_transfers(void), sim_chip_broken(void);
/* stream_hal.c: the plug-in, asked the way the audio server asks */
int sim_hal_load(void);
int sim_hal_devices(void);                          /* how many the plug-in lists; the first look at a new one */
void sim_hal_service_came(void);                    /* the kernel published the service */
int sim_hal_start(void), sim_hal_stop(void);
void sim_hal_time(double *sample, uint64_t *host, uint64_t *seed);
void sim_hal_write(double sample, unsigned frames, const float *mix);
int16_t sim_hal_sample(uint64_t frame, int channel, float value);   /* what that mix puts into an empty ring */
void sim_hal_volume(float scalar);
unsigned sim_hal_offset(void), sim_hal_period(void);
int sim_hal_properties(void);                       /* walks everything the plug-in lists; the number of wrong answers */
/* stream_host.cpp */
uint64_t sim_ticks(void);
int sim_pin(unsigned pin, unsigned function, unsigned pull, unsigned milliamps, int out);    /* every pin but the reset pins */
void sim_devices_changed(void);                     /* the plug-in tells the audio server */
int sim_service_there(void);
void *sim_service_memory(uint32_t type);
int sim_service_request(uint32_t selector);
#ifdef __cplusplus
}
#endif
#endif
