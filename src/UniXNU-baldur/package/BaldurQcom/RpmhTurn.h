/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Whose turn it is to send requests to the power controller (RPMh) from the application processor's side, rsc@18900000 drv-2. Its request slots are few, and
 * the drivers share them: slot 0 USB, video, cameras and the SD card, slot 2 Wi-Fi, Bluetooth and the display. Two at once in one slot write over each other's
 * request, and one of them waits for an answer that never comes. So one word says who has the turn, for all slots: a request takes microseconds. */
#ifndef BALDUR_RPMH_TURN_H
#define BALDUR_RPMH_TURN_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* 0: nobody, else the mark of who sends (four letters). In RpmhTurn.c, like the words of the requests that several drivers share (Sm8750MmVotes.h). */
extern volatile uint32_t sm8750_rpmh_drv2_owner;

enum {
    BALDUR_TURN_USB = 0x55534220,       /* "USB " */
    BALDUR_TURN_RADIO = 0x57434e20,     /* "WCN " */
    BALDUR_TURN_DISPLAY = 0x44495350,   /* "DISP" */
    BALDUR_TURN_MS = 2000,              /* the longest anybody waits; a request that gets no answer is given up after 20 */
};

/* pause: sleeps for a millisecond. 0: it is ours. Else who has not given it back. */
static inline uint32_t baldur_turn_take(uint32_t mark, void (*pause)(void))
{
    for (uint32_t waited = 0;; ++waited) {
        uint32_t nobody = 0;
        if (__atomic_compare_exchange_n(&sm8750_rpmh_drv2_owner, &nobody, mark, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 0;
        if (waited == BALDUR_TURN_MS) return nobody;
        pause();
    }
}

/* Only by who has it. */
static inline void baldur_turn_give(uint32_t mark)
{
    (void)__atomic_compare_exchange_n(&sm8750_rpmh_drv2_owner, &mark, 0, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

#ifdef __cplusplus
}
#endif
#endif
