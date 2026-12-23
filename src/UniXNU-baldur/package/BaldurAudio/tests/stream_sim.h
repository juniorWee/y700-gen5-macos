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
void sim_hal_timer(void);
int sim_hal_mic(void);                              /* the plug-in lists the microphones */
unsigned sim_hal_mic_offset(void);
int sim_hal_mic_start(void), sim_hal_mic_stop(void);
void sim_hal_mic_time(double *sample, uint64_t *host, uint64_t *seed);
void sim_hal_mic_read(double sample, unsigned frames, float *to);
void sim_hal_mic_level(float scalar, int muted);
unsigned sim_hal_mic_misses(void);
int sim_hal_monitor(void);                          /* the plug-in lists a monitor */
unsigned sim_hal_monitor_offset(void);
int sim_hal_monitor_start(void), sim_hal_monitor_stop(void);
void sim_hal_monitor_time(double *sample, uint64_t *host, uint64_t *seed);
void sim_hal_monitor_write(double sample, unsigned frames, const float *mix);
int16_t sim_hal_monitor_sample(uint64_t frame, int channel, float value);
void sim_hal_monitor_level(float scalar, int muted);
int sim_hal_monitor_named(const char *name, const char *uid);
/* stream_codec.c: from the microphones to the DSP's codec DMA */
struct sim_codec {
    unsigned rails, wiring, stubborn;               /* supplies on; which bus setting is the right one; a register that does not change */
    int missingRail, held, absent, noLink, second, busError;
    const char *why;                                /* why sim_codec_hears said no */
};
extern struct sim_codec sim_codec;
void *sim_codec_map(uint64_t pa, uint64_t bytes);
int sim_codec_pin(unsigned function, unsigned pull, unsigned milliamps, int out);
void sim_codec_pin_read(uint32_t *control, uint32_t *io);
int sim_codec_hears(int channel), sim_codec_live(void), sim_codec_reset(void), sim_codec_clean(void);
/* stream_mic.cpp: inside BaldurAudioMic.cpp */
struct sim_mic {int exists, up, running, ready, runs, faults, early, bad, late, strays, resyncs, slipped, taken, dead; const char *why;};
struct sim_mic sim_mic(void);
int sim_mic_ring_silent(void);
/* stream_dp.cpp: inside BaldurAudioDp.cpp */
struct sim_dp {
    int exists, up, running, runs, faults, serving, dead, want;
    unsigned plugged, lost, bad, late, resyncs, strays, sent, back;
    long long slipped, target;
    uint64_t consumed;                              /* ~0: nobody takes samples */
    const char *why;
};
struct sim_dp sim_dp(void);
int sim_dp_ring_silent(void);
/* Before a piece goes to the DSP: frames taken from the ring from first on, the ring filled up to written; begins: it is faded in. */
void sim_dp_piece(uint32_t token, uint64_t first, uint32_t frames, int begins, int run, uint64_t written);
/* stream_host.cpp */
uint64_t sim_ticks(void);
int sim_pin(unsigned pin, unsigned function, unsigned pull, unsigned milliamps, int out);    /* every pin but the amplifiers' reset pins */
void sim_wrong(const char *what, int i);
int sim_lpass_clocked(void);                        /* the DSP lives and holds the votes and the macros' clock */
void sim_devices_changed(void);                     /* the plug-in tells the audio server */
int sim_service_there(void);
void *sim_service_memory(uint32_t type);
int sim_service_request(uint32_t selector);
#ifdef __cplusplus
}
#endif
#endif
